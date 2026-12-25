/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QFutureWatcher>
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

namespace TrophyBackend {

class StorageManager;

// Result of one disposable output probe in the recording directory. Plain data
// so the probe can run on a worker thread and tests can call it directly.
struct StorageProbeResult {
    // false means the headroom gate refused the probe and nothing was touched.
    bool ran = false;
    bool passed = false;
    // Human-readable reason for a skip or a failure.
    QString reason;
    // The unique directory the probe owned (removed again on success).
    QString directory;
    qint64 bytesWritten = 0;
    qint64 bytesReadBack = 0;
    qint64 fsyncMs = 0;
    qint64 renameMs = 0;
    qint64 totalMs = 0;
    // True when every probe artefact was removed again.
    bool cleanedUp = true;
};

// Read-only storage/output diagnostics for Settings → Troubleshooters.
//
// Passive checks (folder, permissions, free space, configured limit) are derived
// from the live StorageManager on every read. The one destructive-ish action is
// the explicit output write test: it creates a uniquely named hidden folder in
// the recording directory, writes a small payload, flushes/fsyncs it, renames it
// (the same finalize step a recording uses), reads it back, then removes it.
// Probe files never use a media extension so they can never be counted as
// recordings or become cleanup candidates, and the probe is refused outright
// when the library is already over its limit or the volume is nearly full, so
// running it can never trigger automatic cleanup of a real recording.
class StorageOutputTroubleshooter : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QVariantMap summary READ summary NOTIFY changed)
    Q_PROPERTY(QString summaryText READ summaryText NOTIFY changed)
    Q_PROPERTY(QVariantList rows READ rows NOTIFY changed)
    Q_PROPERTY(QString outputPath READ outputPath NOTIFY changed)
public:
    explicit StorageOutputTroubleshooter(QObject *parent = nullptr);
    ~StorageOutputTroubleshooter() override;

    bool available() const {
        return m_manager != nullptr;
    }
    bool busy() const {
        return m_probeRunning;
    }
    // {passed, failed, unverified, total}: counts across the check rows.
    QVariantMap summary() const;
    QString summaryText() const;
    // One row per check: {kind:"check", id, title, status, statusText, detail,
    // fields:[{label,value}]}.
    QVariantList rows() const;
    QString outputPath() const;

    // Application wires the live manager; tests may supply their own.
    void setStorageManager(StorageManager *manager);

    // Re-read the passive checks (no filesystem writes).
    Q_INVOKABLE void refresh();
    // Explicit, user-triggered disposable write/flush/rename/read-back/cleanup.
    Q_INVOKABLE void runWriteTest();

    // Pure probe, callable from tests and from the worker.
    static StorageProbeResult performProbe(const QString &directory, qint64 maxBytes = 1 << 20);

    // Refuse the write test when the library is over its limit (creating files
    // would wake the directory watcher and could trigger cleanup) or when the
    // volume lacks headroom. Returns true when it is safe to probe.
    static bool hasHeadroom(qint64 usedSize, qint64 maxSize, qint64 freeSpace, qint64 probeBytes,
                            QString *reason);

signals:
    void changed();

private:
    void refreshFromManager();
    void finishProbe();

    StorageManager *m_manager = nullptr;
    QFutureWatcher<StorageProbeResult> m_watcher;
    StorageProbeResult m_probe;
    bool m_probeRunning = false;
    quint64 m_generation = 0;
    quint64 m_runGeneration = 0;
};
} // namespace TrophyBackend
