# K7 Yocto 产品构建

面向 x86_64 Linux 主机、K7 已分区的 A/B 备用卡。源码交接包含本层、应用源码与 third_party/vendor/g5 下的九个固定输入。启动程序、内核、设备树和本项目设备端应用从源码交叉编译。Rockchip 运行库、GStreamer 插件、Qt 运行库、固件、模型、工具和最小启动环境按版本交付。交付前单独核对每项再分发许可。勿将个人设备身份、签名材料或下载缓存打入产品层。

## 准备与编译

使用 Poky scarthgap 提交 0096c7084e2bcfb9f136e827a7fe94920744ac6a，安装 Yocto 主机构建依赖、device-tree-compiler、u-boot-tools、cpio。离线编译需要事先准备对应的 Yocto DL_DIR。SSTATE_DIR 可选，用于复用相同任务的缓存。请为构建开辟空目录，路径不要带空格。脚本只管理此目录内的 out/conf。

```bash
# 在 Ubuntu 项目根目录执行，目标目录事先不存在
bash bsp/meta-rk3576-product/prepare.sh "$HOME/k7-kit"
cd "$HOME/k7-kit"
sha256sum -c --quiet handoff.sha256
export K7_DL="$HOME/yocto/downloads"
export K7_SSTATE="$HOME/yocto/sstate-cache"
bash meta-rk3576-product/build.sh "$PWD" "$HOME/yocto/poky" rk3576-camera-image
```

在已有交接目录复验时直接运行最后一行。脚本调用 bitbake rk3576-camera-image。若有网络且允许获取缺失源码，可设置 K7_OFFLINE=0。不要将厂商默认 rk3576-kickpi-k7-linux.dtb 与产品 k7-csi3.dtb 混用，实际 FIT 内含产品设备树。修改发版内容时同步更新 K7_VERSION 与 K7_RELEASE_ID，保持设备现有 RAUC 单调升级规则。

## 无挂载验证与 SDK

```bash
export PATH="$(realpath out/tmp/work/*/rk3576-camera-image/*/recipe-sysroot-native/sbin):$PATH"
d=out/tmp/deploy/images/kickpi-k7
# 需安装 qemu-user-static，使用新版本 e2fsprogs
python3 -B meta-rk3576-product/verify.py "$d"
mkdir sdk-check
tar xf "$d/rk3576-project-sdk.tar.gz" -C sdk-check
( source sdk-check/environment-setup && cd sdk-check/app && make -j4 all )
```

SDK 为项目专用的 Yocto 交叉工具链、目标 sysroot、应用源与媒体开发接口。首次加载会修正宿主 ELF 解释器，要求目录可写且已安装 readelf。仅在可信目录执行。SDK 与通用 meta-toolchain 安装器的交付格式不同。

## 发布边界

k7-unsigned/a 与 b 各含 rootfs.img、linear、hdr 和 manifest.raucm。先验证目录外 SHA256SUMS，再由隔离签名流程生成对应目标槽的 RAUC 包。构建目录内部分文件使用硬链接，禁止原地修改。不要将未签名目录当作升级包或整卡镜像烧录。板卡仍需已有分区表、有效控制记录、Recovery 和独立 /data 身份。没有预置账号密码或 SSH 授权公钥。首次部署应在受控的逐机配置流程中授权运维访问。常规 OTA 不写引导程序。


## 板端诊断工具

镜像显式安装 k7-perf。配方从 inputs.sha256 锁定的 runtime.tar.gz 提取配套的 AArch64 perf、库和辅助程序，k7-runtime 不再重复打包。更新内核或工具时需同步检查版本、依赖与许可。perf、addr2line 和 objdump 只在自身进程中使用私有库路径。

在 Ubuntu 项目根目录执行以下命令，使用已配置的板端普通账号验证。检查覆盖 10 个命令入口、摄像头拓扑、合成追踪记录、perf 事件计数和 DWARF 采样报告。仅采样测试进程，临时文件随脚本退出删除。

```bash
ssh "jky@$K7_IP" 'bash -s' < bsp/meta-rk3576-product/check-tools.sh
```

诊断命令经 /usr/bin 调用。后台服务仍由 systemd 使用原有绝对路径启动。系统级采样和读取其他用户进程时按目标机权限使用 sudo。
