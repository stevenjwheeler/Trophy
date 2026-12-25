/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "audio/AudioApplicationRegistry.h"
#include "audio/AudioDeviceEnumerator.h"
#include "capture/CaptureFactory.h"
#include "core/Application.h"
#include "core/RecordingEngine.h"
#include "detection/GameDetectionService.h"
#include "encoding/EncoderFactory.h"
#include "settings/SettingsManager.h"

#include <QDBusConnection>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QFutureWatcher>
#include <QtConcurrentRun>

namespace TrophyBackend {
namespace {
enum class Status {
    Info,
    Passed,
    Warning,
    Failed,
    Unverified
};

QVariantMap check(const QString &title, const QString &detail, Status status = Status::Info) {
    QString key, label;
    switch (status) {
    case Status::Passed:
        key = "passed";
        label = Application::tr("Passed");
        break;
    case Status::Warning:
        key = "warning";
        label = Application::tr("Check");
        break;
    case Status::Failed:
        key = "failed";
        label = Application::tr("Failed");
        break;
    case Status::Unverified:
        label = Application::tr("Not verified");
        break;
    case Status::Info:
        break;
    }
    return {{"title", title}, {"detail", detail}, {"status", key}, {"statusText", label}};
}

QVariantMap deviceNames(const QList<AudioDeviceInfo> &devices) {
    QVariantMap names;
    for (const auto &device : devices) {
        if (device.id != "default")
            names.insert(device.id, device.name);
    }
    return names;
}

QVariantMap deviceCheck(const QString &title, const QString &id, const QVariantMap &names,
                        bool verified) {
    const bool useDefault = id.isEmpty() || id == "default";
    const auto selection = useDefault ? Application::tr("System default") : id;
    if (!verified)
        return check(title, Application::tr("%1 · Device list not verified.").arg(selection),
                     Status::Unverified);
    if (names.isEmpty())
        return check(
            title,
            Application::tr("%1 · PipeWire reported no devices of this type.").arg(selection),
            Status::Warning);
    if (useDefault)
        return check(title, Application::tr("System default · %n device(s) found.", nullptr,
                                            int(names.size())));
    if (!names.contains(id))
        return check(title,
                     Application::tr(
                         "%1 is missing. Reconnect it or select another device in Audio Recording.")
                         .arg(id),
                     Status::Warning);
    return check(title, names.value(id).toString(), Status::Passed);
}

QVariantMap sourceCheck(const QString &title, const QVariantMap &health, int role) {
    const auto key = QStringLiteral("audio%1").arg(role);
    const auto state = health.value(key).toString();
    const auto name = health.value(key + "Name").toString();
    const auto signal = health.value(key + "Signal").toMap();
    using App = Application;
    if (state == "not-configured")
        return check(title, App::tr("No voice chat app is configured for this session."));
    if (state == "included-in-desktop")
        return check(title, App::tr("Included in the desktop mix; no separate signal to measure."));
    if (state == "muted" || state == "desktop-mix-muted")
        return check(title, state == "muted" ? App::tr("Muted in Trophy.")
                                             : App::tr("The desktop mix is muted."));
    if (state == "starting")
        return check(title, App::tr("Connecting to the audio source…"), Status::Unverified);
    if (state != "capturing")
        return check(title,
                     state == "desktop-mix-unavailable"
                         ? App::tr("The desktop mix is unavailable.")
                         : App::tr("Source unavailable. Check that the device or app is active."),
                     Status::Warning);

    const auto connected =
        name.isEmpty() ? App::tr("Connected.") : App::tr("Connected to %1.").arg(name);
    if (!signal.value("received").toBool())
        return check(title, connected + " " + App::tr("No audio buffers received yet."),
                     Status::Unverified);
    if (!signal.contains("peak"))
        return check(title,
                     connected + " " +
                         App::tr("No recent buffers; last received %1 ms ago.")
                             .arg(signal.value("lastBufferAgeMs").toLongLong()),
                     Status::Warning);
    if (signal.value("clippingRisk").toBool())
        return check(
            title,
            connected + " " +
                App::tr("Recent samples reached full scale. Try lowering the source level."),
            Status::Warning);
    if (signal.value("peak").toDouble() == 0.0)
        return check(title,
                     connected + " " + App::tr("Buffers are arriving, but the source is silent."),
                     Status::Unverified);
    return check(title,
                 connected + " " +
                     App::tr("Signal received · peak %L1%.")
                         .arg(signal.value("peak").toDouble() * 100, 0, 'f', 1),
                 Status::Passed);
}
} // namespace

bool Application::recordingChecksPending(const QString &mode) const {
    return (mode == "audio" && m_audioDeviceCheckPending) ||
           (mode == "capture" && m_screenCastCheckPending) ||
           (mode == "encoder" && m_encoderCheckPending);
}

void Application::refreshAudioRoutingChecks() {
    if (m_audioDeviceCheckPending)
        return;
    m_audioDeviceCheckPending = true;
    auto *watcher = new QFutureWatcher<QVariantMap>(this);
    connect(watcher, &QFutureWatcher<QVariantMap>::finished, this, [this, watcher] {
        try {
            m_audioDeviceCheck = watcher->result();
        } catch (...) {
            m_audioDeviceCheck.clear();
        }
        m_audioDeviceCheckPending = false;
        watcher->deleteLater();
        emit recordingChecksChanged();
    });
    watcher->setFuture(QtConcurrent::run([] {
        // Read the registry on a worker without replacing the Settings device model.
        AudioDeviceEnumerator devices;
        return QVariantMap{{"complete", devices.deviceScanComplete()},
                           {"inputs", deviceNames(devices.inputDevices())},
                           {"outputs", deviceNames(devices.outputDevices())}};
    }));
}

QVariantList Application::audioRoutingChecks() const {
    if (!m_settingsManager)
        return {check(tr("Audio settings"), tr("Settings are unavailable."), Status::Unverified)};
    const auto &settings = *m_settingsManager;
    const bool desktop = settings.audioMode() == "desktop";
    const auto voice = settings.voiceChatApp().trimmed();
    const auto health = m_recordingEngine ? m_recordingEngine->captureHealth() : QVariantMap{};
    QVariantList rows{
        check(tr("Saved audio mode"),
              desktop ? tr("Desktop audio · mixed track.")
                      : (settings.separateAudioTracks() ? tr("Per-game audio · separate tracks.")
                                                        : tr("Per-game audio · mixed track.")))};

    const bool verified =
        !m_audioDeviceCheckPending && m_audioDeviceCheck.value("complete").toBool();
    if (!verified)
        rows.append(check(tr("PipeWire devices"),
                          m_audioDeviceCheckPending
                              ? tr("Scanning for input and output devices…")
                              : tr("Could not complete the device scan. Check that PipeWire is "
                                   "running, then refresh."),
                          Status::Unverified));
    rows.append(deviceCheck(tr("Saved microphone"), settings.microphoneDevice(),
                            m_audioDeviceCheck.value("inputs").toMap(), verified));
    if (desktop)
        rows.append(deviceCheck(tr("Saved system audio device"), settings.gameAudioDevice(),
                                m_audioDeviceCheck.value("outputs").toMap(), verified));
    if (!desktop && !voice.isEmpty()) {
        QString found;
        const bool available =
            m_audioApplicationRegistry && m_audioApplicationRegistry->available();
        if (available) {
            const auto apps = m_audioApplicationRegistry->applications();
            for (const auto &entry : apps) {
                const auto app = entry.toMap();
                const auto binary = app.value("binary").toString();
                if (binary.compare(voice, Qt::CaseInsensitive) == 0) {
                    found = app.value("name", binary).toString();
                    break;
                }
            }
        }
        rows.append(check(
            tr("Saved voice chat app"),
            !found.isEmpty() ? tr("%1 is visible in PipeWire.").arg(found)
            : available
                ? tr("%1 has no visible audio stream. Open it and play audio, then check again.")
                      .arg(voice)
                : tr("%1 · PipeWire app discovery is unavailable.").arg(voice),
            found.isEmpty() ? Status::Unverified : Status::Passed));
    } else if (!desktop) {
        rows.append(check(tr("Saved voice chat app"), tr("None selected.")));
    }

    if (health.isEmpty())
        return rows;
    const auto streams = health.value("audioStreams").toList();
    const bool fallback = health.value("desktopFallback").toBool();
    const bool system = health.value("desktopAudio").toBool() || fallback;
    const auto layout =
        health.value("separateAudio").toBool() ? tr("Separate tracks") : tr("Mixed track");
    rows.append(
        check(tr("Live audio routing"),
              layout + " · " + tr("%n output audio stream(s).", nullptr, int(streams.size())),
              streams.isEmpty() ? Status::Warning : Status::Info));
    if (fallback)
        rows.append(check(tr("Desktop fallback"),
                          tr("Waiting for a matching game audio stream. Other desktop apps may be "
                             "audible while the fallback is active."),
                          Status::Warning));
    rows.append(sourceCheck(system ? tr("Live system audio") : tr("Live game audio"), health, 0));
    rows.append(sourceCheck(tr("Live voice chat"), health, 1));
    rows.append(sourceCheck(tr("Live microphone"), health, 2));
    return rows;
}

void Application::refreshCapturePermissionChecks() {
    if (m_screenCastCheckPending)
        return;
    m_screenCastCheckPending = true;
    auto call = QDBusMessage::createMethodCall("org.freedesktop.portal.Desktop",
                                               "/org/freedesktop/portal/desktop",
                                               "org.freedesktop.DBus.Properties", "GetAll");
    call.setArguments({QStringLiteral("org.freedesktop.portal.ScreenCast")});
    auto *watcher =
        new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(call, 3000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher] {
        const QDBusPendingReply<QVariantMap> reply = *watcher;
        m_screenCastCheck = reply.isValid() ? reply.value() : QVariantMap{};
        m_screenCastCheck.insert("checked", true);
        m_screenCastCheckPending = false;
        watcher->deleteLater();
        emit recordingChecksChanged();
    });
}

