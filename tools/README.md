# 工程支持目录

在项目根目录执行命令。

- 设备 [Yocto 维护](../bsp/yocto/README.md) 与 [BSP](../bsp/platform/README.md) 分开管理。
- 现有 SDK 环境执行 `bash bsp/yocto/fhd60/build-app.sh`，产物位于 build/fhd/current。检查 model.rknn 与已验收的模型一致。
- `python3 bsp/yocto/e2-source.py` 从已生成的 CMake 链接记录和 Qt 生成文件导出源码。运行前需构建脚本列出的全部目标并准备 build/e2 目录，默认覆盖该目录下的源码包。
- [观看网关](../server/stream-gateway/README.md) 独立部署。config/private 保存本地私有配置，不进入分发包。

## rkmon 离线开发

[适配源码](rkmon/source/) 和 [上游差异](rkmon/rk3576.patch) 保留在工具目录。正式镜像使用 [产品配方](../bsp/meta-rk3576-product/recipes-support/rkmon/) 的独立输入。Ubuntu 本机离线 Go 工具链和模块位于 build/rkmon，清理时请保留 go 和 go-cache。以下命令从项目根目录执行，仅更新本地测试程序。

```bash
(
  export GOROOT="$PWD/build/rkmon/go" GOPATH="$PWD/build/rkmon/go-cache"
  export GOCACHE="$PWD/build/rkmon/cache" GOPROXY=off GOTOOLCHAIN=local
  output="$PWD/build/rkmon/rkmon-arm64"
  cd tools/rkmon/source || exit 1
  "$GOROOT/bin/go" test ./... &&
  GOOS=linux GOARCH=arm64 CGO_ENABLED=0 "$GOROOT/bin/go" build -o "$output" ./cmd/rkmon
)
```
