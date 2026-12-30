/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

extern "C" {
#include <libavformat/avformat.h>
}

inline constexpr char kShareMixTag[] = "trophy-share-mix";

inline bool isShareMix(const AVStream *stream) {
    const auto *tag = av_dict_get(stream->metadata, kShareMixTag, nullptr, 0);
    return stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && tag &&
           tag->value[0] == '1' && tag->value[1] == '\0';
}
