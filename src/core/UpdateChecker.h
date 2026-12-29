/*
 * Trophy - Game recording and clipping
 * Copyright (C) 2026
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "InstallInfo.h"

#include <QColor>
#include <QDateTime>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

namespace TrophyBackend {

/**
 * @brief Checks GitHub Releases for a newer Trophy version
 *
 * Queries the repo's latest stable release (drafts and
 * prereleases are excluded by the API) and compares its tag
 * against the running build's version. Branch builds
 * (`<base>-<branch>-<sha>`) never compare: a dev build would
 * always read as "behind" the nearest tag, which would nag
 * constantly with no actionable update.
 *
 * The check is opt-out (updateCheckEnabled, default on), runs
 * at most once a day, and is scheduled ~60s after startup so
 * it never races launch. Network errors are logged only — a
 * recorder must never nag about connectivity.
 */
class UpdateChecker : public QObject {
    Q_OBJECT
    // Set by Application before the first check (mirrors how
    // AppVersion reaches QML). Empty disables checking entirely.
    Q_PROPERTY(QString currentVersion READ currentVersion WRITE setCurrentVersion NOTIFY
                   currentVersionChanged)
    Q_PROPERTY(QString latestReleaseNotes READ latestReleaseNotes NOTIFY latestReleaseNotesChanged)
    Q_PROPERTY(bool archBinaryPackage READ archBinaryPackage CONSTANT)

public:
    explicit UpdateChecker(QObject *parent = nullptr);
    ~UpdateChecker() override;

    QString currentVersion() const {
        return m_currentVersion;
    }
    void setCurrentVersion(const QString &version);

    InstallKind installKind() const {
        return m_installKind;
    }
    void setInstallKind(InstallKind kind) {
        m_installKind = kind;
    }

    void setArchPackageName(const QString &name) {
        m_archBinaryPackage = name == QStringLiteral("trophy-recorder-bin");
    }
    bool archBinaryPackage() const {
        return m_archBinaryPackage;
    }
    Q_INVOKABLE QString archUpdateCommand(const QString &assetFileName) const;

    // Testing hook: when true, checkNow() skips the network and emits a
    // synthetic "newer version available" result using fakeUpdateVersion().
    bool forceFakeUpdate() const {
        return m_forceFakeUpdate;
    }
    void setForceFakeUpdate(bool on) {
        m_forceFakeUpdate = on;
    }

    QString fakeUpdateVersion() const {
        return m_fakeUpdateVersion;
    }
    void setFakeUpdateVersion(const QString &v) {
        m_fakeUpdateVersion = v;
    }

    QString latestAssetUrl() const {
        return m_latestAssetUrl;
    }
    QString latestDigest() const {
        return m_latestDigest;
    }
    QString latestAssetFileName() const {
        return m_latestAssetFileName;
    }
    QString latestReleaseNotes() const {
        return m_latestReleaseNotes;
    }

    // Release bodies arrive as GitHub-flavoured Markdown. The Info page
    // renders them as themed rich text instead of showing raw syntax.
    Q_INVOKABLE QString formatReleaseNotes(const QString &markdown, const QColor &accentColor,
                                           const QColor &cardColor) const;

    // Release tag -> comparable parts. Pure + static for unit
    // tests (no network involved). Returns false for non-release
    // shapes (branch stamps, empty, garbage).
    static bool parseVersion(const QString &tag, int *major, int *minor, int *patch);
    // Three-way compare of parsed versions: 1 = a newer,
    // 0 = equal, -1 = older.
    static int compareVersions(int aMajor, int aMinor, int aPatch, int bMajor, int bMinor,
                               int bPatch);

public slots:
    // One-shot check (also used by the Info page's manual
    // "Check for updates"). Emits checkFinished; the daily
    // schedule ignores the result and re-arms.
    void checkNow();

signals:
    void currentVersionChanged();
    void checkFinished(bool newerAvailable, const QString &latestVersion,
                       const QString &releaseUrl);
    // Emitted when a check cannot be completed (network/HTTP or
    // unparseable release metadata). UI should report failure rather
    // than "latest version".
    void checkFailed();
    // Emitted alongside checkFinished with the selected release asset (if any)
    // for the running install kind. Empty when no asset matched.
    void detailsReady(const QString &assetUrl, const QString &assetFileName, const QString &digest);
    void latestReleaseNotesChanged();

private slots:
    void onReplyFinished();

private:
    friend class UpdateCheckerTestPeer;

    void startRequest();
    void processRelease(const QJsonObject &root);
    void publishRelease(const QJsonObject &root, bool newer);
    QString selectAssetUrl(const QJsonObject &root, QString *outFileName, QString *outDigest) const;

    QNetworkAccessManager m_network;
    QString m_currentVersion;
    QPointer<QNetworkReply> m_reply;

    InstallKind m_installKind = InstallKind::Unknown;
    bool m_archBinaryPackage = false;
    bool m_forceFakeUpdate = false;
    QString m_fakeUpdateVersion = QStringLiteral("99.0.0");
    QString m_latestAssetUrl;
    QString m_latestAssetFileName;
    QString m_latestDigest;
    QString m_latestReleaseNotes;
    // Bounds a hung GET: aborting settles via the normal error path so
    // one wedged request can't suppress checks for the whole session.
    QTimer m_requestTimeout;

    static constexpr const char *kApiUrl =
        "https://api.github.com/repos/stevenjwheeler/Trophy/releases/latest";
};

} // namespace TrophyBackend
