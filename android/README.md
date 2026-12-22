# RK3576 Camera 0.9.0

在 Ubuntu 项目根目录运行 `bash android/build.sh -Pgateway="$K7_GATEWAY"`。调试包在 releases/android，覆盖安装须沿用原签名。私钥及登录信息只放在私有配置。

登录后由 GatewayClient 获取观看租约。按观看租约连接 SRT 直连或分发入口。SRT 传输 MPEG-TS，视频固定 HEVC，音频 AAC。手机须支持相应分辨率的 HEVC 解码。音频走系统默认输出。录像回看走单独的 HTTPS 文件接口。

用 `adb logcat -s K7Srt:I libsrt:W` 查看路径、解码格式、播放帧率、缓冲、首帧与超时丢包。缓冲时长和首帧时间均不能代替动作延迟。详见 docs/20261215_HEVC与SRT切换及播放排障.md。
