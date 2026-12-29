/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QDataStream>
#include <QFile>
#include <QString>

#include <sys/stat.h>

namespace TrophyBackend {

// Linux file identity plus nanosecond timestamps. ctime also catches in-place
// writes whose original mtime is restored.
struct MediaFingerprint {
    qint64 size = -1;
    quint64 device = 0;
    quint64 inode = 0;
    qint64 mtimeSeconds = 0;
    qint64 mtimeNanoseconds = 0;
    qint64 ctimeSeconds = 0;
    qint64 ctimeNanoseconds = 0;

    bool exists() const {
        return size >= 0;
    }

    bool sameFileAndMtime(const MediaFingerprint &other) const {
        return exists() && size == other.size && device == other.device && inode == other.inode &&
               mtimeSeconds == other.mtimeSeconds && mtimeNanoseconds == other.mtimeNanoseconds;
    }

    friend bool operator==(const MediaFingerprint &, const MediaFingerprint &) = default;
};

inline MediaFingerprint mediaFingerprint(const QString &filePath) {
    struct stat info {};
    if (::stat(QFile::encodeName(filePath).constData(), &info) != 0 || !S_ISREG(info.st_mode))
        return {};
    return {info.st_size,         info.st_dev,         info.st_ino,         info.st_mtim.tv_sec,
            info.st_mtim.tv_nsec, info.st_ctim.tv_sec, info.st_ctim.tv_nsec};
}

inline QDataStream &operator<<(QDataStream &out, const MediaFingerprint &value) {
    return out << value.size << value.device << value.inode << value.mtimeSeconds
               << value.mtimeNanoseconds << value.ctimeSeconds << value.ctimeNanoseconds;
}

inline QDataStream &operator>>(QDataStream &in, MediaFingerprint &value) {
    return in >> value.size >> value.device >> value.inode >> value.mtimeSeconds >>
           value.mtimeNanoseconds >> value.ctimeSeconds >> value.ctimeNanoseconds;
}

} // namespace TrophyBackend
