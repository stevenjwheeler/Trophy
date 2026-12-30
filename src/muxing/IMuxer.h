/*
 * Trophy - Game recording and clipping
 * Copyright (C) 2026
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "encoding/VideoColorInfo.h"

#include <QMap>
#include <QObject>
#include <QString>

#include <cstdint>
#include <vector>

namespace TrophyBackend {

struct EncodedPacket; // Forward declaration

/**
 * @brief Stream information for muxer setup
 */
struct StreamInfo {
    enum class Type {
        Video,
        Audio
    };

    Type type = Type::Video;
    int codecId = 0;                // FFmpeg codec ID
    std::vector<uint8_t> extraData; // Codec extradata (SPS/PPS, etc.)
    int pixelFormat = 0;            // Encoded video pixel format for container metadata

    // Settings metadata
    int bitrate = 0;
    QString preset;

    // Video-specific
    int width = 0;
    int height = 0;
    int fps = 0;
    VideoColorInfo color;

    // Audio-specific
    int sampleRate = 0;
    int channels = 0;
    int bitsPerSample = 0;
    bool shareMix = false;
};

/**
 * @brief Abstract interface for container muxers
 *
 * Handles writing encoded video and audio packets to container files.
 */
class IMuxer : public QObject {
    Q_OBJECT

public:
    explicit IMuxer(QObject *parent = nullptr) : QObject(parent) {}
    ~IMuxer() override = default;

    /**
     * @brief Initialize muxer with output file path
     * @param outputPath Path to output file
     * @return true on success
     */
    virtual bool initialize(const QString &outputPath) = 0;

    /**
     * @brief Add a stream to the muxer
     * @param info Stream information
     * @return Stream index, or -1 on error
     */
    virtual int addStream(const StreamInfo &info) = 0;

    /**
     * @brief Write container header (call after all streams added)
     * @return true on success
     */
    virtual bool writeHeader() = 0;

    /**
     * @brief Set container metadata tags before writing the header
     * @param metadata Map of metadata tags to values
     * @return true on success
     */
    virtual bool setMetadata(const QMap<QString, QString> &metadata) {
        Q_UNUSED(metadata);
        return true;
    }

    /**
     * @brief Write an encoded packet
     * @param packet Encoded packet to write
     * @return true on success
     */
    virtual bool writePacket(const EncodedPacket &packet) = 0;

    /**
     * @brief Update codec extradata for an existing stream before header
     * is written. Implementations should copy the provided data into the
     * stream codecpar->extradata.
     */
    virtual bool updateStreamExtraData(int streamIndex, const std::vector<uint8_t> &data) {
        Q_UNUSED(streamIndex);
        Q_UNUSED(data);
        return false;
    }

    /**
     * @brief Finalize and close the container
     * @return true on success
     */
    virtual bool finalize() = 0;

    /**
     * @brief Get output file path
     */
    virtual QString outputPath() const = 0;

    /**
     * @brief Get bytes written so far
     */
    virtual int64_t bytesWritten() const = 0;

    /**
     * @brief Get container format name
     */
    virtual QString formatName() const = 0;

    /**
     * @brief Human-readable reason for the last write/header/finalize failure
     *
     * Empty when the last operation succeeded. Optional: mocks keep the
     * default so existing fakes stay valid.
     */
    virtual QString lastError() const {
        return {};
    }

signals:
    void muxingError(const QString &error);
};

} // namespace TrophyBackend
