# BSP 与系统构建

[返回工程首页](../README.md)

正式镜像从 [Yocto 产品层](meta-rk3576-product/README.md) 构建。在 Ubuntu 项目根目录执行下列命令，目标目录需尚未创建。

```bash
bash bsp/meta-rk3576-product/prepare.sh "$HOME/k7-kit"
cd "$HOME/k7-kit"
sha256sum -c --quiet handoff.sha256
```

交接目录保留原有的 `meta-rk3576-product/` 和 `inputs/` 两个入口。整机版本、编译环境和镜像验证见产品层说明。应用源码导出会转换为配方固定的内部路径，归档中仍可看到 support 字样。

| 范围 | 正式镜像配方 | 调试与维护 |
|---|---|---|
| 内核与摄像头 | [内核配方](meta-rk3576-product/recipes-kernel/) | [驱动](drivers/README.md) · [内核构建](kernel/build-kernel.sh) |
| 引导、设备树与 FIT | [引导配方](meta-rk3576-product/recipes-bsp/) | [U-Boot 构建](uboot/build-uboot.sh) |
| 摄像头服务 | [应用配方](meta-rk3576-product/recipes-apps/camera/) | [交叉工具链](platform/k7-buildroot-toolchain.cmake) |
| 系统升级 | [系统配方](meta-rk3576-product/recipes-core/) | [OTA](../ota/README.md) · [设备维护](yocto/README.md) |

内核和 U-Boot 的独立脚本依赖本地 SDK。要让调试改动进入正式镜像，还需更新对应产品配方或其固定输入，并核对摘要。