QVariantList Application::capturePermissionChecks() const {
    const auto server = CaptureFactory::detectDisplayServer();
    const auto health = m_recordingEngine ? m_recordingEngine->captureHealth() : QVariantMap{};
    const auto issue = m_recordingEngine ? m_recordingEngine->lastCaptureIssue() : QString{};
    QVariantList rows{
        check(tr("Desktop session"),
              server == CaptureFactory::DisplayServer::Wayland
                  ? tr("Wayland session detected.")
                  : tr("Trophy needs a Wayland desktop session for capture."),
              server == CaptureFactory::DisplayServer::Wayland ? Status::Passed : Status::Warning)};
    const auto version = m_screenCastCheck.value("version").toUInt();
    if (m_screenCastCheckPending || !m_screenCastCheck.value("checked").toBool()) {
        rows.append(
            check(tr("ScreenCast portal"), tr("Checking the desktop portal…"), Status::Unverified));
    } else if (!version) {
        rows.append(check(tr("ScreenCast portal"),
                          tr("The portal did not report a ScreenCast version. Check "
                             "xdg-desktop-portal and the backend for your desktop."),
                          Status::Warning));
    } else {
        rows.append(check(tr("ScreenCast portal"),
                          tr("ScreenCast version %1 responded.").arg(version), Status::Passed));
        const auto types = m_screenCastCheck.value("AvailableSourceTypes");
        if (types.isValid()) {
            constexpr uint monitor = 1, window = 2;
            const auto mask = types.toUInt();
            rows.append(check(tr("Window sharing"),
                              mask & window ? tr("Advertised by the portal.")
                                            : tr("The portal does not advertise window sharing. "
                                                 "Automatic game capture needs a window."),
                              mask & window ? Status::Passed : Status::Warning));
            rows.append(check(tr("Screen sharing"),
                              mask & monitor ? tr("Advertised by the portal.")
                                             : tr("The portal does not advertise monitor sharing."),
                              mask & monitor ? Status::Passed : Status::Unverified));
        } else {
            rows.append(check(tr("Available sources"),
                              tr("The portal did not report supported source types."),
                              Status::Unverified));
        }
    }

    if (m_settingsManager && m_gameDetector) {
        const auto game = m_gameDetector->currentGameName();
        if (!game.isEmpty()) {
            const auto key = m_gameDetector->captureKeyForGame(game);
            const bool saved = !m_settingsManager->getRestoreTokenForIdentity(key, game).isEmpty();
            rows.append(check(
                tr("Saved game approval"),
                saved ? tr("%1 has a saved capture selection. The portal can still ask again.")
                            .arg(game)
                      : tr("%1 has no saved capture selection. Use the Games tab to check its "
                           "recording policy.")
                            .arg(game)));
        }
    }
    if (!issue.isEmpty())
        rows.append(check(tr("Last capture issue"), issue, Status::Warning));
    if (m_recordingEngine && (m_recordingEngine->requiresCaptureSelection() ||
                              m_recordingEngine->captureResumeRequired())) {
        rows.append(check(tr("Capture permission"),
                          tr("Trophy needs a fresh selection. Use the capture action on the "
                             "Dashboard and choose the source again."),
                          Status::Warning));
    } else if (health.value("deliveredFrames").toULongLong() > 0) {
        const auto transport = health.value("transport").toString();
        rows.append(check(tr("Capture permission"),
                          transport.isEmpty()
                              ? tr("The current capture delivered video.")
                              : tr("The current capture delivered video · %1.").arg(transport),
                          Status::Passed));
    }
    return rows;
}

