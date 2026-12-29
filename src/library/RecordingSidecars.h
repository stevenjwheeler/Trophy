/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "MediaFingerprint.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

namespace TrophyBackend::RecordingSidecars {

inline constexpr quint32 peaksMagic = 0x54504b31; // TPK1
inline constexpr quint32 peaksVersion = 5;
inline constexpr quint32 stripMagic = 0x54535431; // TST1
inline constexpr quint32 stripVersion = 1;

// Coordinates publication, filmstrip reads, and library lifecycle operations
// within Trophy. Decode and staging happen outside this lock.
inline QMutex publicationMutex;

inline bool readFingerprint(QDataStream &in, quint32 magic, quint32 version,
                            MediaFingerprint &fingerprint) {
    quint32 storedMagic = 0, storedVersion = 0;
    in >> storedMagic >> storedVersion >> fingerprint;
    return in.status() == QDataStream::Ok && storedMagic == magic && storedVersion == version;
}

inline QDir directory(const QString &videoPath) {
    return QDir(QFileInfo(videoPath).absolutePath() + "/.thumbnails");
}

inline QStringList owners(const QString &name) {
    static const QRegularExpression preview(
        "^(.+)\\.preview-v1-(?:mkv|mp4|webm)-[0-9a-f]{16}\\.mp4$");
    const auto previewMatch = preview.match(name);
    if (previewMatch.hasMatch())
        return {previewMatch.captured(1)};
    if (name.endsWith(".peaks"))
        return {name.chopped(6)};
    static const QRegularExpression stripIndex("^(.+)\\.strip-[0-9]+\\.index$");
    const auto stripMatch = stripIndex.match(name);
    if (stripMatch.hasMatch())
        return {stripMatch.captured(1)};
    if (!name.endsWith(".jpg"))
        return {};
    QStringList result{name.chopped(4)};
    static const QRegularExpression strip("^(.+)\\.strip-[0-9]+(?:-[0-9]+)?\\.jpg$");
    const auto match = strip.match(name);
    if (match.hasMatch())
        result.append(match.captured(1));
    return result;
}

inline QSet<QString> liveStems(const QDir &dir) {
    QSet<QString> result;
    for (const QFileInfo &info : dir.entryInfoList({"*.mkv", "*.mp4", "*.webm"}, QDir::Files))
        result.insert(info.completeBaseName());
    return result;
}

inline void removeFile(const QString &path) {
    if (!QFile::remove(path))
        qWarning() << "Failed to delete recording cache:" << path;
}

inline bool hasVideo(const QDir &dir, const QString &stem) {
    for (const QString &suffix : {QString(".mkv"), QString(".mp4"), QString(".webm")})
        if (QFileInfo(dir.filePath(stem + suffix)).isFile())
            return true;
    return false;
}

// Only recognized cache files in a real .thumbnails directory. Shared stems
// (e.g. game.mkv and game.mp4) and ambiguous strip-like video names stay safe.
inline void removeOrphans(const QString &libraryPath) {
    const QMutexLocker lock(&publicationMutex);
    const QDir cache(QDir(libraryPath).filePath(".thumbnails"));
    if (!cache.exists() || QFileInfo(cache.absolutePath()).isSymLink())
        return;
    const auto live = liveStems(QDir(libraryPath));
    for (const QString &name : cache.entryList(QDir::Files | QDir::NoSymLinks)) {
        const auto candidates = owners(name);
        if (candidates.isEmpty())
            continue;
        bool keep = false;
        for (const QString &stem : candidates)
            keep |= live.contains(stem);
        if (!keep)
            removeFile(cache.filePath(name));
    }
}

inline void removeForVideo(const QString &videoPath) {
    const QMutexLocker lock(&publicationMutex);
    const QDir cache = directory(videoPath);
    if (!cache.exists() || QFileInfo(cache.absolutePath()).isSymLink())
        return;
    const QString stem = QFileInfo(videoPath).completeBaseName();
    const QDir videos(QFileInfo(videoPath).absolutePath());
    for (const QString &name : cache.entryList(QDir::Files | QDir::NoSymLinks)) {
        const auto candidates = owners(name);
        if (!candidates.contains(stem))
            continue;
        bool keep = false;
        for (const QString &owner : candidates)
            keep |= hasVideo(videos, owner);
        if (!keep)
            removeFile(cache.filePath(name));
    }
}

// A same-filesystem rename changes ctime. Rekey only entries validated against
// the source before the rename, and leave mismatched entries as cache misses.
inline void rekeyAfterRename(const QString &path, const MediaFingerprint &before,
                             const MediaFingerprint &after) {
    const bool peaks = path.endsWith(".peaks");
    const quint32 magic = peaks ? peaksMagic : stripMagic;
    const quint32 version = peaks ? peaksVersion : stripVersion;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 2 * 1024 * 1024)
        return;
    QDataStream in(&file);
    MediaFingerprint stored;
    if (!readFingerprint(in, magic, version, stored) || stored != before)
        return;
    const QByteArray payload = file.readAll();
    if (file.error() != QFileDevice::NoError)
        return;
    file.close();
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly))
        return;
    QDataStream out(&output);
    out << magic << version << after;
    if (out.status() == QDataStream::Ok && output.write(payload) == payload.size())
        output.commit();
}

inline void renameForVideo(const QString &oldPath, const QString &newPath,
                           const MediaFingerprint &before = {}) {
    const QMutexLocker lock(&publicationMutex);
    const QDir cache = directory(oldPath);
    if (!cache.exists() || QFileInfo(cache.absolutePath()).isSymLink())
        return;
    const QString oldStem = QFileInfo(oldPath).completeBaseName();
    const QString newStem = QFileInfo(newPath).completeBaseName();
    if (oldStem == newStem)
        return;
    const QDir videos(QFileInfo(oldPath).absolutePath());
    const auto after = mediaFingerprint(newPath);
    QSet<QString> moved;
    for (const QString &name : cache.entryList(QDir::Files | QDir::NoSymLinks)) {
        const auto candidates = owners(name);
        if (!candidates.contains(oldStem))
            continue;
        bool shared = false;
        for (const QString &owner : candidates)
            shared |= hasVideo(videos, owner);
        if (shared)
            continue; // The new video can regenerate; don't steal another's cache.
        const QString destination = cache.filePath(newStem + name.mid(oldStem.size()));
        if (QFile::exists(destination))
            removeFile(cache.filePath(name));
        else if (!QFile::rename(cache.filePath(name), destination))
            qWarning() << "Failed to rename recording cache:" << name;
        else
            moved.insert(destination);
    }
    if (!before.sameFileAndMtime(after))
        return;
    for (const QString &destination : moved) {
        if (destination.endsWith(".peaks")) {
            rekeyAfterRename(destination, before, after);
        } else if (destination.endsWith(".index")) {
            const QString strip = destination.chopped(6);
            bool ok = false;
            const int count = QStringView(strip).sliced(strip.lastIndexOf('-') + 1).toInt(&ok);
            if (!ok || count <= 0 || count > 64)
                continue;
            bool complete = true;
            for (int i = 0; i < count; ++i)
                complete &= moved.contains(strip + QString("-%1.jpg").arg(i));
            if (complete)
                rekeyAfterRename(destination, before, after);
        }
    }
}

} // namespace TrophyBackend::RecordingSidecars
