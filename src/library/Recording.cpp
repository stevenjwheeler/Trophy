/*
 * Trophy - Game recording and clipping
 * Copyright (C) 2026
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "Recording.h"

#include "muxing/ShareMixMetadata.h"

#include "RecordingAnnotations.h"
#include "muxing/TrophyMetadata.h"

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QRegularExpression>
#include <QThreadPool>
#include <QtConcurrent/QtConcurrent>

extern "C" {
#include <libavcodec/codec_desc.h>
#include <libavformat/avformat.h>
#include <libavutil/rational.h>
}

namespace TrophyBackend {

Recording::Recording(const QString &filePath, QObject *parent)
    : QObject(parent), m_filePath(filePath) {
    QFileInfo fileInfo(filePath);
    m_fileName = fileInfo.fileName();
    m_directory = fileInfo.absolutePath();
    m_size = fileInfo.size();
    m_date = fileInfo.birthTime();
    reloadAnnotations();

    if (!m_date.isValid()) {
        m_date = fileInfo.lastModified();
    }

    // Check for existing thumbnail
    QString thumbPath = m_directory + "/.thumbnails/" + fileInfo.completeBaseName() + ".jpg";
    if (QFile::exists(thumbPath)) {
        m_thumbnailPath = thumbPath;
    }
}

Recording::~Recording() {
    m_probeFuture.waitForFinished();
}

void Recording::reloadAnnotations() {
    QJsonObject object;
    const bool valid = RecordingAnnotations::read(m_filePath, object);
    const bool protectedFromCleanup = !valid || object.value("protected").toBool();
    const auto bookmarks =
        valid ? object.value("bookmarks").toArray().toVariantList() : QVariantList{};
    const auto routing = valid
                             ? RecordingAnnotations::audioRouting(m_filePath, object).toVariantMap()
                             : QVariantMap{};
    if (m_protectedFromCleanup == protectedFromCleanup && m_bookmarks == bookmarks &&
        m_audioRouting == routing)
        return;
    const bool routingChanged = m_audioRouting != routing;
    m_protectedFromCleanup = protectedFromCleanup;
    m_bookmarks = bookmarks;
    m_audioRouting = routing;
    if (routingChanged)
        emit audioRoutingChanged();
    emit annotationsChanged();
}

void Recording::setThumbnailPath(const QString &path) {
    if (m_thumbnailPath != path) {
        m_thumbnailPath = path;
        emit thumbnailPathChanged();
    }
}

void Recording::updateForRename(const QString &newPath) {
    if (newPath.isEmpty() || newPath == m_filePath) {
        return;
    }

    const QFileInfo info(newPath);
    m_filePath = newPath;
    m_fileName = info.fileName();
    m_directory = info.absolutePath();
    m_size = info.size();
    // The new filename is authoritative (the container still carries the
    // pre-rename title tag baked in at record time).
    m_preferFileNameTitle = true;
    // Only the filename-derived fields follow the new name. Clip identity
    // keeps its probed/tagged value: renaming a legacy "_Replay" clip to
    // a plain name must not flip its badge to Recording.
    const bool keepClip = m_isClip;
    parseFileNameForGameName();
    m_isClip = keepClip;
    // Re-probe the new path without joining any probe still in flight for
    // the old one: launchProbe pins a fresh generation, so the stale
    // completion drops itself instead of overwriting the fields above,
    // and the new probe fills in duration/resolution/codecs (preferring
    // the filename for the title, as set above).
    launchProbe();
    // The renamer moves the sidecar thumbnail alongside the video; pick
    // up the new name (or clear when it is absent — the caller queues a
    // fresh generation, mirroring addRecording).
    const QString thumbPath = m_directory + "/.thumbnails/" + info.completeBaseName() + ".jpg";
    const QString thumb = QFileInfo::exists(thumbPath) ? thumbPath : QString();

    emit fileChanged();
    emit metadataChanged();
    setThumbnailPath(thumb);
}

void Recording::loadMetadata() {
    // Do not replace a running future: an earlier probe still accesses this
    // object and must finish before filename-derived fields are reset.
    if (m_probeFuture.isRunning())
        m_probeFuture.waitForFinished();
    parseFileNameForGameName();
    launchProbe();
}

void Recording::launchProbe() {
    const quint64 generation = ++m_probeGeneration;
    const ProbeResult initial{
        m_gameName,      m_date,       m_duration, m_width,           m_height,     m_isClip,
        m_trophyVersion, m_videoCodec, m_fps,      m_audioTrackCount, m_audioCodec, m_encoderName};
    const QString path = m_filePath;
    const bool preferFileNameTitle = m_preferFileNameTitle;

    // Probe into worker-local data only. QML and list sorting may read the
    // getters while this runs, so the worker must never mutate QObject fields.
    // The generation pin drops stale completions: a probe overtaken by a
    // rename (or a newer probe) never applies.
    m_probeFuture = QtConcurrent::run([path, initial, preferFileNameTitle]() {
        return probeVideoFile(path, initial, preferFileNameTitle);
    });
    auto *watcher = new QFutureWatcher<ProbeResult>(this);
    connect(watcher, &QFutureWatcher<ProbeResult>::finished, this, [this, watcher, generation]() {
        const ProbeResult result = watcher->result();
        watcher->deleteLater();
        if (m_probeGeneration == generation)
            applyProbeResult(result);
    });
    // A rename may supersede the stored future without joining the old worker.
    // Workers touch only local data; parented watchers suppress late delivery.
    watcher->setFuture(m_probeFuture);
}

void Recording::parseFileNameForGameName() {
    // Expected format: GameName_YYYY-MM-DD_HH-mm-ss.ext
    // or: Recording_YYYY-MM-DD_HH-mm-ss.ext

    QFileInfo fileInfo(m_filePath);
    QString baseName = fileInfo.completeBaseName();

    // Clip files append _Replay after the timestamp
    // (<Game>_<ts>_Replay.mkv). The suffix is also the legacy clip
    // marker (see the trophy-kind container tag, which wins and
    // survives renames).
    m_isClip = baseName.endsWith(QStringLiteral("_Replay"));
    if (m_isClip)
        baseName.chop(QString("_Replay").size());

    // Try to extract game name (everything before the timestamp)
    QRegularExpression timestampRe("_\\d{4}-\\d{2}-\\d{2}_\\d{2}-\\d{2}-\\d{2}$");
    int timestampIndex = baseName.indexOf(timestampRe);

    if (timestampIndex > 0) {
        m_gameName = baseName.left(timestampIndex);
        // Replace underscores with spaces for display
        m_gameName.replace('_', ' ');
    } else {
        m_gameName = baseName;
    }

    // Handle "Recording" as generic name
    if (m_gameName == "Recording") {
        m_gameName = QObject::tr("Unknown Game");
    }
}

QString Recording::encoderDisplayName(const QString &tag) {
    // Family prefixes, not an entry per codec: any current or future
    // "<family>_<codec>" variant (nvenc_hevc, vaapi_av1, ...) resolves
    // without touching this table.
    const QString key = tag.trimmed().toLower();
    if (key.startsWith(QStringLiteral("nvenc")))
        return QStringLiteral("NVENC");
    if (key.startsWith(QStringLiteral("vaapi")) || key.startsWith(QStringLiteral("va-api")))
        return QStringLiteral("VA-API");
    if (key == QStringLiteral("x264"))
        return QStringLiteral("x264");
    if (key == QStringLiteral("x265"))
        return QStringLiteral("x265");
    if (key == QStringLiteral("software"))
        return QStringLiteral("Software");
    return tag;
}

Recording::ProbeResult Recording::probeVideoFile(const QString &filePath, ProbeResult result,
                                                 bool preferFileNameTitle) {
    AVFormatContext *formatCtx = nullptr;

    // Skip probing if the file is too small (likely currently being written)
    QFileInfo fileInfo(filePath);
    if (fileInfo.size() < 4096) {
        // qInfo() << "Skipping probe for small/new file:" << m_filePath;
        return result;
    }

    int ret = avformat_open_input(&formatCtx, filePath.toUtf8().constData(), nullptr, nullptr);
    if (ret < 0) {
        // Only warn if the file isn't tiny
        if (fileInfo.size() > 1024 * 1024) {
            qWarning() << "Failed to open video file for probing:" << filePath;
        }
        return result;
    }

    result.needsRecovery = formatCtx->duration == AV_NOPTS_VALUE &&
                           QString::fromLatin1(formatCtx->iformat->name).contains("matroska") &&
                           av_dict_get(formatCtx->metadata, "trophy-version", nullptr, 0) &&
                           av_dict_get(formatCtx->metadata, "trophy-kind", nullptr, 0);

    // Read container metadata tags first. These are more reliable than
    // filename parsing for game title and recording date — unless the user
    // renamed the file, in which case the embedded title is stale and the
    // filename is authoritative (creation_time stays valid regardless).
    if (formatCtx->metadata) {
        if (!preferFileNameTitle) {
            AVDictionaryEntry *titleTag = av_dict_get(formatCtx->metadata, "title", nullptr, 0);
            QString containerTitle;
            if (titleTag && titleTag->value)
                containerTitle = QString::fromUtf8(titleTag->value).trimmed();

            if (containerTitle.isEmpty()) {
                titleTag = av_dict_get(formatCtx->metadata, "comment", nullptr, 0);
                if (titleTag && titleTag->value)
                    containerTitle = QString::fromUtf8(titleTag->value).trimmed();
            }

            if (!containerTitle.isEmpty()) {
                result.gameName = containerTitle;
            }
        }

        AVDictionaryEntry *tag = av_dict_get(formatCtx->metadata, "creation_time", nullptr, 0);
        if (tag && tag->value) {
            QDateTime creationTime =
                QDateTime::fromString(QString::fromUtf8(tag->value).trimmed(), Qt::ISODate);
            if (creationTime.isValid()) {
                result.date = creationTime;
            }
        }

        // Media kind tag wins over the filename fallback and survives
        // renames (the suffix does not). Absence keeps whatever the
        // filename said.
        tag = av_dict_get(formatCtx->metadata, "trophy-kind", nullptr, 0);
        if (tag && tag->value) {
            result.isClip = QString::fromUtf8(tag->value)
                                .trimmed()
                                .compare(QStringLiteral("clip"), Qt::CaseInsensitive) == 0;
        }

        // Which encoder wrote the pixels (canonical name stamped at record
        // time). Display mapping happens in encoderDisplayName; absence
        // keeps the field empty so the dialog falls back to codec only.
        tag = av_dict_get(formatCtx->metadata, "trophy-encoder", nullptr, 0);
        if (tag && tag->value) {
            result.encoderName = encoderDisplayName(QString::fromUtf8(tag->value).trimmed());
        }

        // Recorder version is informational only; older files predate it.
        tag = av_dict_get(formatCtx->metadata, "trophy-version", nullptr, 0);
        if (tag && tag->value) {
            result.trophyVersion = QString::fromUtf8(tag->value).trimmed();
        }

        // Capture moment: the explicit trophy-date + trophy-time pair wins
        // over creation_time (no timezone ambiguity, unaffected by renames
        // and copies that reset filesystem dates). Half or malformed pairs
        // fall through to whatever creation_time or the filesystem said.
        AVDictionaryEntry *dateTag = av_dict_get(formatCtx->metadata, "trophy-date", nullptr, 0);
        AVDictionaryEntry *timeTag = av_dict_get(formatCtx->metadata, "trophy-time", nullptr, 0);
        if (dateTag && dateTag->value && timeTag && timeTag->value) {
            const QDateTime stamped = trophyDateTimeFromTags(QString::fromUtf8(dateTag->value),
                                                             QString::fromUtf8(timeTag->value));
            if (stamped.isValid()) {
                result.date = stamped;
            }
        }
    }

    // Extract resolution even if stream info hasn't been called (often in header)
    for (unsigned int i = 0; i < formatCtx->nb_streams; i++) {
        AVStream *stream = formatCtx->streams[i];
        if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            result.width = stream->codecpar->width;
            result.height = stream->codecpar->height;
            // Codec descriptor name ("h264", "hevc", "av1", ...): display
            // mapping happens in QML; empty when the codec id is unknown.
            if (const AVCodecDescriptor *desc =
                    avcodec_descriptor_get(stream->codecpar->codec_id)) {
                result.videoCodec = QString::fromLatin1(desc->name);
            }
            // Measured frame rate, preferring the container average and
            // falling back to the real-base rate (either can be 0/0).
            AVRational rate = stream->avg_frame_rate;
            if (rate.num <= 0 || rate.den <= 0)
                rate = stream->r_frame_rate;
            if (rate.num > 0 && rate.den > 0)
                result.fps = av_q2d(rate);
            break;
        }
    }

    // Audio layout: stream count plus the first audio codec's name. Same
    // header-only read, no extra demux cost.
    // Re-probing after recovery/rename replaces the count, not adds to it.
    result.audioTrackCount = 0;
    result.audioCodec.clear();
    for (unsigned int i = 0; i < formatCtx->nb_streams; i++) {
        AVStream *stream = formatCtx->streams[i];
        if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && !isShareMix(stream)) {
            ++result.audioTrackCount;
            if (result.audioCodec.isEmpty()) {
                if (const AVCodecDescriptor *desc =
                        avcodec_descriptor_get(stream->codecpar->codec_id)) {
                    result.audioCodec = QString::fromLatin1(desc->name);
                }
            }
        }
    }

    // Only call find_stream_info if we need duration and it's missing from header
    if (formatCtx->duration == AV_NOPTS_VALUE) {
        // We increase probesize to avoid the warning, and also set
        // max_analyze_duration
        formatCtx->probesize = 5 * 1024 * 1024;             // 5MB
        formatCtx->max_analyze_duration = 5 * AV_TIME_BASE; // 5 seconds
        avformat_find_stream_info(formatCtx, nullptr);
    }

    // Get duration
    if (formatCtx->duration != AV_NOPTS_VALUE) {
        result.duration = formatCtx->duration / AV_TIME_BASE;
    }

    avformat_close_input(&formatCtx);
    return result;
}

void Recording::applyProbeResult(const ProbeResult &result) {
    m_needsRecovery = result.needsRecovery;
    const auto size = QFileInfo(m_filePath).size();
    if (size != m_size) {
        m_size = size;
        emit fileChanged();
    }
    m_gameName = result.gameName;
    m_date = result.date;
    m_duration = result.duration;
    m_width = result.width;
    m_height = result.height;
    m_isClip = result.isClip;
    m_trophyVersion = result.trophyVersion;
    m_videoCodec = result.videoCodec;
    m_fps = result.fps;
    m_audioTrackCount = result.audioTrackCount;
    m_audioCodec = result.audioCodec;
    m_encoderName = result.encoderName;
    emit metadataChanged();
}

} // namespace TrophyBackend
