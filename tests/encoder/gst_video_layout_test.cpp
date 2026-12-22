#include "gst_video_layout.hpp"
#include <iostream>
#include <stdexcept>

void check(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

int main(int argc, char** argv)
{
    gst_init(&argc, &argv);
    try
    {
        auto* source = gst_buffer_new_allocate(nullptr, 1920 * 1088 * 3 / 2, nullptr);
        gsize offsets[4]{0, 1920 * 1088, 0, 0};
        gint strides[4]{1920, 1920, 0, 0};
        auto* meta = gst_buffer_add_video_meta_full(source,
                                                    GST_VIDEO_FRAME_FLAG_NONE,
                                                    GST_VIDEO_FORMAT_NV12,
                                                    1920,
                                                    1080,
                                                    2,
                                                    offsets,
                                                    strides);
        check(meta, "source meta");
        auto* wrapped = gst_buffer_new_allocate(nullptr, 1920 * 1088 * 3 / 2, nullptr);
        gst_buffer_copy_into(wrapped, source, GST_BUFFER_COPY_META, 0, -1);
        check(rkrobot::preserve_video_layout(wrapped, *meta), "restore wrapped metadata");
        auto* restored = gst_buffer_get_video_meta(wrapped);
        check(restored && restored->offset[1] == 1920 * 1088,
              "must preserve padded chroma offset, not infer height 1080");
        check(rkrobot::preserve_video_layout(wrapped, *meta), "idempotent metadata");
        restored->offset[1] = 1920 * 1080;
        check(!rkrobot::preserve_video_layout(wrapped, *meta), "reject conflicting layout");
        gst_buffer_unref(wrapped);
        gst_buffer_unref(source);
        std::cout << "padded NV12 wrap and conflicting layout checks passed\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
