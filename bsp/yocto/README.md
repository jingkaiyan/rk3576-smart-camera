# K7 Yocto 系统维护

最近实机验收记录为 1.14.5，详见 OTA 验收（本地资料）。实际运行版本和启动槽请从设备读取。

```bash
ssh "jky@$K7_IP"
sudo k7-bootctl status
sudo k7-resources status
findmnt /
lsblk
```

## 版本与恢复

- 系统 A/B、独立 Recovery、设备数据分区分别管理。资源代次与系统槽位分别查验。Android 发起更新后由设备执行下载、验签和安装。
- 下载或未切换前写入中断，先检查断点及活动槽。试启动失败、确认回退和人工救援有不同处理步骤，见 F1.12 故障验收（本地资料）。
- V7（本地资料） 保留各阶段的签名、回读、健康确认和回退证据。

## 构建入口

[产品层](../meta-rk3576-product/README.md) 用于正式镜像构建。meta-k7 保留早期配方。fhd60 保存传感器补丁和应用构建脚本。ota/f19 管理签名资源，ota/f111 和 ota/f112 包含升级与故障验收。历史打包脚本固定了版本和输入镜像，新发布需使用新版本、匹配签名资源并重新验证。不要把设备证书或 Tailscale 身份打进通用镜像。实验室构建范围限于 `/home/yf_disk/jky/rk3576-yocto`。

## 在 Ubuntu 校验服务器产物

当服务器的 e2fsck 报不支持 FEATURE_C12 时，保留原镜像，将整套产物按原文件名复制到 Ubuntu，使用项目已有的 e2fsprogs 1.47.0。在项目根目录运行以下命令，参数 `artifacts` 为镜像及 k7-unsigned 所在目录。

```bash
PATH="$PWD/build/g5/host/bin:$PATH" python3 -B bsp/meta-rk3576-product/verify.py "$artifacts"
bash ota/g6/check-fit-init.sh "$artifacts"
```

随后按 [OTA 离线演练](../../ota/README.md) 验证新版本。
