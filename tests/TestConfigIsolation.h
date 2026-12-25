/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtGlobal>

namespace TrophyTest {

// Point every unset XDG home directory at a throwaway folder for the lifetime of
// the process.
//
// Tests that construct SettingsManager write a complete settings file to
// QStandardPaths::ConfigLocation when that object is destroyed, and the test
// constructors never call load(). Without isolation a test run therefore
// overwrites the real ~/.config/trophy/settings.json with defaults - silently
// resetting setupCompleted, recordingsPath (the library pointer) and the
// storage limit among other preferences.
//
// Call this before QCoreApplication/QGuiApplication is created. Variables the
// launching harness already set are left untouched: the private PipeWire tests
// point XDG_RUNTIME_DIR and XDG_CONFIG_HOME at their own sandbox and need those
// exact paths to reach their service sockets.
inline void isolateConfigDirs() {
    // Deliberately leaked so the directory outlives every QObject; it is removed
    // by the temporary-directory cleanup at process exit.
    static QTemporaryDir *const isolation = [] {
        const QString base = QDir(QStringLiteral("/tmp/opencode")).exists()
                                 ? QStringLiteral("/tmp/opencode")
                                 : QDir::tempPath();
        return new QTemporaryDir(base + QStringLiteral("/trophy-test-isolation-XXXXXX"));
    }();
    if (!isolation->isValid())
        return;
    static const char *const keys[] = {"XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME",
                                       "XDG_RUNTIME_DIR"};
    for (const char *key : keys) {
        if (!qEnvironmentVariableIsEmpty(key))
            continue;
        const QString path = isolation->path() + QLatin1Char('/') + QLatin1String(key);
        if (!QDir().mkpath(path))
            continue;
        QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        qputenv(key, path.toUtf8());
    }
}

} // namespace TrophyTest
