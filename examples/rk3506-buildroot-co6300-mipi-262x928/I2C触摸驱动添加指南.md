# 第一步：将驱动集成到内核源码树

## 1_**放置源码**：

将 `hynitron_cst3530.c` 复制到 SDK 触摸驱动目录：

```
cp hynitron_cst3530.c /home/jin/rk3506-work/rk3506_linux6.1_sdk_v1.2.0_evb/kernel-6.1/drivers/input/touchscreen/
```

## 2_**修改目录下的 `Makefile`**：

打开 `/home/jin/rk3506-work/rk3506_linux6.1_sdk_v1.2.0_evb/kernel-6.1/drivers/input/touchscreen/Makefile`，在末尾追加：

```
nano /home/jin/rk3506-work/rk3506_linux6.1_sdk_v1.2.0_evb/kernel-6.1/drivers/input/touchscreen/Makefile
```

```
obj-$(CONFIG_TOUCHSCREEN_CST3530) += hynitron_cst3530.o
```

## 3_**修改目录下的 `Kconfig`**：

打开 `/home/jin/rk3506-work/rk3506_linux6.1_sdk_v1.2.0_evb/kernel-6.1/drivers/input/touchscreen/Kconfig`，在末尾添加：

```
nano /home/jin/rk3506-work/rk3506_linux6.1_sdk_v1.2.0_evb/kernel-6.1/drivers/input/touchscreen/Kconfig
```

```
config TOUCHSCREEN_CST3530
	tristate "CST3530 touchscreen support"
	depends on I2C
	help
	  Say Y here if you have CST3530 I2C touchscreen controller.

	  To compile this driver as a module, choose M here: the
	  module will be called cst3530.
```

## 4_在 Kernel Config 中使能该驱动

在 SDK 根目录下执行内核菜单配置：

```
cd /home/jin/rk3506-work/rk3506_linux6.1_sdk_v1.2.0_evb/
./build.sh kernel-config
```

在按 `/` 搜索 `TOUCHSCREEN_CST3530`，按 1 跳转到对应节点，按 M 键将其选择为模块编译（显示为 `<M>`），然后保存并退出。

# 第二步：修改设备树 DTS 节点

打开 `vanxoak-hd-rk3506-evb-mipi-262x928.dtsi`，找到 `&i2c2` 节点

```
// TOUCH
&i2c2 {
	status = "okay";
	pinctrl-names = "default";
	pinctrl-0 = <&rm_io4_i2c2_scl &rm_io5_i2c2_sda>;

	cst3530: cst3530@58 {
		status = "okay";
		compatible = "hynitron,cst3530";   /* 匹配 cst3530_of_match */
		reg = <0x58>;                     /* I2C 设备地址 */
		pinctrl-names = "default";
		pinctrl-0 = <&cst3530_int_pin &cst3530_rst_pin>;
		
		interrupt-parent = <&gpio1>;
		interrupts = <RK_PC2 IRQ_TYPE_LEVEL_LOW>;
		reset-gpios = <&gpio1 RK_PC3 GPIO_ACTIVE_LOW>;
		touchscreen-size-x = <262>;       /* 匹配 3.19 寸 cst3530 分辨率 */
		touchscreen-size-y = <928>;

		/* 坐标翻转/镜像（按需开启） */
		// touchscreen-inverted-x;
		// touchscreen-inverted-y;
		// touchscreen-swapped-x-y;
	};
};

&pinctrl {
	cst3530{
		cst3530_int_pin: cst3530_int_pin {
			rockchip,pins = <1 RK_PC2 RK_FUNC_GPIO &pcfg_pull_none>;
		};
		cst3530_rst_pin: cst3530_rst_pin {
			rockchip,pins = <1 RK_PC3 RK_FUNC_GPIO &pcfg_pull_none>;
		};
	};
	mipi_lcd{
		mipi_pwren_gpio: mipi_pwren_gpio {
			rockchip,pins = <1 RK_PB0 RK_FUNC_GPIO &pcfg_pull_none>;
		};
	};
};
```

# 第三步：重新编译内核与固件

在 SDK 根目录下重新编译：

```
cd /home/jin/rk3506-work/rk3506_linux6.1_sdk_v1.2.0_evb/
./build.sh 
```

# 第四步：检查触摸坐标

**查看触摸屏对应的设备节点**：

```
cat /proc/bus/input/devices | grep -A 5 -i "cst3530"
```

查看输出中的 `Handlers=eventX`（例如 `event0 或 `event1`）。

**运行 evtest**：

```
evtest /dev/input/event0
```

**测试坐标**： 用手指触摸屏幕，终端会实时刷出类似如下的坐标数据：

```
Event: time 1698234567.123456, type 3 (EV_ABS), code 53 (ABS_MT_POSITION_X), value 240
Event: time 1698234567.123456, type 3 (EV_ABS), code 54 (ABS_MT_POSITION_Y), value 380
Event: time 1698234567.123456, type 1 (EV_KEY), code 330 (BTN_TOUCH), value 1
```

`ABS_MT_POSITION_X` 的 `value` 即为当前 X 轴坐标（0 ~ 261）。

`ABS_MT_POSITION_Y` 的 `value` 即为当前 Y 轴坐标（0 ~ 927）。