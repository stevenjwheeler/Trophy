/*
 * Trophy - Game recording and clipping
 * Copyright (C) 2026
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "AudioEncoder.h"

#include "CodecPacketPump.h"
#include "IEncoder.h"

#include <QDebug>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/version.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

namespace TrophyBackend {

AudioEncoder::AudioEncoder(QObject *parent) : QObject(parent) {}

AudioEncoder::~AudioEncoder() {
    cleanup();
}

bool AudioEncoder::initialize(const AudioEncoderConfig &config) {
    if (m_initialized) {
        cleanup();
    }

    // Find encoder. Only advertised codecs are accepted; anything else is
    // a caller bug, not something to silently remap.
    const AVCodec *codec = nullptr;
    if (config.codec == "opus") {
        codec = avcodec_find_encoder(AV_CODEC_ID_OPUS);
    } else if (config.codec == "aac") {
        codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    } else {
        qCritical() << "Unknown audio codec:" << config.codec;
        return false;
    }

    if (!codec) {
        qCritical() << "Audio codec not found:" << config.codec;
        return false;
    }

    m_codecCtx = avcodec_alloc_context3(codec);
    if (!m_codecCtx) {
        qCritical() << "Failed to allocate audio codec context";
        return false;
    }

    // Configure encoder
    m_codecCtx->sample_rate = config.sampleRate;
    m_codecCtx->bit_rate = config.bitrate * 1000;
    // Negotiate the sample format with the codec: prefer planar float, fall
    // back to the codec's first supported format (e.g. libopus wants S16).
    // FFmpeg 7.1+ exposes the list via avcodec_get_supported_config;
    // older releases (e.g. distro 6.x) still carry AVCodec.sample_fmts
    // (removed in FFmpeg 8, which is why the new API is preferred).
    m_sampleFmt = AV_SAMPLE_FMT_NONE;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 19, 100)
    const enum AVSampleFormat *fmts = nullptr;
    int numFmts = 0;
    if (avcodec_get_supported_config(m_codecCtx, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0,
                                     (const void **)&fmts, &numFmts) == 0 &&
        fmts) {
        for (int i = 0; i < numFmts; ++i) {
            if (fmts[i] == AV_SAMPLE_FMT_FLTP) {
                m_sampleFmt = AV_SAMPLE_FMT_FLTP;
                break;
            }
        }
        if (m_sampleFmt == AV_SAMPLE_FMT_NONE && numFmts > 0)
            m_sampleFmt = fmts[0];
        // NOTE: fmts points to codec-owned static data; do not free it.
    }
#else
    if (codec->sample_fmts) {
        for (const enum AVSampleFormat *f = codec->sample_fmts; *f != AV_SAMPLE_FMT_NONE; ++f) {
            if (*f == AV_SAMPLE_FMT_FLTP) {
                m_sampleFmt = AV_SAMPLE_FMT_FLTP;
                break;
            }
        }
        if (m_sampleFmt == AV_SAMPLE_FMT_NONE)
            m_sampleFmt = codec->sample_fmts[0];
    }
#endif
    if (m_sampleFmt == AV_SAMPLE_FMT_NONE)
        m_sampleFmt = AV_SAMPLE_FMT_FLTP; // codec accepts anything
    if (m_sampleFmt != AV_SAMPLE_FMT_FLTP && m_sampleFmt != AV_SAMPLE_FMT_FLT &&
        m_sampleFmt != AV_SAMPLE_FMT_S16 && m_sampleFmt != AV_SAMPLE_FMT_S32) {
        qCritical() << "Unsupported sample format for audio encoder";
        avcodec_free_context(&m_codecCtx);
        m_codecCtx = nullptr;
        return false;
    }
    m_codecCtx->sample_fmt = m_sampleFmt;
    m_codecCtx->time_base = {1, 1000};

    // Set channel layout
    av_channel_layout_default(&m_codecCtx->ch_layout, config.channels);

    // Ensure extradata (AudioSpecificConfig) is written to codecpar, not packets
    m_codecCtx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    // Open encoder
    int ret = avcodec_open2(m_codecCtx, codec, nullptr);
    if (ret < 0) {
        char err[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(ret, err, sizeof(err));
        qCritical() << "Failed to open audio codec:" << err;
        cleanup();
        return false;
    }

    // Allocate frame
    m_frame = av_frame_alloc();
    if (!m_frame) {
        cleanup();
        return false;
    }

    m_frame->format = m_codecCtx->sample_fmt;
    m_frame->nb_samples = m_codecCtx->frame_size;
    av_channel_layout_copy(&m_frame->ch_layout, &m_codecCtx->ch_layout);

    if (av_frame_get_buffer(m_frame, 0) < 0) {
        qCritical() << "Failed to allocate audio frame buffer";
        cleanup();
        return false;
    }

    // Allocate packet
    m_packet = av_packet_alloc();
    if (!m_packet) {
        cleanup();
        return false;
    }

    m_sampleCount = 0;
    m_requiredFrameSize = m_codecCtx->frame_size > 0 ? m_codecCtx->frame_size : 1024;
    // A reused encoder must not inherit the prior session's origin shift or
    // buffered tail: both would bake a permanent skew into the new stream.
    m_startOffset = 0;
    m_offsetApplied = false;
    m_accumBuffer.clear();
    m_initialized = true;

    qDebug() << "Audio encoder initialized:" << config.codec << config.sampleRate << "Hz,"
             << config.channels << "ch," << config.bitrate << "kbps"
             << "Frame size:" << m_requiredFrameSize;

    return true;
}

void AudioEncoder::writeFrameSamples() {
    const int channels = m_frame->ch_layout.nb_channels;
    auto clean = [](float v) { return std::isfinite(v) ? v : 0.0f; };

    if (m_sampleFmt == AV_SAMPLE_FMT_FLTP) {
        for (int ch = 0; ch < channels; ch++) {
            float *dst = reinterpret_cast<float *>(m_frame->data[ch]);
            for (int s = 0; s < m_requiredFrameSize; s++)
                dst[s] = clean(m_accumBuffer[s * channels + ch]);
        }
    } else if (m_sampleFmt == AV_SAMPLE_FMT_FLT) {
        float *dst = reinterpret_cast<float *>(m_frame->data[0]);
        for (int s = 0; s < m_requiredFrameSize; s++)
            for (int ch = 0; ch < channels; ch++)
                dst[s * channels + ch] = clean(m_accumBuffer[s * channels + ch]);
    } else if (m_sampleFmt == AV_SAMPLE_FMT_S16) {
        int16_t *dst = reinterpret_cast<int16_t *>(m_frame->data[0]);
        for (int s = 0; s < m_requiredFrameSize; s++)
            for (int ch = 0; ch < channels; ch++) {
                float v = clean(m_accumBuffer[s * channels + ch]) * 32767.0f;
                v = std::clamp(v, -32768.0f, 32767.0f);
                dst[s * channels + ch] = static_cast<int16_t>(v);
            }
    } else { // AV_SAMPLE_FMT_S32
        int32_t *dst = reinterpret_cast<int32_t *>(m_frame->data[0]);
        for (int s = 0; s < m_requiredFrameSize; s++)
            for (int ch = 0; ch < channels; ch++) {
                double v = (double)clean(m_accumBuffer[s * channels + ch]) * 2147483647.0;
                v = std::clamp(v, -2147483648.0, 2147483647.0);
                dst[s * channels + ch] = static_cast<int32_t>(v);
            }
    }
}

bool AudioEncoder::encodeAudio(const float *samples, int frameCount, EncodedPacket &output) {
    if (!encodeAudio(samples, frameCount, m_pendingPackets) || m_pendingPackets.empty())
        return false;
    output = std::move(m_pendingPackets.front());
    m_pendingPackets.erase(m_pendingPackets.begin());
    return true;
}

bool AudioEncoder::submitFrame(std::vector<EncodedPacket> &packets, bool eof) {
    const int result = pumpCodecPackets(
        [&] {
            const int ret = avcodec_send_frame(m_codecCtx, eof ? nullptr : m_frame);
            if (ret >= 0 && !eof) {
                // Input ownership advances on send success, even if receiving a
                // later packet fails. Stop must not submit the same PCM twice.
                m_sampleCount += m_requiredFrameSize;
                const size_t count = size_t(m_requiredFrameSize) * m_frame->ch_layout.nb_channels;
                m_accumBuffer.erase(m_accumBuffer.begin(), m_accumBuffer.begin() + count);
            }
            return ret;
        },
        [&] {
            const int ret = avcodec_receive_packet(m_codecCtx, m_packet);
            if (ret == 0) {
                EncodedPacket packet;
                processPacket(m_packet, packet);
                packets.push_back(std::move(packet));
            }
            return ret;
        },
        eof);
    if (result >= 0)
        return true;
    char error[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(result, error, sizeof(error));
    emit encodingError(
        QString("Audio encoder %1 failed: %2").arg(eof ? "flush" : "submission", error));
    return false;
}

bool AudioEncoder::encodeAudio(const float *samples, int frameCount,
                               std::vector<EncodedPacket> &packets) {
    if (!m_initialized || frameCount < 0 || (frameCount && !samples))
        return false;
    if (&packets != &m_pendingPackets) {
        for (auto &packet : m_pendingPackets)
            packets.push_back(std::move(packet));
        m_pendingPackets.clear();
    }
    const int channels = m_frame->ch_layout.nb_channels;
    const size_t frameSamples = size_t(m_requiredFrameSize) * channels;
    // Copy at most one codec frame at a time. Large native callback blocks must
    // neither grow a permanent backlog nor create a huge transient accumulator.
    while (frameCount > 0) {
        const int frames =
            std::min(frameCount, int((frameSamples - m_accumBuffer.size()) / channels));
        m_accumBuffer.insert(m_accumBuffer.end(), samples, samples + size_t(frames) * channels);
        samples += size_t(frames) * channels;
        frameCount -= frames;
        if (m_accumBuffer.size() < frameSamples)
            break;
        if (av_frame_make_writable(m_frame) < 0) {
            emit encodingError("Failed to make audio frame writable");
            return false;
        }
        writeFrameSamples();
        m_frame->nb_samples = m_requiredFrameSize;
        m_frame->pts = ((m_sampleCount + m_startOffset) * 1000LL) / m_codecCtx->sample_rate;
        if (!submitFrame(packets))
            return false;
    }
    return true;
}

int64_t AudioEncoder::nextSamplePosition() const {
    return m_startOffset + m_sampleCount + m_accumBuffer.size() / m_codecCtx->ch_layout.nb_channels;
}

bool AudioEncoder::advanceToSamplePosition(int64_t position, std::vector<EncodedPacket> &packets) {
    if (!m_initialized || position < 0)
        return false;
    for (auto &packet : m_pendingPackets)
        packets.push_back(std::move(packet));
    m_pendingPackets.clear();
    const int channels = m_frame->ch_layout.nb_channels;
    const int64_t buffered = m_accumBuffer.size() / channels;
    if (position <= m_sampleCount + m_startOffset + buffered)
        return true;
    const size_t frameSamples = size_t(m_requiredFrameSize) * channels;
    while (!m_accumBuffer.empty()) {
        if (m_accumBuffer.size() < frameSamples)
            m_accumBuffer.resize(frameSamples, 0.0f);
        if (av_frame_make_writable(m_frame) < 0)
            return false;
        writeFrameSamples();
        m_frame->nb_samples = m_requiredFrameSize;
        m_frame->pts = ((m_sampleCount + m_startOffset) * 1000LL) / m_codecCtx->sample_rate;
        if (!submitFrame(packets))
            return false;
    }
    m_startOffset += std::max(int64_t(0), position - m_sampleCount - m_startOffset);
    m_offsetApplied = true;
    return true;
}

int AudioEncoder::flush(std::vector<EncodedPacket> &packets) {
    if (!m_initialized) {
        return 0;
    }

    const size_t before = packets.size();
    for (auto &packet : m_pendingPackets)
        packets.push_back(std::move(packet));
    m_pendingPackets.clear();
    int channels = m_frame->ch_layout.nb_channels;

    const size_t frameSamples = static_cast<size_t>(m_requiredFrameSize) * channels;
    // Normally only a partial frame remains; handle a failed submission too.
    while (m_accumBuffer.size() >= frameSamples) {
        if (av_frame_make_writable(m_frame) < 0) {
            emit encodingError("Failed to make audio frame writable while flushing");
            return -1;
        }
        writeFrameSamples();
        m_frame->nb_samples = m_requiredFrameSize;
        m_frame->pts = ((m_sampleCount + m_startOffset) * 1000LL) / m_codecCtx->sample_rate;
        if (!submitFrame(packets)) {
            emit encodingError("Failed to send buffered audio frame while flushing");
            return -1;
        }
    }

    // Pad only a genuine incomplete tail to the next codec frame.
    if (!m_accumBuffer.empty() && m_accumBuffer.size() < frameSamples) {
        m_accumBuffer.resize(frameSamples, 0.0f);
        if (av_frame_make_writable(m_frame) < 0) {
            emit encodingError("Failed to make padded audio frame writable");
            return -1;
        }
        writeFrameSamples();
        m_frame->nb_samples = m_requiredFrameSize;
        m_frame->pts = ((m_sampleCount + m_startOffset) * 1000LL) / m_codecCtx->sample_rate;
        if (!submitFrame(packets)) {
            emit encodingError("Failed to send padded audio frame while flushing");
            return -1;
        }
        m_accumBuffer.clear();
    }

    // Send EOF only after all buffered frames have been submitted, then drain
    // the encoder's delayed packets.
    if (!submitFrame(packets, true))
        return -1;
    return int(packets.size() - before);
}

bool AudioEncoder::processPacket(AVPacket *packet, EncodedPacket &output) {
    output.data.resize(packet->size);
    memcpy(output.data.data(), packet->data, packet->size);
    output.pts = av_rescale_q(packet->pts, m_codecCtx->time_base, {1, 1000});
    output.dts = (packet->dts == AV_NOPTS_VALUE)
                     ? output.pts
                     : av_rescale_q(packet->dts, m_codecCtx->time_base, {1, 1000});
    output.duration = av_rescale_q(packet->duration, m_codecCtx->time_base, {1, 1000});
    output.isKeyframe = true; // Audio frames are always keyframes
    output.streamIndex = 1;   // Audio stream

    av_packet_unref(packet);
    return true;
}

int AudioEncoder::codecId() const {
    return m_codecCtx ? m_codecCtx->codec_id : 0;
}

std::vector<uint8_t> AudioEncoder::extraData() const {
    if (!m_codecCtx || !m_codecCtx->extradata) {
        return {};
    }
    return std::vector<uint8_t>(m_codecCtx->extradata,
                                m_codecCtx->extradata + m_codecCtx->extradata_size);
}

void AudioEncoder::cleanup() {
    if (m_packet) {
        av_packet_free(&m_packet);
    }
    if (m_frame) {
        av_frame_free(&m_frame);
    }
    if (m_codecCtx) {
        avcodec_free_context(&m_codecCtx);
    }
    // Drop any prior session's origin shift and buffered tail so a reused
    // encoder starts time at zero (see initialize()).
    m_startOffset = 0;
    m_offsetApplied = false;
    m_accumBuffer.clear();
    m_initialized = false;
    m_pendingPackets.clear();
}

} // namespace TrophyBackend