void Application::refreshEncoderHealthChecks() {
    if (m_encoderCheckPending)
        return;
    m_encoderCheckPending = true;
    auto *watcher = new QFutureWatcher<QStringList>(this);
    connect(watcher, &QFutureWatcher<QStringList>::finished, this, [this, watcher] {
        try {
            m_encoderCheck = watcher->result();
            m_encoderCheckComplete = true;
        } catch (...) {
            m_encoderCheck.clear();
            m_encoderCheckComplete = false;
        }
        m_encoderCheckPending = false;
        watcher->deleteLater();
        emit recordingChecksChanged();
    });
    watcher->setFuture(QtConcurrent::run([] {
        QStringList encoders;
        for (const auto &info : EncoderFactory::detectAvailableEncoders())
            encoders << info.description;
        return encoders;
    }));
}

QVariantList Application::encoderHealthChecks() const {
    const auto health = m_recordingEngine ? m_recordingEngine->captureHealth() : QVariantMap{};
    const auto issue = m_recordingEngine ? m_recordingEngine->lastEncoderIssue() : QString{};
    QVariantList rows;
    if (m_settingsManager) {
        const auto &settings = *m_settingsManager;
        rows.append(
            check(tr("Saved encoder"),
                  tr("%1 · %2 fps · preset %3")
                      .arg(settings.encoder() == "auto" ? tr("Automatic") : settings.encoder())
                      .arg(settings.fps())
                      .arg(settings.encoderPreset())));
    }
    if (m_encoderCheckPending || !m_encoderCheckComplete) {
        rows.append(check(tr("Detected encoders"), tr("Reading the encoder catalogue…"),
                          Status::Unverified));
    } else {
        rows.append(check(tr("Detected encoders"),
                          m_encoderCheck.isEmpty() ? tr("No encoders detected.")
                                                   : m_encoderCheck.join(QStringLiteral(", ")),
                          m_encoderCheck.isEmpty() ? Status::Failed : Status::Info));
    }
    if (!issue.isEmpty())
        rows.append(check(tr("Last encoder issue"), issue, Status::Failed));
    const auto encoder = health.value("encoder").toString();
    if (encoder.isEmpty())
        return rows;

    const auto fps = health.value("targetFps").toInt();
    rows.append(check(tr("Live encoder"), tr("%1 · %2 × %3 at %4 fps")
                                              .arg(encoder)
                                              .arg(health.value("outputWidth").toInt())
                                              .arg(health.value("outputHeight").toInt())
                                              .arg(fps)));
    if (health.contains("recentEncodeP95Ms") && fps > 0) {
        const auto p95 = health.value("recentEncodeP95Ms").toDouble();
        const double budget = 1000.0 / fps;
        rows.append(check(tr("Recent encode time"),
                          tr("95th percentile: %L1 ms per encoder call (%2 samples). At %3 fps, "
                             "one frame interval is %L4 ms.")
                              .arg(p95, 0, 'f', 2)
                              .arg(health.value("recentEncodeSamples").toInt())
                              .arg(fps)
                              .arg(budget, 0, 'f', 2),
                          p95 > budget ? Status::Warning : Status::Info));
    } else {
        rows.append(check(tr("Recent encode time"),
                          tr("No recent timings. Keep the captured source moving."),
                          Status::Unverified));
    }
    const auto queueDrops = health.value("queueDrops").toULongLong();
    const auto encoderDrops = health.value("encoderDrops").toULongLong();
    rows.append(check(tr("Session drops"),
                      tr("Capture queue: %1 · Encoder input: %2")
                          .arg(queueDrops)
                          .arg(health.contains("encoderDrops") ? QString::number(encoderDrops)
                                                               : tr("Not measured")),
                      queueDrops || encoderDrops ? Status::Warning : Status::Info));
    if (health.contains("actualEncodeFps"))
        rows.append(
            check(tr("Recent encoder rate"),
                  tr("%L1 frames/s accepted. A quiet or static source may deliver fewer frames.")
                      .arg(health.value("actualEncodeFps").toDouble(), 0, 'f', 1)));
    return rows;
}
} // namespace TrophyBackend
