# 摄像头驱动与设备树

日常开发只看这个目录。源码、接线配置和说明放在同一层：

```text
bsp/drivers/
├── imx415.c                         # IMX415传感器驱动
├── rk3576-k7-imx415.dts              # 摄像头接线与CSI3通路，166行
├── rk3576-k7.dtsi                    # K7公共板级定义，通常不修改
├── 45-rk3576-isp-readback.conf        # ISP自动回读启动配置
└── README.md
```

## 阅读和修改顺序

1. 先看 `rk3576-k7-imx415.dts`：I²C地址0x1a、24MHz主板时钟、电源/复位GPIO、四条MIPI Lane及端点连接都在这里。
2. 再看 `imx415.c`：属性解析、供电与复位时序、寄存器表、曝光增益和V4L2操作。
3. 只有调整板级控制器定义时才展开 `rk3576-k7.dtsi`。它保留已验证的完整公共定义，不要求从头阅读。

摄像头链路为：IMX415 → CSI3 DPHY → MIPI CSI2 → CIF3 → ISP虚拟通道2。传感器四Lane RAW10约4K/60fps，当前ISP输出1920×1080 NV12供应用使用；应用1080p不代表传感器已经切为1080p。

DTS中的symbolic label用于替代不直观的裸phandle引用；保留已有显式phandle编号用于匹配厂商基线。不要把板级电气参数当成可以随意试的性能参数。

## 构建入口

在Ubuntu的 `/home/jky/RK3576项目` 中执行：

```sh
# 检查设备树，不构建内核、不烧录
mkdir -p build/device-tree
dtc -I dts -O dtb -o build/device-tree/k7-imx415.dtb bsp/drivers/rk3576-k7-imx415.dts

# 修改驱动后，单独编译平台调试内核与模块
bash bsp/kernel/build-kernel.sh

# 使用上述浅层DTS和bsp/platform/boot.its打包
python3 bsp/platform/pack-boot.py
```

驱动构建会把本目录的 `imx415.c` 复制到内核构建树的 `drivers/media/i2c/imx415.c`。不要修改 `build/` 中的副本代替这里的源码。打包仍保留已验证设备树对照；若有意改变硬件配置，须重新验收基线，而不是绕过检查。诊断内核沿用 `--profile trace`，使用已验证的SD启动DTB。

## ISP运行配置

`45-rk3576-isp-readback.conf` 安装到 `/etc/systemd/system/rkaiq_3A.service.d/`，在3A启动前设置 `video_rkisp.rdbk_auto=Y`。设备resume时读入此参数，不能只改sysfs就认定切换成功。运行时检查：

```sh
cat /sys/module/video_rkisp/parameters/rdbk_auto
cat /proc/rkisp-vir2
```

当前4K60家用预览预期为Y及 `Isp offline mode:frame1`：在线路径曾出现输入尺寸错误和闪蓝，已恢复回读。1080p60满双向并发验收使用独立临时在线路由，由测试启动前停止消费者并重启3A选择，测试退出后恢复家用回读配置；不能只切应用分辨率就认定切换了ISP路由。自动回读会增加RAW内存流量及交付延迟；它和应用DMA-BUF是否建立CPU映射是不同问题。配置变更、重启3A或回退前，应先停止所有采集消费者。

## 3A引擎启停与资源释放

SDK适配补丁集中在 `bsp/platform/camera/`：0001在停流后重建3A上下文以恢复AE/AWB/Gamma；0002补齐CAC校正表的DMA-BUF/映射释放，并让回调在ISP设备关闭前执行。Buildroot自动应用，日常修改看这两个短补丁，不直接改build中的SDK副本。测试方法和实机资源数据见现有K2记录（本地资料）第10—12节。

## 历史与本次整理验证

平台打包脚本使用 [已校验的旧版设备树](validated-k7.dtb) 作对照。它与原平台构建记录的 SHA-256 和当前 DTS 编译结果一致。正式 Yocto 构建使用产品层中的设备树配置。

2026-11-17整理：把原13117行展开DTS中的摄像头通路提取为166行配置，公共定义放入同层DTSI。重新编译后，1734个节点及全部属性值与原验证DTB完全一致；原始驱动文件内容未改。构建和打包结果记录在 `build/bsp-sdk/artifacts/driver-layout/`。本次只整理源码及引用，不更改接线参数，不烧录开发板。

后续内核/驱动性能记录见 内核与驱动优化记录索引（本地资料）。
