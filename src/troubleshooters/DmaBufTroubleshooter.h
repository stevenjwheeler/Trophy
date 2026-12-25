/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "capture/IVideoCaptureSource.h"
#include "encoding/IEncoder.h"

#include <QObject>
#include <QTimer>
#include <QVariantMap>

#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>

namespace TrophyBackend {
class AudioMixer;
class SettingsManager;

// Evidence from delivered buffers and the production encoder, not capabilities.
struct DmaBufTestEvidence {
    qint64 dmaFrames = 0, shmFrames = 0;
    qint64 singlePlane = 0, multiPlane = 0;
    qint64 direct = 0, egl = 0, vpp = 0;
    qint64 accepted = 0, decoded = 0, fallback = 0, dropped = 0;
    QString encoder, error;
    QVariantMap report() const;
};

// A single temporary portal session shared by the DMA-BUF and guided tests.
class DmaBufTroubleshooter : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(QString stage READ stage NOTIFY changed)
    Q_PROPERTY(QString testMode READ testMode NOTIFY changed)
    Q_PROPERTY(bool audioReady READ audioReady NOTIFY changed)
    Q_PROPERTY(QVariantMap result READ result NOTIFY changed)
public:
    explicit DmaBufTroubleshooter(QObject *parent = nullptr);
    ~DmaBufTroubleshooter() override;
    bool busy() const {
        return bool(m_run);
    }
    bool available() const {
        return m_available;
    }
    QString stage() const {
        return m_stage;
    }
    QVariantMap result() const {
        return m_result;
    }
    QString testMode() const {
        return m_mode;
    }
    bool audioReady() const {
        return m_audioReady;
    }
    void setAvailable(bool available);
    void setSettings(SettingsManager *settings) {
        m_settings = settings;
    }
    Q_INVOKABLE void start();
    Q_INVOKABLE void startGuided(const QString &mode);
    Q_INVOKABLE void checkAudio();
    Q_INVOKABLE void cancel();
signals:
    void changed();

private:
    friend class DmaBufTroubleshooterTest;
    struct Run {
        std::mutex mutex;
        std::condition_variable wake;
        std::deque<QueuedFrame> frames;
        bool stopping = false;
        QString mode = QStringLiteral("dma-buf");
        QString encoderSelection;
        EncoderConfig encoderConfig;
        bool nativeSize = false;
        qint64 queueDrops = 0, packets = 0;
        qint64 lastQueuedUs = -1;
        double p95Ms = 0;
        DmaBufTestEvidence evidence;
    };
    static void probe(Run &run, const std::function<void()> &complete);
    using ProbeEncoderFactory = std::function<std::unique_ptr<IEncoder>(const EncoderConfig &)>;
    static std::unique_ptr<IEncoder> createHardwareEncoder(const EncoderConfig &config);
    static void probeWithEncoder(Run &run, const std::function<void()> &complete,
                                 const ProbeEncoderFactory &factory);
    void receive(const VideoFrame &frame);
    void stop(const QString &reason = {});
    void poll();
    void sampleAudio();
    QVariantMap guidedResult() const;
    std::function<std::unique_ptr<IVideoCaptureSource>()> m_captureFactory;
    std::function<void(Run &, const std::function<void()> &)> m_probe = probe;
    std::unique_ptr<IVideoCaptureSource> m_capture;
    std::unique_ptr<Run> m_run;
    std::future<void> m_worker;
    QTimer m_deadline, m_poll;
    QTimer m_audioSample;
    SettingsManager *m_settings = nullptr;
    std::unique_ptr<AudioMixer> m_audioMixer;
    QVariantMap m_audioEvidence[3];
    bool m_audioReady = false, m_audioDesktop = false, m_audioFallback = false;
    bool m_portalGranted = false;
    QString m_audioVoice;
    bool m_available = true;
    bool m_cancelled = false;
    quint64 m_generation = 0;
    QString m_stage, m_stopReason;
    QString m_mode = QStringLiteral("dma-buf");
    QVariantMap m_result;
};
} // namespace TrophyBackend
