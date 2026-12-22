# RK3576 多核异构智能摄像头

项目工作目录为 `/home/jky/RK3576项目`。设备运行 Yocto，板端由 C++、GStreamer、RK MPP、RKNN 和 Qt 组成，手机使用 Android 原生客户端。

## 从这里开始

| 任务 | 入口 |
|---|---|
| 阅读采集、编码、AI 和显示逻辑 | [板端源码](src/) · [测试导航](tests/README.md) |
| 构建系统、内核和启动程序 | [BSP 导航](bsp/README.md) · [Yocto 产品构建](bsp/meta-rk3576-product/README.md) |
| 开发手机端或观看网关 | [Android](android/README.md) · [服务器](server/README.md) |
| 检查升级包、断点续传与回退 | [OTA 验证](ota/README.md) |
| 查找设计、实测与故障记录 | 文档索引（本地资料） |

## 按功能找代码

第一次阅读建议从 [采集服务](src/camera/dma_capture_service.cpp) 开始，沿着 [帧传递](src/buffers/dma_frame_ipc.cpp) 看显示和编码两个消费者。想了解人形框如何产生，可以直接看 [AI 工作线程](src/ai/detection_worker.cpp)。

```text
IMX415 → ISP → V4L2 → DMA-BUF ┬→ DRM/KMS + Qt 本地预览
                              ├→ MPP H.265 → 事件录像 / SRT 直播
                              └→ 辅路 → RGA → RKNN → 人形框和事件
麦克风 → 音频处理 → AAC → 音视频封装 → SRT 直连或 SRS 转发 → Android
```

| 想了解的功能 | 主要实现 | 相关测试 |
|---|---|---|
| 相机、ISP、V4L2 与辅路 | [camera](src/camera) · [camera_capture.cpp](src/camera/camera_capture.cpp) | [测试](tests/camera) |
| DMA-BUF、租约与队列 | [buffers](src/buffers) · [dma_frame_ipc.cpp](src/buffers/dma_frame_ipc.cpp) | [测试](tests/buffers) |
| Qt 界面、QML 与 DRM | [display](src/display) · [qt_video.qml](src/display/qt_video.qml) | [测试](tests/display) |
| 图像预处理、RKNN 与运动检测 | [ai](src/ai) · [detection_worker.cpp](src/ai/detection_worker.cpp) | [测试](tests/ai) |
| MPP 编码与 JPEG 抓拍 | [encoder](src/encoder) · [shared_video_encoder.cpp](src/encoder/shared_video_encoder.cpp) | [测试](tests/encoder) |
| 麦克风、降噪与播放 | [audio](src/audio) · [shared_audio_source.cpp](src/audio/shared_audio_source.cpp) | [测试](tests/audio) |
| 音画时钟与时间戳 | [sync](src/sync) · [media_timeline.cpp](src/sync/media_timeline.cpp) | [测试](tests/sync) |
| 媒体管线与会话 | [media](src/media) · [media_pipeline.cpp](src/media/media_pipeline.cpp) | [测试](tests/media) |
| SRT 直连、设备发现与网络恢复 | [network](src/network) · [srt_direct.cpp](src/network/srt_direct.cpp) | [测试](tests/network) |
| 事件录像、索引与存储 | [recording](src/recording) · [event_recording.cpp](src/recording/event_recording.cpp) | [测试](tests/recording) |
| 控制协议与进程通信 | [control](src/control) · [media_control.cpp](src/control/media_control.cpp) | [测试](tests/control) |
| 大小核调度、资源监控与追踪 | [system](src/system) · [thread_policy.hpp](src/system/thread_policy.hpp) | [测试](tests/system) |

## 手机、网关和固件快捷入口

| 功能 | 直接打开 |
|---|---|
| Android 主界面与播放 | [主界面](android/app/src/main/java/com/jky/camera/MainActivity.java) · [直播](android/app/src/main/java/com/jky/camera/LivePlayer.java) · [SRT 会话](android/app/src/main/java/com/jky/camera/SrtSession.java) · [录像回放](android/app/src/main/java/com/jky/camera/RecordingPlayer.java) |
| 手机端诊断与升级 | [声画时钟](android/app/src/main/java/com/jky/camera/LiveClock.java) · [人形框](android/app/src/main/java/com/jky/camera/PersonOverlay.java) · [固件更新](android/app/src/main/java/com/jky/camera/FirmwarePanel.java) |
| 服务端分发 | [观看服务](server/stream-gateway/watch_server.py) · [SRS](server/stream-gateway/srs_transport.py) · [录像接口](server/stream-gateway/recording_api.py) |
| 驱动与构建 | [IMX415](bsp/drivers/imx415.c) · [设备树](bsp/drivers/rk3576-k7-imx415.dts) · [产品层源码打包](bsp/meta-rk3576-product/export.py) · [启动槽选择](bsp/meta-rk3576-product/recipes-bsp/uboot/files/selector.inc) |

## 工程目录

- [手机端](android) · [观看网关](server/stream-gateway) · [SRS 配置](config/srs)
- [Yocto 产品层](bsp/meta-rk3576-product) · [BSP](bsp/platform) · [驱动](bsp/drivers) · [OTA](ota)
- [测试脚本](tests/README.md) · [硬件工具](tools) · [模型](models) · [运行配置](config)

板端代码按功能放在 `src/<模块>/`，头文件与实现放在一起。修改源码后在根目录运行 CMake。Yocto 导出时会恢复配方要求的平铺结构，各模块的源文件名应保持唯一。构建输出位于 `build/`，交付物位于 `releases/`。历史记录中的旧文件名可在对应模块按文件名查找。

## 方案与验收记录

- V7 交付基线和 OTA 验收（本地资料）
- 1080p60 主辅路、声音与多用户分发（本地资料）
- [Android](android/README.md) · [网关](server/stream-gateway/README.md) · [系统维护](bsp/yocto/README.md)
- 研发记录索引（本地资料） · 早期清理范围和验证边界（本地资料）

## 目录与构建检查

重构后清理范围与验证记录（本地资料）

在项目根目录执行 `make check-layout` 可以检查文档链接、CMake 文件路径和 Yocto 应用源码导出。它只在主机运行，不访问开发板。交叉编译缓存和版本验收记录保留在 `build/`。原根目录证书和私钥存放在 `config/private/`，仅供本机使用。

## 在现有 Ubuntu 工作区验证

```bash
export PKG_CONFIG_PATH="$PWD/build/host-gst-dev/pkgconfig:${PKG_CONFIG_PATH:-}"
cmake -S . -B build/clean-func -DCMAKE_BUILD_TYPE=Debug -DRKROBOT_GST_SIMULATION=ON -DRKROBOT_LOCAL_CONTROL=ON
cmake --build build/clean-func -j4
ctest --test-dir build/clean-func --output-on-failure
python3 tests/network/test_hevc_srt_contract.py
```

板端交叉编译依赖已配置的 BSP SDK。详见 [工具说明](tools/README.md)。构建、签名和部署分别执行。请保留设备专用数据、发布证据、签名材料和原始 SDK，避免直接清空 build 目录。

## GitHub 源码版说明

内部文档及配图、构建产物和设备凭据不随源码发布。完整 Yocto 构建需另备 third_party/vendor/g5/ 下的输入文件，校验清单见 bsp/meta-rk3576-product/inputs.sha256。部署前请自行配置 SSH 授权公钥，使用 provision-slot.sh 时由本地环境提供 K7_USER_PASSWORD。Fast DDS 示例和测试私钥已省略。
