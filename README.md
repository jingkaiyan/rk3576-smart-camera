# RK3576 多核异构智能摄像头与实时流媒体系统

基于 **RK3576 + IMX415** 独立开发的嵌入式网络摄像头。设备在 Yocto Linux 上采集 **1080p60** 视频，同时完成 HDMI 本地预览、人形检测、事件录像和远程音视频传输。用户可以在 Android 手机上查看直播、切换画质、回放录像和发起固件升级。

在 K7 开发板与一加 13 的一次局域网联调中，板端 H.265 编码输出约 **60.03 fps**，手机实际显示约 **59.22 fps**。拔掉 HDMI 后，采集、检测、录像和直播仍可独立运行。

[整体架构](#整体架构) · [音视频处理流程](#音视频处理流程) · [工程亮点](#工程亮点) · [实机验证](#实机验证) · [技术栈](#技术栈) · [源码导读](#源码导读) · [构建与验证](#构建与验证) · [联系作者](#联系作者)

## 项目功能

| 使用场景 | 系统行为 |
| --- | --- |
| 本地监控 | Qt/QML 显示实时预览、绿色人形框和设备状态，支持抓拍与 HDMI 热插拔。 |
| 智能录像 | 结合人形检测与运动事件触发录像，保留触发前的画面，支持延录、事件合并、索引检索和存储空间管理。 |
| 手机观看 | Android 客户端提供自动、高清和流畅档位，支持音频播放、人形框叠加、截图、录像回看和连接诊断。 |
| 多人观看 | 网关按观看会话、码流档位和上行带宽选择 SRT 直连或经 SRS 分发。 |
| 远程维护 | 手机发起升级，设备独立完成下载、验签、写入和试启动。升级失败时可回退，双槽异常时可进入独立 Recovery。 |

## 整体架构

系统分为板端、服务端和 Android 客户端。下图中的实线表示数据流，虚线表示控制请求或状态交互。

```mermaid
flowchart TB
    subgraph Board["K7 开发板 · Yocto Linux"]
        Sensor["IMX415 + 麦克风"] --> Media["采集与媒体服务"]
        Media --> Display["DRM/KMS + Qt 本地预览"]
        Media --> Detect["RGA + RKNN 人形检测"]
        Detect -->|检测框| Display
        Media --> Encode["H.265 + AAC 编码"]
        Encode --> Store["事件录像与索引"]
        Detect -->|事件触发| Store
        Encode --> Sender["SRT 发送服务"]
        Update["RAUC + U-Boot 双槽升级"]
    end
    subgraph Backend["服务端"]
        Gateway["HTTPS 观看网关"]
        Server["SRS 与 SRT 分发进程"]
        Gateway -.->|分发调度| Server
    end
    Sender -->|按需上行| Server
    Sender -->|SRT 直连| Phone["Android 客户端"]
    Server -->|SRT 分发| Phone
    Phone -.->|鉴权与观看请求| Gateway
    Gateway -.->|申请与续期观看租约| Sender
    Phone -.->|发起升级| Update
```

**手机开播时如何选路？** 观看网关为会话分配有时限的访问凭据和媒体地址。多个用户请求同一档位、并发数在配置上限内、上行预算充足且没有服务端录像等冲突时，优先尝试板端直连。多人请求不同档位、超出预算或直连失败时，网关可以调度服务端分发。

直连表示媒体从板端发往手机。跨网段部署可借助 Tailscale 建立可达路径，底层是否经过中继取决于实际网络。HTTPS 负责鉴权、控制、元数据和录像回看，直播音视频通过 SRT 传输。

## 音视频处理流程

```mermaid
flowchart TB
    subgraph Video["视频采集与处理"]
        Cam["IMX415"] --> ISP["MIPI CSI-2 → RKCIF → RKISP"]
        ISP --> Capture["V4L2 / VB2 缓冲池"]
        Capture -->|导出 DMA-BUF| Main["1080p60 主路"]
        Capture --> Aux["共享辅路"]
        Main --> Preview["DRM/KMS 本地显示"]
        Main --> MPP["MPP 硬件编码"]
        Aux -->|720p30| MPP
        Aux --> RGA["RGA 缩放与颜色转换"]
        RGA --> NPU["RKNN 推理 → 检测框与事件"]
    end
    subgraph Audio["音频采集与处理"]
        Mic["麦克风"] --> PCM["ALSA / PCM"]
        PCM --> DSP["降噪与增益控制"]
        DSP --> AAC["AAC 编码"]
    end
    MPP -->|H.265| Mux["按时间戳封装 MPEG-TS"]
    AAC --> Mux
    Mux --> SRT["SRT 直连或服务端分发"]
    SRT --> TS["Android 解封装"]
    TS --> VDec["MediaCodec 视频解码"]
    TS --> ADec["AAC 解码与 AudioTrack 播放"]
    VDec --> Clock["按播放时钟协调声画"]
    ADec --> Clock
```

- **高清与流畅**分别使用 1080p60 主路和 720p30 辅路。辅档复用主路 AAC，切换画质时无需重新采集麦克风声音。
- **检测框**以元数据传递，由 Qt 和 Android 各自在显示层叠加。检测与编码可以按不同的帧率运行。
- **弱网恢复**结合接收状态、播放缓冲和解码进度处理积压。自动模式可在网络恶化时降档，网络恢复后再升档。音频沿用手机系统默认输出。

## 工程亮点

### 1. 让同一帧供显示和编码复用

采集服务通过 `V4L2_MEMORY_MMAP` 申请由驱动管理的缓冲区，再用 `VIDIOC_EXPBUF` 导出 DMA-BUF。跨进程传帧时，通过 Unix 域套接字和 `SCM_RIGHTS` 传递文件描述符，配合帧序号和租约管理缓冲区归还。

**零 CPU 帧拷贝的验证范围是 ISP 到 DRM 直显、ISP 到 MPP 直接导入两条路径。** AI 预处理、JPEG 抓拍和音频处理各有独立的数据访问方式。

### 2. 避免推理变慢拖住采集

摄像头每隔约 16.7 ms 产生一帧。若 AI 暂时只能处理 30 fps，排队处理每一帧会让检测框逐渐落后。感知线程优先取最新帧，并按场景和负载调整推理频率。编码和显示可继续按自身节奏消费帧。

启用集群调度策略后，线程在所属集群内由 Linux 调度，AI 工作线程不再逐帧切换大小核。

| CPU 集群 | 亲和性掩码 | 工作内容 |
| --- | --- | --- |
| Cortex-A72 · CPU4–7 | `0xF0` | UI 主线程、渲染、视频采集，优先保证界面响应与缓冲区周转 |
| Cortex-A53 · CPU0–3 | `0x0F` | 感知与 NPU 调度、硬件编码提交、抓拍、存储、网络和监控 |

CPU 线程负责组织任务，RGA 执行图像变换，NPU 运行模型，视频编码单元通过 MPP 完成压缩。具体配置见 [线程调度策略](src/system/thread_policy.hpp)。

### 3. 隔离界面故障，保留无屏业务

采集服务持有相机和缓冲池，Qt 作为独立消费者接收帧。界面异常退出时，采集侧回收该进程持有的帧引用，其他消费者继续工作。HDMI 恢复后，显示服务可以重新接入。

### 4. 把升级失败限制在非当前槽

升级包分块下载并校验，断网后可从已校验位置继续。设备验签后写入非当前槽并回读，确认写入完整才安排试启动。新系统通过健康检查后确认启动槽，试启动失败达到上限则回退。两个根系统均无法正常启动时，由独立 Recovery 提供救援入口。

## 实机验证

以下数据来自不同阶段的专项测试。主辅路帧率取自 Yocto 1.11.3 g7 与 Android 0.8.2 的整机联调。帧率、显示间隔和端到端动作延迟分别衡量不同环节。

| 测试场景 | 观测方法与结果 |
| --- | --- |
| K7 主路采集与编码 | 约 80 秒窗口内，采集、编码输入、编码输出均约 **60.03 fps**。 |
| 一加 13 高清直播 | 根据 SurfaceFlinger 的 551 个显示时间戳计算，实际显示 **59.22 fps**，帧间隔 P95 为 16.59 ms。 |
| 一加 13 流畅直播 | 343 个显示时间戳，实际显示 **30.06 fps**，帧间隔 P95 为 33.17 ms。 |
| AI 高负载窗口 | 约 80 秒内产生 4,768 个结果，平均 **59.71 fps**，结果年龄 P95 为 50.67 ms。另一次恢复测试中平均为 53.82 fps，推理频率随负载变化。 |
| Qt 异常退出 | 强制退出界面并持续拉流 40 秒，采集进程保持运行，回收 7 个在途帧引用，未观察到 MPEG-TS 连续性缺口。 |
| 升级故障恢复 | 实机验证断网续传、下载及写槽阶段断电、试启动失败回退和独立 Recovery 救援。 |

## 技术栈

| 层次 | 技术与用途 |
| --- | --- |
| BSP 与系统 | Yocto、BitBake、U-Boot、Linux 6.1、设备树、systemd、RAUC |
| 板端开发 | C/C++17、CMake、POSIX 线程、Unix 域套接字、DMA-BUF |
| 视觉与显示 | V4L2/VB2、RKISP、RGA、RKNN、DRM/KMS、Qt/QML |
| 音视频 | GStreamer、RK MPP、ALSA、H.265/HEVC、AAC、MPEG-TS |
| 网络与客户端 | libsrt、SRS、Python 观看网关、Android Java、ExoPlayer、MediaCodec、AudioTrack |
| 性能分析 | perf、ftrace、eBPF、SurfaceFlinger 显示统计 |

## 源码导读

建议先沿着一帧视频阅读 [采集服务](src/camera/dma_capture_service.cpp) → [跨进程传帧](src/buffers/dma_frame_ipc.cpp) → [共享编码器](src/encoder/shared_video_encoder.cpp) → [SRT 直连](src/network/srt_direct.cpp) → [手机接收与播放](android/app/src/main/java/com/jky/camera/SrtSession.java)。

<details>
<summary>展开查看板端模块、测试、Android、网关与 BSP 源码入口</summary>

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

**手机、网关和固件快捷入口**

| 功能 | 直接打开 |
|---|---|
| Android 主界面与播放 | [主界面](android/app/src/main/java/com/jky/camera/MainActivity.java) · [直播](android/app/src/main/java/com/jky/camera/LivePlayer.java) · [SRT 会话](android/app/src/main/java/com/jky/camera/SrtSession.java) · [录像回放](android/app/src/main/java/com/jky/camera/RecordingPlayer.java) |
| 手机端诊断与升级 | [声画时钟](android/app/src/main/java/com/jky/camera/LiveClock.java) · [人形框](android/app/src/main/java/com/jky/camera/PersonOverlay.java) · [固件更新](android/app/src/main/java/com/jky/camera/FirmwarePanel.java) |
| 服务端分发 | [观看服务](server/stream-gateway/watch_server.py) · [SRS](server/stream-gateway/srs_transport.py) · [录像接口](server/stream-gateway/recording_api.py) |
| 驱动与构建 | [IMX415](bsp/drivers/imx415.c) · [设备树](bsp/drivers/rk3576-k7-imx415.dts) · [产品层源码打包](bsp/meta-rk3576-product/export.py) · [启动槽选择](bsp/meta-rk3576-product/recipes-bsp/uboot/files/selector.inc) |

</details>

## 构建与验证

### 1. 获取源码并检查目录

在安装了 Git、Make 和 Python 3 的 Ubuntu 环境中执行以下命令。目录检查会核对本地链接、CMake 源文件路径，并试运行 Yocto 应用源码导出。

```bash
git clone https://github.com/jingkaiyan/rk3576-smart-camera.git
cd rk3576-smart-camera
make check-layout
```

### 2. 在主机运行模拟构建与测试

需要提前准备 CMake、C++17 编译器、GStreamer 等开发依赖。以下命令沿用开发工作区的 pkg-config 路径，硬件编码、NPU 和传感器时序仍需在目标板上验证。

```bash
export PKG_CONFIG_PATH="$PWD/build/host-gst-dev/pkgconfig:${PKG_CONFIG_PATH:-}"
cmake -S . -B build/clean-func -DCMAKE_BUILD_TYPE=Debug -DRKROBOT_GST_SIMULATION=ON -DRKROBOT_LOCAL_CONTROL=ON
cmake --build build/clean-func -j4
ctest --test-dir build/clean-func --output-on-failure
python3 tests/network/test_hevc_srt_contract.py
```

### 3. 构建目标板镜像和客户端

| 目标 | 准备工作与入口 |
| --- | --- |
| 板端应用 | 准备 BSP 交叉编译 SDK，参考 [开发工具](tools/README.md) 与 [测试导航](tests/README.md)。 |
| Yocto 系统 | 阅读 [BSP 导航](bsp/README.md) 和 [产品层构建说明](bsp/meta-rk3576-product/README.md)。另行准备 `third_party/vendor/g5/` 中的输入文件，按 [校验清单](bsp/meta-rk3576-product/inputs.sha256) 核对。 |
| 观看服务 | 按 [网关说明](server/stream-gateway/README.md) 配置 SRS、设备地址、私有凭据和可达的 SRT 端口。 |
| Android | 准备 Android 开发环境和网关地址，参考 [客户端构建说明](android/README.md)。手机需要支持目标档位的 HEVC 解码。 |
| 固件升级 | 参考 [OTA 开发与验证](ota/README.md)，先用测试密钥完成离线演练，再按部署环境配置签名和信任链。 |

**源码发布范围**　仓库不包含内部研发文档及配图、构建产物、设备凭据和 Fast DDS 示例测试私钥。部署前请配置自己的 SSH 授权公钥，使用 `provision-slot.sh` 时由本地环境提供 `K7_USER_PASSWORD`。签名私钥和设备密钥应保留在仓库外。

## 联系作者

**Mr Jing** · 独立开发者  
**QQ**　2624221890  
**GitHub**　[jingkaiyan](https://github.com/jingkaiyan)

欢迎通过 [Issues](https://github.com/jingkaiyan/rk3576-smart-camera/issues) 交流 BSP 适配、视频缓冲区管理、端侧推理与实时传输问题。
