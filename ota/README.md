# OTA 开发与离线验证

[项目首页](../README.md) · [产品配方](../bsp/meta-rk3576-product/recipes-core/) · 验收记录（本地资料）

从 [g6](g6/) 进入当前验证流程。f12 至 f112 对应 F1 各阶段的实现和工具，部分脚本固定了当时的版本号。

| 工作 | 入口 |
|---|---|
| 启动槽选择和故障回退 | [U-Boot 选择逻辑](../bsp/meta-rk3576-product/recipes-bsp/uboot/files/selector.inc) · [离线测试](g6/test.sh) |
| 断点续传和分块校验 | [索引生成](f17/index.py) · [断点续传](g6/resume.py) |
| 信任链和签名 | [证书配置](g6/profile.py) · [临时签名](g6/sign-test.sh) |
| 升级事务和写后回读 | [事务](g6/transaction.sh) · [双槽检查](g6/slots.sh) |

## 用新镜像进行离线签名演练

在已准备 RAUC 主机工具和测试依赖的 Ubuntu 项目根目录运行。将 `artifacts` 指向含有 `k7-unsigned/` 的镜像输出目录。脚本使用一次性测试密钥，生成的包只供本地验证。

```bash
export K7_OTA_TEST_DIR="$(mktemp -d "$PWD/build/ota-test.XXXXXX")"
ln -s "$(realpath "$artifacts")" "$K7_OTA_TEST_DIR/artifacts"
bash ota/g6/sign-test.sh full
python3 ota/g6/verify-release.py
unset K7_OTA_TEST_DIR
```

未设置该变量时，签名测试与验签沿用 build/g6。其他历史故障测试仍使用原有基线目录。正式发布需要独立的版本、授权签名和设备验收。
