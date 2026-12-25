/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

extern "C" {
#include <libavutil/pixfmt.h>
}

namespace TrophyBackend {

// Independent properties: BT.709/sRGB primaries and transfer do NOT imply a
// BT.709 RGB-to-YUV matrix. Packed-RGB NVENC uses limited-range BT.601.
struct VideoColorInfo {
    AVColorPrimaries primaries = AVCOL_PRI_UNSPECIFIED;
    AVColorTransferCharacteristic transfer = AVCOL_TRC_UNSPECIFIED;
    AVColorSpace matrix = AVCOL_SPC_UNSPECIFIED;
    AVColorRange range = AVCOL_RANGE_UNSPECIFIED;

    bool operator==(const VideoColorInfo &) const = default;

    static constexpr VideoColorInfo sdrRecording() {
        return {AVCOL_PRI_BT709, AVCOL_TRC_IEC61966_2_1, AVCOL_SPC_BT470BG, AVCOL_RANGE_MPEG};
    }

    // AVFrame and AVCodecContext use colorspace; AVCodecParameters uses
    // color_space. Keep both explicit instead of preprocessor-testing enums.
    template <typename T>
    static VideoColorInfo from(const T *value) {
        return {value->color_primaries, value->color_trc, value->colorspace, value->color_range};
    }
    template <typename T>
    void apply(T *value) const {
        value->color_primaries = primaries;
        value->color_trc = transfer;
        value->colorspace = matrix;
        value->color_range = range;
    }
    template <typename T>
    void applyToParameters(T *value) const {
        value->color_primaries = primaries;
        value->color_trc = transfer;
        value->color_space = matrix;
        value->color_range = range;
    }
};

} // namespace TrophyBackend
