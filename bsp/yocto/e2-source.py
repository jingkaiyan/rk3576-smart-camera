"""Export the configured CMake target closure without host toolchains or objects.
Run after Qt moc/rcc generation in build/bsp-display-app."""
from pathlib import Path as P
import shlex, shutil, subprocess, tempfile
b=P('build/bsp-display-app')
sysroot=P('build/bsp-sdk/rootfs-display-out/host/aarch64-buildroot-linux-gnu/sysroot/usr')
targets='dma_session video_ui stream_service monitor_service display_setup camera_substreams srt_control srt_link srt_direct srt_udp_proxy k7_signal resource_status dma_capture_service rkcam-memstat rkcam-trace'.split()
def export(root):
    def copy(p,d=None):
        d=root/(d or p)
        d.parent.mkdir(parents=True,exist_ok=True)
        shutil.copyfile(p,d)
    for pattern in ('src/*/*.hpp','*.h','*.inc','third_party/libfvad/**/*.h','third_party/qt-qpa-5.15.13/*.h','third_party/sdk/rknn-2.3.0/include/*.h'):
        for p in P('.').glob(pattern):copy(p)
    for name in 'qt5 srt rga glib-2.0 gstreamer-1.0 libdrm drm rockchip openssl alsa EGL GLES2 GLES3 GLES KHR json-c'.split():
        p=sysroot/'include'/name
        if p.exists():shutil.copytree(p,root/'sdk'/name)
    rtc=root/'sdk/gstreamer-1.0/gst/webrtc'
    if rtc.is_dir():shutil.rmtree(rtc)
    for p in (sysroot/'include').glob('*.h'):
        if p.name.startswith(('xf86','gbm','sqlite','asound','png','jpeg','jmore','jconfig','jerror','zlib','zconf','drm','json')):copy(p,'sdk/'+p.name)
    copy(sysroot/'lib/glib-2.0/include/glibconfig.h','sdk/glibconfig.h')
    rules=['all: '+' '.join(targets)]
    visited=set()
    inc='-I. -Isrc/ai -Isrc/audio -Isrc/buffers -Isrc/camera -Isrc/control -Isrc/display -Isrc/encoder -Isrc/media -Isrc/network -Isrc/recording -Isrc/sync -Isrc/system -Ithird_party/libfvad/include -Ithird_party/libfvad/src -Ithird_party/sdk/rknn-2.3.0/include '+' '.join('-isystem sdk/'+x for x in '. qt5 qt5/QtCore qt5/QtGui qt5/QtNetwork qt5/QtQml qt5/QtQuick qt5/QtQmlModels glib-2.0 gstreamer-1.0 libdrm rga json-c'.split())
    def target(name,archive=False):
        if name in visited:return
        visited.add(name)
        folder=b/'CMakeFiles'/(name+'.dir')
        args=shlex.split((folder/'link.txt').read_text().splitlines()[0])
        defs=' '.join(line.split('=',1)[1] for line in (folder/'flags.make').read_text().splitlines() if '_DEFINES =' in line)
        objs=[]
        for arg in args:
            if not arg.endswith('.o'):continue
            src=P(arg.split('.dir/',1)[1][:-2])
            if not src.exists():src=b/src
            copy(src)
            obj=name+'__'+str(src).replace('/','_')+'.o'
            objs.append(obj)
            compiler='$(CC) $(CFLAGS) -std=gnu11' if src.suffix=='.c' else '$(CXX) $(CXXFLAGS) -std=gnu++17'
            rules.append(f'{obj}: {src}\n\t{compiler} $(CPPFLAGS) -DNDEBUG -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE -g0 -fPIC -pthread {defs} {inc} -c $< -o $@')
        if archive:
            rules.append('lib'+name+'.a: '+' '.join(objs)+'\n\t$(AR) rcs $@ $^')
            return
        libs=[]
        for arg in args[args.index('-o')+2:]:
            if arg.endswith('.a'):
                target(arg[3:-2],True)
                objs.append(arg)
            elif '.so' in arg and not arg.startswith('-'):libs.append('-l:'+P(arg).name)
            elif arg.startswith('-l'):libs.append(arg)
            elif arg.startswith('-Wl,'):continue
            else: raise ValueError(arg)
        rules.append(name+': '+' '.join(objs)+'\n\t$(CXX) $(LDFLAGS) -o $@ -L$(MEDIA) -Wl,-rpath-link,$(MEDIA),--disable-new-dtags,-rpath,/opt/k7-media/lib:/opt/rk3576/lib -Wl,--start-group $^ '+' '.join(libs)+' -ldl -pthread -Wl,--end-group')
    for n in targets:target(n)
    (root/'Makefile').write_text('\n\n'.join(rules)+'\n')
    print(len(visited),'targets',len(rules),'rules')
with tempfile.TemporaryDirectory() as d:
    export(P(d))
    subprocess.run(['tar','--sort=name','--owner=0','--group=0','--mtime=@1700000000','-C',d,'-czf','build/e2/k7-source.tar.gz','.'],check=True)
