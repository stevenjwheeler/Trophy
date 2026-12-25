/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "troubleshooters/StorageOutputTroubleshooter.h"

#include "core/StorageManager.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QUuid>
#include <QtConcurrent/QtConcurrentRun>
#include <QtMath>

#include <unistd.h>

namespace TrophyBackend {
namespace {

constexpr qint64 kProbeBytes = 1 << 20; // 1 MiB is plenty to exercise I/O.
constexpr qint64 kMinFreeSpace = 512LL * 1024 * 1024;
constexpr qint64 kProbeCeiling = 8 << 20;

QString statusTextOf(const QString &status) {
    if (status == QLatin1String("passed"))
        return QObject::tr("Passed");
    if (status == QLatin1String("failed"))
        return QObject::tr("Failed");
    return QObject::tr("Not verified");
}

QVariantMap field(const QString &label, const QString &value) {
    return {{QStringLiteral("label"), label}, {QStringLiteral("value"), value}};
}

QVariantMap checkRow(const QString &id, const QString &title, const QString &status,
                     const QString &statusText, const QString &detail, const QVariantList &fields) {
    return {{QStringLiteral("kind"), QStringLiteral("check")},
            {QStringLiteral("id"), id},
            {QStringLiteral("title"), title},
            {QStringLiteral("status"), status},
            {QStringLiteral("statusText"), statusText},
            {QStringLiteral("detail"), detail},
            {QStringLiteral("fields"), fields}};
}

QString permissionsText(QFileDevice::Permissions permissions) {
    const auto bit = [&permissions](QFileDevice::Permission flag, QChar set) {
        return permissions.testFlag(flag) ? set : QChar('-');
    };
    QString text;
    text += bit(QFileDevice::ReadOwner, QLatin1Char('r'));
    text += bit(QFileDevice::WriteOwner, QLatin1Char('w'));
    text += bit(QFileDevice::ExeOwner, QLatin1Char('x'));
    text += bit(QFileDevice::ReadGroup, QLatin1Char('r'));
    text += bit(QFileDevice::WriteGroup, QLatin1Char('w'));
    text += bit(QFileDevice::ExeGroup, QLatin1Char('x'));
    text += bit(QFileDevice::ReadOther, QLatin1Char('r'));
    text += bit(QFileDevice::WriteOther, QLatin1Char('w'));
    text += bit(QFileDevice::ExeOther, QLatin1Char('x'));
    return text;
}

QByteArray probePayload(qint64 bytes) {
    QByteArray payload;
    payload.resize(qsizetype(bytes));
    for (qsizetype i = 0; i < payload.size(); ++i)
        payload[i] = char((i * 31 + 7) & 0xFF);
    return payload;
}

} // namespace

StorageOutputTroubleshooter::StorageOutputTroubleshooter(QObject *parent) : QObject(parent) {
    connect(&m_watcher, &QFutureWatcher<StorageProbeResult>::finished, this,
            &StorageOutputTroubleshooter::finishProbe);
}

StorageOutputTroubleshooter::~StorageOutputTroubleshooter() = default;

void StorageOutputTroubleshooter::setStorageManager(StorageManager *manager) {
    if (m_manager == manager)
        return;
    if (m_manager)
        disconnect(m_manager, nullptr, this, nullptr);
    m_manager = manager;
    if (m_manager) {
        connect(m_manager, &StorageManager::usedSizeChanged, this,
                &StorageOutputTroubleshooter::refreshFromManager);
        connect(m_manager, &StorageManager::maxSizeChanged, this,
                &StorageOutputTroubleshooter::refreshFromManager);
        connect(m_manager, &StorageManager::storagePathChanged, this,
                &StorageOutputTroubleshooter::refreshFromManager);
        connect(m_manager, &StorageManager::autoDeleteOldestChanged, this,
                &StorageOutputTroubleshooter::refreshFromManager);
        connect(m_manager, &StorageManager::recordingAvailabilityChanged, this,
                &StorageOutputTroubleshooter::refreshFromManager);
    }
    emit changed();
}

void StorageOutputTroubleshooter::refreshFromManager() {
    emit changed();
}

void StorageOutputTroubleshooter::refresh() {
    emit changed();
}

QString StorageOutputTroubleshooter::outputPath() const {
    return m_manager ? m_manager->storagePath() : QString();
}

QVariantMap StorageOutputTroubleshooter::summary() const {
    int passed = 0, failed = 0, unverified = 0;
    for (const auto &value : rows()) {
        const auto status = value.toMap().value(QStringLiteral("status")).toString();
        if (status == QLatin1String("passed"))
            ++passed;
        else if (status == QLatin1String("failed"))
            ++failed;
        else
            ++unverified;
    }
    return {{QStringLiteral("passed"), passed},
            {QStringLiteral("failed"), failed},
            {QStringLiteral("unverified"), unverified},
            {QStringLiteral("total"), passed + failed + unverified}};
}

QString StorageOutputTroubleshooter::summaryText() const {
    if (!m_manager)
        return tr("Storage diagnostics are unavailable in this build.");
    const auto counts = summary();
    QString text = tr("%1 passed · %2 failed · %3 not verified")
                       .arg(counts.value(QStringLiteral("passed")).toInt())
                       .arg(counts.value(QStringLiteral("failed")).toInt())
                       .arg(counts.value(QStringLiteral("unverified")).toInt());
    if (m_probeRunning)
        text += tr(" · testing output");
    return text;
}

QVariantList StorageOutputTroubleshooter::rows() const {
    QVariantList result;
    if (!m_manager)
        return result;

    const QString path = m_manager->storagePath();
    const QFileInfo dirInfo(path);

    // 1. Recording folder existence, permissions and ownership.
    {
        const bool exists = dirInfo.exists() && dirInfo.isDir();
        const bool readable = exists && dirInfo.isReadable();
        const bool writable = exists && dirInfo.isWritable();
        QString status = QStringLiteral("passed");
        QString detail = tr("The recording folder exists and is writable.");
        if (!exists) {
            status = QStringLiteral("failed");
            detail = tr("The recording folder does not exist and could not be created.");
        } else if (!writable) {
            status = QStringLiteral("failed");
            detail = tr("The recording folder is not writable by this user, so recordings cannot "
                        "be saved.");
        } else if (!readable) {
            status = QStringLiteral("failed");
            detail = tr("The recording folder is not readable by this user.");
        }
        QVariantList fields;
        fields << field(tr("Path"), path.isEmpty() ? tr("(not set)") : path);
        fields << field(tr("Type"), exists ? tr("Directory") : tr("Missing"));
        if (exists) {
            fields << field(tr("Permissions"), permissionsText(dirInfo.permissions()));
            fields << field(tr("Owner"),
                            dirInfo.owner().isEmpty() ? tr("Unknown") : dirInfo.owner());
            fields << field(tr("Group"),
                            dirInfo.group().isEmpty() ? tr("Unknown") : dirInfo.group());
        }
        result << checkRow(QStringLiteral("output-path"), tr("Recording folder"), status,
                           statusTextOf(status), detail, fields);
    }

    // 2. Free space on the volume that holds the recordings.
    {
        const qint64 free = m_manager->availableSpace();
        const qint64 capacity = m_manager->driveCapacityBytes();
        QString status, detail;
        if (free < 0) {
            status = QStringLiteral("unverified");
            detail = tr("Free space could not be read for this folder.");
        } else if (free < kMinFreeSpace) {
            status = QStringLiteral("failed");
            detail = tr("Only %1 is free. Recording may fail when the disk fills.")
                         .arg(StorageManager::formatSize(free));
        } else {
            status = QStringLiteral("passed");
            detail = tr("There is enough free space to record.");
        }
        QVariantList fields;
        fields << field(tr("Free space"),
                        free < 0 ? tr("Unknown") : StorageManager::formatSize(free));
        fields << field(tr("Volume capacity"),
                        capacity > 0 ? StorageManager::formatSize(capacity) : tr("Unknown"));
        fields << field(tr("Used by recordings"),
                        StorageManager::formatSize(m_manager->usedSize()));
        result << checkRow(QStringLiteral("disk-space"), tr("Free disk space"), status,
                           statusTextOf(status), detail, fields);
    }

    // 3. Configured storage limit and cleanup policy.
    {
        const qint64 used = m_manager->usedSize();
        const qint64 max = m_manager->maxSize();
        const bool unlimited = max <= 0;
        QString status, detail;
        if (unlimited) {
            status = QStringLiteral("passed");
            detail = tr("No storage limit is configured.");
        } else if (used > max) {
            status = QStringLiteral("failed");
            detail = m_manager->autoDeleteOldest()
                         ? tr("Recordings exceed the configured limit. Automatic cleanup will "
                              "remove the oldest captures, and new recordings may be blocked.")
                         : tr("Recordings exceed the configured limit. New recordings may be "
                              "blocked; automatic cleanup is off.");
        } else {
            status = QStringLiteral("passed");
            detail = tr("Recordings are within the configured limit.");
        }
        QVariantList fields;
        fields << field(tr("Configured limit"),
                        unlimited ? tr("No limit") : StorageManager::formatSize(max));
        fields << field(tr("Used by recordings"), StorageManager::formatSize(used));
        if (!unlimited)
            fields << field(tr("Usage"), QString::number(qRound(m_manager->usagePercent())) +
                                             QStringLiteral("%"));
        fields << field(tr("Automatic cleanup"),
                        m_manager->autoDeleteOldest() ? tr("On") : tr("Off"));
        result << checkRow(QStringLiteral("storage-limit"), tr("Configured storage limit"), status,
                           statusTextOf(status), detail, fields);
    }

    // 4. Explicit disposable write test (only ever runs on request).
    {
        QString status, detail;
        if (m_probeRunning) {
            status = QStringLiteral("unverified");
            detail = tr("Writing, flushing, renaming and reading back a small disposable file…");
        } else if (!m_probe.ran) {
            status = QStringLiteral("unverified");
            detail = m_probe.reason.isEmpty() ? tr("Not run yet. Run the write test to confirm "
                                                   "Trophy can create and finalize a file here.")
                                              : m_probe.reason;
        } else if (m_probe.passed) {
            status = QStringLiteral("passed");
            detail = tr("A disposable file was written, flushed, renamed, read back and removed "
                        "successfully.");
        } else {
            status = QStringLiteral("failed");
            detail = m_probe.reason.isEmpty()
                         ? tr("The disposable output test did not complete successfully.")
                         : m_probe.reason;
        }
        QVariantList fields;
        if (m_probe.ran && !m_probeRunning) {
            fields << field(tr("Bytes written"), QString::number(m_probe.bytesWritten));
            fields << field(tr("Read back"), QString::number(m_probe.bytesReadBack));
            fields << field(tr("Flush"), tr("%1 ms").arg(m_probe.fsyncMs));
            fields << field(tr("Rename"), tr("%1 ms").arg(m_probe.renameMs));
            fields << field(tr("Total"), tr("%1 ms").arg(m_probe.totalMs));
            fields << field(tr("Cleaned up"), m_probe.cleanedUp ? tr("yes") : tr("no"));
        }
        result << checkRow(QStringLiteral("write-test"), tr("Output write test"), status,
                           m_probeRunning ? tr("Running") : statusTextOf(status), detail, fields);
    }

    return result;
}

bool StorageOutputTroubleshooter::hasHeadroom(qint64 usedSize, qint64 maxSize, qint64 freeSpace,
                                              qint64 probeBytes, QString *reason) {
    const auto refuse = [reason](const QString &text) {
        if (reason)
            *reason = text;
        return false;
    };
    // The probe only exists to prove the folder accepts output. If the library is
    // already over its limit, creating anything would wake the directory watcher
    // and may trigger automatic cleanup of a real recording, so refuse instead.
    if (maxSize > 0 && usedSize > maxSize)
        return refuse(tr("Recordings are over the configured limit. Free space first so the write "
                         "test cannot trigger automatic cleanup."));
    if (maxSize > 0 && usedSize + probeBytes > maxSize)
        return refuse(tr("Recordings are at the configured limit. Free space first so the write "
                         "test cannot push the library over it."));
    if (freeSpace < 0)
        return refuse(tr("Free disk space could not be read; the write test was not run."));
    const qint64 margin = qMax<qint64>(probeBytes * 4, kMinFreeSpace);
    if (freeSpace < probeBytes + margin)
        return refuse(
            tr("Only %1 is free; the write test needs more headroom so it cannot fill the disk.")
                .arg(StorageManager::formatSize(freeSpace)));
    if (reason)
        reason->clear();
    return true;
}

void StorageOutputTroubleshooter::runWriteTest() {
    if (!m_manager || m_probeRunning)
        return;

    const QString path = m_manager->storagePath();
    if (path.isEmpty() || !QFileInfo(path).isDir()) {
        m_probe = StorageProbeResult{};
        m_probe.reason = tr("The recording folder does not exist.");
        emit changed();
        return;
    }

    QString reason;
    if (!hasHeadroom(m_manager->usedSize(), m_manager->maxSize(), m_manager->availableSpace(),
                     kProbeBytes, &reason)) {
        m_probe = StorageProbeResult{};
        m_probe.reason = reason;
        emit changed();
        return;
    }

    m_probe = StorageProbeResult{};
    m_probeRunning = true;
    m_runGeneration = ++m_generation;
    emit changed();
    // Capture only plain data: the worker must never touch this object, so a
    // late completion (dialog closed, app quitting) cannot use freed memory. The
    // probe always removes the folder it created, even if the result is dropped.
    m_watcher.setFuture(QtConcurrent::run([path] { return performProbe(path, kProbeBytes); }));
}

void StorageOutputTroubleshooter::finishProbe() {
    if (!m_probeRunning)
        return;
    if (m_generation != m_runGeneration) {
        m_probeRunning = false;
        emit changed();
        return;
    }
    m_probe = m_watcher.result();
    m_probeRunning = false;
    emit changed();
}

StorageProbeResult StorageOutputTroubleshooter::performProbe(const QString &directory,
                                                             qint64 maxBytes) {
    StorageProbeResult result;
    result.ran = true;
    result.directory = directory;

    QElapsedTimer total;
    total.start();
    const auto settle = [&result, &total](bool ok, const QString &reason = {}) {
        result.passed = ok;
        if (!reason.isEmpty())
            result.reason = reason;
        result.totalMs = total.elapsed();
        return result;
    };

    const QDir base(directory);
    if (!base.exists())
        return settle(false, tr("The recording folder does not exist."));

    // Unique hidden folder in the live recording directory. The name carries no
    // media extension, so StorageManager's usage walk and cleanup candidate list
    // can never see anything the probe creates.
    const QString token = QStringLiteral("%1-%2")
                              .arg(QCoreApplication::applicationPid())
                              .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    const QString subName = QStringLiteral(".trophy-output-probe-%1").arg(token);
    if (!base.mkdir(subName))
        return settle(false, tr("Could not create a probe folder in the recording directory."));

    QDir probeDir(base.filePath(subName));
    result.directory = probeDir.absolutePath();
    const QString partPath = probeDir.filePath(QStringLiteral("probe.part"));
    const QString finalPath = probeDir.filePath(QStringLiteral("probe.final"));

    const auto cleanup = [&result, &probeDir]() {
        probeDir.removeRecursively();
        result.cleanedUp = !QFileInfo::exists(probeDir.absolutePath());
    };

    maxBytes = qBound<qint64>(1, maxBytes, kProbeCeiling);
    const QByteArray payload = probePayload(maxBytes);

    // Write the disposable payload exactly like a recording writes into a .part.
    QFile file(partPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        cleanup();
        return settle(
            false,
            tr("Could not create a file in the recording folder: %1").arg(file.errorString()));
    }
    const qint64 written = file.write(payload);
    result.bytesWritten = written;
    if (written != payload.size()) {
        file.close();
        cleanup();
        return settle(
            false,
            tr("The disposable file could not be written completely: %1").arg(file.errorString()));
    }
    if (!file.flush()) {
        file.close();
        cleanup();
        return settle(false,
                      tr("The disposable file could not be flushed: %1").arg(file.errorString()));
    }
    // fsync forces the data to the device, matching what a real finalize needs.
    QElapsedTimer fsyncTimer;
    fsyncTimer.start();
    const bool synced = file.handle() >= 0 && ::fsync(file.handle()) == 0;
    result.fsyncMs = fsyncTimer.elapsed();
    file.close();
    if (!synced) {
        cleanup();
        return settle(false, tr("The disposable file could not be synchronized to disk."));
    }

    // Atomically rename .part -> final, the same finalize step real output uses.
    QElapsedTimer renameTimer;
    renameTimer.start();
    const bool renamed = QFile::rename(partPath, finalPath);
    result.renameMs = renameTimer.elapsed();
    if (!renamed) {
        cleanup();
        return settle(false, tr("The disposable file could not be renamed into place."));
    }

    // Read it back and compare content so a silently truncated/failed write fails.
    QFile check(finalPath);
    if (!check.open(QIODevice::ReadOnly)) {
        cleanup();
        return settle(false, tr("The finalized file could not be reopened for verification."));
    }
    const QByteArray readBack = check.readAll();
    const bool readOk = check.error() == QFileDevice::NoError;
    check.close();
    result.bytesReadBack = readBack.size();
    if (!readOk || readBack != payload) {
        cleanup();
        return settle(false, tr("The finalized file did not read back with the expected content."));
    }

    cleanup();
    if (!result.cleanedUp)
        return settle(false, tr("The probe folder could not be removed afterwards."));
    return settle(true);
}

} // namespace TrophyBackend
