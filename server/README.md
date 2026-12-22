# 观看服务

[返回工程首页](../README.md) · [部署说明](stream-gateway/README.md)

| 功能 | 入口 |
|---|---|
| 登录、会话与观看权限 | [watch_server.py](stream-gateway/watch_server.py) |
| SRT 接入和 SRS 分发 | [传输](stream-gateway/srs_transport.py) · [工作进程](stream-gateway/srs_worker.py) · [SRS 配置](../config/srs/) |
| 录像接口 | [recording_api.py](stream-gateway/recording_api.py) |
| 设备端服务配置 | [cloud-camera](cloud-camera/) |

[部署脚本](stream-gateway/deploy-lab.sh) 在 Ubuntu 从 server 读取代码，打包时转换为实验室已用的 support/stream-gateway 路径。无需为本次目录调整重启网关。
