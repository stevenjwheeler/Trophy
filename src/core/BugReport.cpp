/*
 * Trophy - Game recording and clipping
 * Copyright (C) 2026
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "BugReport.h"

#include <QFile>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUrlQuery>

namespace TrophyBackend {

QString bugReportLogPath() {
    return QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) +
           QStringLiteral("/trophy/trophy.log");
}

QString readLogTail(const QString &logPath, int maxLines, int maxChars) {
    if (maxLines <= 0 || maxChars <= 0)
        return {};
    QFile file(logPath);
    if (!file.open(QIODevice::ReadOnly))
        return {};

    // Discard trailing empty lines without retaining them. This is equivalent
    // to removing empty entries after splitting the old whole-file string.
    qint64 end = file.size();
    constexpr qint64 kChunkSize = 4096;
    while (end > 0) {
        const qint64 start = qMax<qint64>(0, end - kChunkSize);
        if (!file.seek(start))
            return {};
        const QByteArray block = file.read(end - start);
        if (block.isEmpty())
            return {};
        qsizetype last = block.size() - 1;
        while (last >= 0 && block.at(last) == '\n')
            --last;
        end = start + last + 1;
        if (last >= 0)
            break;
    }
    if (end == 0)
        return {};

    // UTF-8 uses at most four bytes per Unicode code point (and therefore per
    // UTF-16 code unit). Four extra bytes tolerate a sequence split at the
    // start; earlier lines cannot affect a right-bounded result.
    qint64 remaining = static_cast<qint64>(maxChars) * 4 + 4;
    QByteArray suffix;
    while (end > 0 && remaining > 0) {
        const qint64 readSize = qMin(qMin(end, remaining), kChunkSize);
        const qint64 start = end - readSize;
        if (!file.seek(start))
            return {};
        const QByteArray block = file.read(readSize);
        if (block.isEmpty())
            return {};
        suffix.prepend(block);
        end = start;
        remaining -= block.size();
    }

    QStringList lines = QString::fromUtf8(suffix).split(u'\n');
    if (lines.size() > maxLines)
        lines = lines.mid(lines.size() - maxLines);
    return lines.join(u'\n').right(maxChars);
}

QUrl bugReportUrl(const QString &version, const QString &logTail) {
    const QString tail = logTail.isEmpty() ? QStringLiteral("(log unavailable or empty)") : logTail;
    const QString body =
        QStringLiteral("**Describe the bug**\n<!-- Please describe what happened -->\n\n"
                       "**Version:** %1\n**OS:** %2 (%3 %4)\n\n"
                       "**Log (last lines of trophy.log):**\n```text\n%5\n```\n"
                       "Full log: %6 — attach it if the tail above was truncated.\n")
            .arg(version.isEmpty() ? QStringLiteral("unknown") : version,
                 QSysInfo::prettyProductName(), QSysInfo::kernelVersion(),
                 QSysInfo::currentCpuArchitecture(), tail, bugReportLogPath());
    QUrl url(kBugReportRepo + QStringLiteral("/issues/new"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("labels"), QStringLiteral("bug"));
    query.addQueryItem(QStringLiteral("title"), QStringLiteral("[Bug]: "));
    query.addQueryItem(QStringLiteral("body"), body);
    url.setQuery(query);
    return url;
}

} // namespace TrophyBackend
