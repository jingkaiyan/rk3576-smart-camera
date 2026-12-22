# SRT 观看网关

开发文件放 Ubuntu 项目目录。实验室运行目录为 /home/yf_disk/jky/rk3576-yocto/gateway。现有部署使用 rk3576-lab-media 和 rk3576-lab-watch 两个用户服务。deploy-lab.sh 只更新应用源码，私有配置、SRS 和依赖需另行准备。

K7 主路发布到 SRS 的 UDP 8890。srs_transport.py 申请板端租约并管理工作进程。srs_worker.py 读取主流，辅档复用主流 AAC。srt_io.py 用 libsrt 发送加密 TS。联调基线为 1080p60 和 720p30。网关兼容配置的 2160、1080、720 分别对应 UDP 34610、34611、34612。同一时刻只允许一种辅档。手机从网关申请观看凭据，不发放发布密钥。

服务器私有 srs.json 指定 ingest=srt、main_codec=hevc、srt_library、board、control_token、direct_host 和 srt_host。不要把发布密钥写入版本库。HTTPS 用于控制、元数据、下载和录像回看。排障时同时检查 SRS、工作进程、K7 租约和手机超时丢包。
