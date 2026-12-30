/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <cstring>

extern "C" {
#include <libavformat/avformat.h>
}

inline constexpr char kShareMixTag[] = "trophy-share-mix";

inline bool isShareMix(const AVStream *stream) {
    if (stream->codecpar->codec_type != AVMEDIA_TYPE_AUDIO)
        return false;
    const auto *tag = av_dict_get(stream->metadata, kShareMixTag, nullptr, 0);
    return tag && std::strcmp(tag->value, "1") == 0;
}
