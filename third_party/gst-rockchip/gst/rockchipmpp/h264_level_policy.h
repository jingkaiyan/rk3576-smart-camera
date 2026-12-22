/* Progressive 8-bit AVC level policy. Annex A numeric limits cross-checked
 * against FFmpeg libavcodec/h264_levels.c; no FFmpeg runtime dependency.
 * Auto keeps the project's legacy Level-4 compatibility floor. */
#ifndef RK_H264_LEVEL_POLICY_H
#define RK_H264_LEVEL_POLICY_H
#include <stdint.h>
#include <stddef.h>

typedef struct {
    unsigned idc, frame_mbs, dpb_mbs, max_br_kbps;
    uint64_t mbs_per_second;
} RkH264LevelLimit;

static inline unsigned
rk_h264_select_level(unsigned width, unsigned height, unsigned fps_n, unsigned fps_d,
                     uint64_t peak_bps, unsigned profile, unsigned requested)
{
    static const RkH264LevelLimit limits[] = {
        {10, 99, 396, 64, 1485}, {11, 396, 900, 192, 3000},
        {12, 396, 2376, 384, 6000}, {13, 396, 2376, 768, 11880},
        {20, 396, 2376, 2000, 11880}, {21, 792, 4752, 4000, 19800},
        {22, 1620, 8100, 4000, 20250}, {30, 1620, 8100, 10000, 40500},
        {31, 3600, 18000, 14000, 108000}, {32, 5120, 20480, 20000, 216000},
        {40, 8192, 32768, 20000, 245760}, {41, 8192, 32768, 50000, 245760},
        {42, 8704, 34816, 50000, 522240}, {50, 22080, 110400, 135000, 589824},
        {51, 36864, 184320, 240000, 983040}, {52, 36864, 184320, 240000, 2073600}
    };
    if (!width || !height || width > 16384 || height > 16384 || !fps_n || !fps_d
        || fps_n > 1000000 || fps_d > 1000000 || !peak_bps
        || (profile != 66 && profile != 77 && profile != 100)) return 0;
    const uint64_t columns = ((uint64_t)width + 15) / 16;
    const uint64_t rows = ((uint64_t)height + 15) / 16;
    const uint64_t frame = columns * rows;
    /* Use the stricter VCL bitrate factor, and reserve four reference frames.
     * SPS regression separately verifies the real encoder's DPB requirement. */
    const uint64_t factor = profile == 100 ? 1250 : 1000;
    for (size_t index = 0; index < sizeof(limits) / sizeof(limits[0]); ++index) {
        const RkH264LevelLimit *limit = &limits[index];
        if (requested ? limit->idc != requested : limit->idc < 40) continue;
        if (frame > limit->frame_mbs || frame * 4 > limit->dpb_mbs
            || columns * columns > (uint64_t)8 * limit->frame_mbs
            || rows * rows > (uint64_t)8 * limit->frame_mbs
            || frame * fps_n > limit->mbs_per_second * fps_d
            || peak_bps > limit->max_br_kbps * factor) continue;
        return limit->idc;
    }
    return 0;
}
#endif
