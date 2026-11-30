// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Driver for I2C connected Hynitron CST3530 Touchscreen
 *
 * Supports multi-touch (Type B protocol, up to 5 points), optional
 * reset-gpios, and interrupt (IRQ) with fallback to polling.
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <asm/unaligned.h>
#include <linux/workqueue.h>

#define CST3530_DATA_START_REG		0xD0070000
#define CST3530_DATA_CLEAR_REG		0xD00002AB

#define CST3530_MAX_POINTS		5
#define CST3530_READ_BUF_LEN		64

#define CST3530_DEFAULT_MAX_X		262
#define CST3530_DEFAULT_MAX_Y		928

#define CST3530_POLL_INTERVAL_MS	20

struct cst3530_priv {
	struct i2c_client *client;
	struct gpio_desc *reset;
	struct input_dev *input;
	struct delayed_work poll_work;
	struct touchscreen_properties prop;
	bool use_polling;
};

static int cst3530_i2c_read_reg(struct cst3530_priv *priv, u32 reg,
				void *buf, size_t len)
{
	u8 cmd[4];
	struct i2c_msg xfer[] = {
		{
			.addr = priv->client->addr,
			.flags = 0,
			.buf = cmd,
			.len = sizeof(cmd),
		},
		{
			.addr = priv->client->addr,
			.flags = I2C_M_RD,
			.buf = buf,
			.len = len,
		},
	};
	int ret;

	put_unaligned_be32(reg, cmd);

	ret = i2c_transfer(priv->client->adapter, xfer, ARRAY_SIZE(xfer));
	if (ret != ARRAY_SIZE(xfer)) {
		ret = ret < 0 ? ret : -EIO;
		dev_err_ratelimited(&priv->client->dev,
				    "i2c read reg 0x%08x err: %d\n", reg, ret);
		return ret;
	}

	return 0;
}

static int cst3530_i2c_write_reg(struct cst3530_priv *priv, u32 reg)
{
	u8 cmd[4];
	struct i2c_msg xfer = {
		.addr = priv->client->addr,
		.flags = 0,
		.buf = cmd,
		.len = sizeof(cmd),
	};
	int ret;

	put_unaligned_be32(reg, cmd);

	ret = i2c_transfer(priv->client->adapter, &xfer, 1);
	if (ret != 1) {
		ret = ret < 0 ? ret : -EIO;
		dev_err_ratelimited(&priv->client->dev,
				    "i2c write reg 0x%08x err: %d\n", reg, ret);
		return ret;
	}

	return 0;
}

static void cst3530_handle_touch(struct cst3530_priv *priv)
{
	u8 buf[CST3530_READ_BUF_LEN] = { 0 };
	u8 report_type, finger_num, key_num;
	unsigned int active_mask = 0;
	int i, ret;

	ret = cst3530_i2c_read_reg(priv, CST3530_DATA_START_REG,
				   buf, sizeof(buf));
	if (ret) {
		/* Keep previous state on transient I2C error */
		return;
	}

	report_type = buf[2];
	finger_num = buf[3] & 0x0F;
	key_num = (buf[3] & 0xF0) >> 4;

	/* Acknowledge / clear report buffer */
	(void)cst3530_i2c_write_reg(priv, CST3530_DATA_CLEAR_REG);

	if (report_type == 0xFF && finger_num > 0) {
		u8 valid_points = 0;

		for (i = 0; i < finger_num && valid_points < CST3530_MAX_POINTS; i++) {
			int idx = (key_num + i) * 5;
			u16 x, y;
			u8 strength;

			/* Bounds check against 64-byte buffer */
			if (idx + 7 >= CST3530_READ_BUF_LEN)
				break;

			x = buf[idx + 4] + ((u16)(buf[idx + 7] & 0x0F) << 8);
			y = buf[idx + 5] + ((u16)(buf[idx + 7] & 0xF0) << 4);
			strength = buf[idx + 6];

			if (strength == 0)
				continue;

			if (x > priv->prop.max_x || y > priv->prop.max_y)
				continue;

			input_mt_slot(priv->input, valid_points);
			input_mt_report_slot_state(priv->input, MT_TOOL_FINGER, true);
			touchscreen_report_pos(priv->input, &priv->prop, x, y, true);
			input_report_abs(priv->input, ABS_MT_PRESSURE, strength);

			active_mask |= BIT(valid_points);
			valid_points++;
		}
	}

	/* Release inactive slots */
	for (i = 0; i < CST3530_MAX_POINTS; i++) {
		if (!(active_mask & BIT(i))) {
			input_mt_slot(priv->input, i);
			input_mt_report_slot_state(priv->input, MT_TOOL_FINGER, false);
		}
	}

	input_mt_sync_frame(priv->input);
	input_sync(priv->input);
}

