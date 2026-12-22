"""Build a board-local substream load probe with no network or file sink."""
from pathlib import Path
import subprocess, shlex
root = Path(__file__).resolve().parents[2]
out = root/'build/zddr'
build = root/'build/bsp-display-app'
src = (root/'src/camera/camera_substreams.cpp').read_text()
a = src.index('            " ! srtsink')
b = src.index('        GError*', a)
src = src[:a]+'''            " ! fakesink name=transport sync=false async=false enable-last-sample=false";
        (void)port;
        (void)key;
'''+src[b:]
a = src.index('        g_object_set(transport')
b = src.index('        gst_object_unref(transport)',a)
src = src[:a]+'''        auto* output = gst_element_get_static_pad(encoder_, "src");
        gst_pad_add_probe(output, GST_PAD_PROBE_TYPE_BUFFER,
            [](GstPad*, GstPadProbeInfo*, gpointer arg) {
                ++static_cast<Output*>(arg)->count_;
                return GST_PAD_PROBE_OK;
            }, this, nullptr);
        gst_object_unref(output);
'''+src[b:]
src = src.replace('    unsigned height_', '    std::atomic<unsigned> count_{0};\n    unsigned height_')
src = src.replace('callers_.load() > 0', 'std::to_string(height_) == g_getenv("TEST_HEIGHT")')
src = src.replace('auto net =', 'std::cerr<<"profile="<<height_<<" au="<<count_<<"\\n"; return maximum_; auto net =')
src = src.replace('    std::string key;','    std::string key = "local";')
src = src[:src.index('    if (!std::getline')]+src[src.index('    const bool shared'):]
assert 'srtsink' not in src and 'filesink' not in src
(out/'probe.cpp').write_text(src)
target = build/'CMakeFiles/camera_substreams.dir'
flags = dict(line.split(' = ',1) for line in (target/'flags.make').read_text().splitlines() if ' = ' in line)
link = shlex.split((target/'link.txt').read_text())
idx = link.index('-o')
subprocess.run(link[:idx-1]+shlex.split(flags['CXX_INCLUDES']+' '+flags['CXX_FLAGS'])+['-I'+str(root),str(out/'probe.cpp'),'-o',str(out/'probe')]+link[idx+2:],cwd=build,check=True)
