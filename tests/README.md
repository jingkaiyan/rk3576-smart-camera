# 按功能选择测试

[返回项目首页](../README.md) · 实机报告（本地资料）

测试程序和脚本按功能分组。依赖板端环境的联合验证集中在 [board](board/)。请从项目根目录运行命令。硬件脚本可能启动相机或修改运行状态，运行前先检查参数。

| 功能 | C++ 测试 | 配套脚本 |
|---|---|---|
| ISP 与采集 | [camera](camera) | [传感器模式](camera/test_k7_imx415_profiles.py) |
| 帧租约与内存 | [buffers](buffers) | [租约检查](buffers/test_g12_leases.py) · [DMA 所有权](buffers/test_dma_owner.py) |
| 本地显示 | [display](display) | [DRM 提交](display/test_drm_submit_probe.py) |
| 视觉检测 | [ai](ai) | [AI 迁移统计](ai/check_ai_cluster.py) |
| 线程与系统 | [system](system) | [调度分析](buffers/analyze_capture_scheduler.py) · [内核追踪](system/test_kernel_video_trace_probe.py) |
| 编码与声音 | [encoder](encoder) · [audio](audio) | [编码与传输约束](network/test_hevc_srt_contract.py) |
| 实时观看 | [network](network) · [sync](sync) | [SRT 恢复](network/test_srt_recovery.py) · [音画同步](network/test_network_av_sync.py) |
| 录像与存储 | [recording](recording) | [事件录像](recording/test_event_recording.py) |
| 业务会话 | [media](media) · [control](control) | [控制服务](control/test_ipc_service.py) |

已按首页命令配置和构建后，可用 `ctest --test-dir build/clean-func -N` 列出测试，或用 `ctest --test-dir build/clean-func -R 'dma|lease' --output-on-failure` 筛选名称包含 dma 或 lease 的用例。

## SRT 故障回环

按[项目首页](../README.md)构建主机程序后，可运行以下测试。测试只在本机收发合成数据，使用 19871 至 19874 端口。

```bash
python3 tests/network/test_stream_faults.py --project . --build build/clean-func -v
```

覆盖音视频进度和语音活动统计、接收端中断、发送端中断、无可用对端时的诊断信息脱敏。Qt 的三个可选并发测试使用独立的本地 SRT 接收器，代码见 [接收器](display/qt_media_test_receiver.hpp)。