static irqreturn_t cst3530_irq_handler(int irq, void *cookie)
{
	struct cst3530_priv *priv = cookie;

	cst3530_handle_touch(priv);
	return IRQ_HANDLED;
}

static void cst3530_poll_work(struct work_struct *work)
{
	struct cst3530_priv *priv = container_of(work, struct cst3530_priv,
						poll_work.work);

	cst3530_handle_touch(priv);
	schedule_delayed_work(&priv->poll_work,
			      msecs_to_jiffies(CST3530_POLL_INTERVAL_MS));
}

static void cst3530_reset(struct cst3530_priv *priv)
{
	if (!priv->reset)
		return;

	gpiod_set_value_cansleep(priv->reset, 1);
	msleep(200);
	gpiod_set_value_cansleep(priv->reset, 0);
	msleep(200);
}

static int cst3530_register_input(struct cst3530_priv *priv)
{
	struct device *dev = &priv->client->dev;
	u32 max_x = CST3530_DEFAULT_MAX_X;
	u32 max_y = CST3530_DEFAULT_MAX_Y;
	int error;

	priv->input = devm_input_allocate_device(dev);
	if (!priv->input)
		return -ENOMEM;

	priv->input->name = "Hynitron CST3530 Touchscreen";
	priv->input->phys = "input/ts";
	priv->input->id.bustype = BUS_I2C;

	input_set_drvdata(priv->input, priv);

	device_property_read_u32(dev, "touchscreen-size-x", &max_x);
	device_property_read_u32(dev, "touchscreen-size-y", &max_y);

	input_set_abs_params(priv->input, ABS_MT_POSITION_X, 0, max_x, 0, 0);
	input_set_abs_params(priv->input, ABS_MT_POSITION_Y, 0, max_y, 0, 0);
	input_set_abs_params(priv->input, ABS_MT_PRESSURE, 0, 255, 0, 0);

	touchscreen_parse_properties(priv->input, true, &priv->prop);

	error = input_mt_init_slots(priv->input, CST3530_MAX_POINTS,
				    INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (error) {
		dev_err(dev, "failed to init MT slots: %d\n", error);
		return error;
	}

	dev_info(dev, "touchscreen size: %u x %u (max points: %u)\n",
		 max_x, max_y, CST3530_MAX_POINTS);

	return input_register_device(priv->input);
}

static int cst3530_probe(struct i2c_client *client,
			 const struct i2c_device_id *id)
{
	struct device *dev = &client->dev;
	struct cst3530_priv *priv;
	int error;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->client = client;
	i2c_set_clientdata(client, priv);

	priv->reset = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(priv->reset))
		return dev_err_probe(dev, PTR_ERR(priv->reset),
				     "failed to get reset gpio\n");

	if (priv->reset) {
		cst3530_reset(priv);
		dev_info(dev, "using reset gpio\n");
	} else {
		dev_info(dev, "no reset gpio, skip hardware reset\n");
	}

	error = cst3530_register_input(priv);
	if (error)
		return dev_err_probe(dev, error, "input register failed\n");

	if (client->irq > 0) {
		error = devm_request_threaded_irq(dev, client->irq,
						  NULL, cst3530_irq_handler,
						  IRQF_ONESHOT,
						  dev_driver_string(dev), priv);
		if (error) {
			dev_warn(dev,
				 "irq request failed (%d), fallback to polling\n",
				 error);
			priv->use_polling = true;
		} else {
			dev_info(dev, "using interrupt mode (irq %d)\n",
				 client->irq);
		}
	} else {
		dev_info(dev, "no irq specified, using polling mode\n");
		priv->use_polling = true;
	}

	if (priv->use_polling) {
		INIT_DELAYED_WORK(&priv->poll_work, cst3530_poll_work);
		schedule_delayed_work(&priv->poll_work,
				      msecs_to_jiffies(CST3530_POLL_INTERVAL_MS));
	}

	return 0;
}

static void cst3530_remove(struct i2c_client *client)
{
	struct cst3530_priv *priv = i2c_get_clientdata(client);

	if (priv->use_polling)
		cancel_delayed_work_sync(&priv->poll_work);
}

static const struct i2c_device_id cst3530_id[] = {
	{ .name = "cst3530", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, cst3530_id);

static const struct of_device_id cst3530_of_match[] = {
	{ .compatible = "hynitron,cst3530" },
	{ }
};
MODULE_DEVICE_TABLE(of, cst3530_of_match);

static struct i2c_driver cst3530_driver = {
	.driver = {
		.name = "hynitron-cst3530",
		.of_match_table = cst3530_of_match,
	},
	.id_table = cst3530_id,
	.probe = cst3530_probe,
	.remove = cst3530_remove,
};

module_i2c_driver(cst3530_driver);

MODULE_DESCRIPTION("Hynitron CST3530 Touchscreen Driver");
MODULE_LICENSE("GPL");
