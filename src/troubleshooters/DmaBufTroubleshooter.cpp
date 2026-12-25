/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "DmaBufTroubleshooter.h"

#include "audio/AudioMixer.h"
#include "capture/WaylandPortalCapture.h"
#include "core/RecordingEngine.h"
#include "encoding/EncoderFactory.h"
#include "encoding/FFmpegEncoder.h"
#include "settings/SettingsManager.h"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QMetaObject>
#include <QtConcurrentRun>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <optional>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/mem.h>
}

namespace TrophyBackend {
QVariantMap DmaBufTestEvidence::report() const {
    const bool passed = error.isEmpty() && accepted >= 3 && decoded == accepted &&
                        singlePlane + multiPlane >= 3 && direct + egl + vpp >= 3 && !fallback &&
                        !dropped && !shmFrames;
    QString status = passed ? QStringLiteral("passed") : QStringLiteral("inconclusive");
    QString summary =
        QObject::tr("Not enough DMA-BUF frames were verified. Retry with an animated window.");
    if (passed)
        summary = QObject::tr("DMA-BUF works for the selected source and tested encoder.");
    else if (!error.isEmpty()) {
        status = QStringLiteral("failed");
        summary = error;
    } else if (shmFrames || fallback) {
        status = QStringLiteral("fallback");
        summary =
            QObject::tr("Shared-memory fallback was observed. DMA-BUF was not verified for this "
                        "selection. Try another source or check your graphics driver and portal.");
    } else if (dropped || (accepted && decoded != accepted)) {
        status = QStringLiteral("failed");
        summary = QObject::tr(
            "The captured frames did not complete the GPU encode/decode check reliably.");
    }
    return {{"status", status},
            {"summary", summary},
            {"encoder", encoder},
            {"dmaFrames", dmaFrames},
            {"shmFrames", shmFrames},
            {"singlePlane", singlePlane},
            {"multiPlane", multiPlane},
            {"direct", direct},
            {"egl", egl},
            {"vpp", vpp},
            {"accepted", accepted},
            {"decoded", decoded},
            {"fallback", fallback},
            {"dropped", dropped}};
}

DmaBufTroubleshooter::DmaBufTroubleshooter(QObject *parent) : QObject(parent) {
    m_captureFactory = [] { return std::make_unique<WaylandPortalCapture>(); };
    m_deadline.setSingleShot(true);
    connect(&m_deadline, &QTimer::timeout, this, [this] {
        if (!m_portalGranted)
            stop(tr("The portal did not start sharing in time."));
        else if (m_audioReady)
            stop(tr("The audio check was not started in time."));
        else
            stop();
    });
    m_poll.setInterval(25);
    connect(&m_poll, &QTimer::timeout, this, &DmaBufTroubleshooter::poll);
    m_audioSample.setInterval(250);
    connect(&m_audioSample, &QTimer::timeout, this, &DmaBufTroubleshooter::sampleAudio);
}

DmaBufTroubleshooter::~DmaBufTroubleshooter() {
    stop(tr("Test cancelled."));
    if (m_worker.valid())
        m_worker.get();
    m_capture.reset(); // Native teardown and every retained frame have settled.
}

void DmaBufTroubleshooter::setAvailable(bool available) {
    if (m_available == available)
        return;
    m_available = available;
    if (!available) {
        m_cancelled = true;
        stop(tr("Test cancelled because recording or background capture started."));
    }
    emit changed();
}

void DmaBufTroubleshooter::start() {
    startGuided(QStringLiteral("dma-buf"));
}

void DmaBufTroubleshooter::startGuided(const QString &mode) {
    if (busy() || !available())
        return;
    if (mode != "dma-buf" && mode != "capture" && mode != "encoder" && mode != "audio")
        return;
    if ((mode == "audio" || mode == "encoder") && !m_settings)
        return;
    m_mode = mode;
    m_result.clear();
    m_stopReason.clear();
    m_cancelled = false;
    m_portalGranted = false;
    m_audioReady = false;
    for (auto &role : m_audioEvidence)
        role.clear();
    const auto generation = ++m_generation;
    m_stage = mode == "dma-buf" ? tr("Select an animated window or screen in the sharing dialog.")
                                : tr("Select a moving window in the sharing dialog.");
    m_run = std::make_unique<Run>();
    m_run->mode = mode;
    if (mode == "encoder") {
        m_run->encoderSelection = m_settings->encoder();
        m_run->encoderConfig =
            RecordingEngine::encoderConfiguration(*m_settings, QSize{}, m_run->nativeSize);
    }
    m_capture = m_captureFactory();
    connect(m_capture.get(), &IVideoCaptureSource::captureError, this,
            [this, generation](const QString &error) {
                if (m_generation != generation || !m_capture)
                    return;
                if (m_capture->lastErrorKind() == IVideoCaptureSource::CaptureErrorKind::Cancelled)
                    m_cancelled = true;
                stop(error);
            });
    connect(m_capture.get(), &IVideoCaptureSource::captureStarted, this, [this, generation] {
        if (m_generation != generation || !m_run)
            return;
        {
            std::lock_guard lock(m_run->mutex);
            if (m_run->stopping)
                return;
        }
        m_portalGranted = true;
        if (m_mode == "audio") {
            m_audioReady = true;
            m_stage = tr("Start playing sound in the selected app and voice chat, then click Check "
                         "Audio. Speak into the microphone while Trophy listens.");
            m_deadline.start(60000);
        } else {
            m_stage =
                m_mode == "dma-buf"
                    ? tr("Testing delivered DMA-BUF frames. Keep the selected content moving…")
                    : tr("Keep the selected window moving while Trophy checks it…");
            m_deadline.start(8000);
        }
        emit changed();
    });
    m_capture->setFrameCallback([this](const VideoFrame &frame) { receive(frame); });
    m_worker = std::async(std::launch::async, [this, generation] {
        const auto complete = [this, generation] {
            QMetaObject::invokeMethod(
                this,
                [this, generation] {
                    if (m_generation == generation)
                        stop();
                },
                Qt::QueuedConnection);
        };
        try {
            if (m_run->mode == "dma-buf" || m_run->mode == "encoder")
                m_probe(*m_run, complete);
        } catch (...) {
            m_run->evidence.error = tr("The diagnostic worker could not complete.");
            complete();
        }
        // Never retire native capture before owner-thread prepareStopCapture().
        {
            std::unique_lock lock(m_run->mutex);
            m_run->wake.wait(lock, [this] { return m_run->stopping; });
            m_run->frames.clear();
        }
        m_capture->finishStopCapture();
    });
    m_poll.start();
    m_deadline.start(60000); // Includes the user's portal selection time.
    emit changed();
    {
        std::lock_guard lock(m_run->mutex);
        if (m_run->stopping)
            return;
    }
    CaptureConfig config;
    config.targetFps = 30;
    config.maxWidth = 1920;
    config.maxHeight = 1080;
    config.captureMouseCursor = false;
    config.persistPermission = false;
    config.windowOnly = mode != "dma-buf";
    if (mode == "encoder") {
        config.targetFps = m_run->encoderConfig.fps;
        config.useDmaBuf = m_settings->useDmaBuf();
    } else if (mode != "dma-buf") {
        config.useDmaBuf = false; // These checks only need frame delivery.
    }
    // Fresh grant only; no restore tokens are read or saved.
    if (!m_capture->initialize(config) || !m_capture->startCapture())
        stop(tr("Could not start the diagnostic capture."));
}

void DmaBufTroubleshooter::receive(const VideoFrame &frame) {
    std::lock_guard lock(m_run->mutex);
    if (m_run->stopping)
        return;
    if (frame.isDmaBuf)
        ++m_run->evidence.dmaFrames;
    else
        ++m_run->evidence.shmFrames;
    const auto &mode = m_run->mode;
    if (mode == "capture" || mode == "audio" || (mode == "dma-buf" && !frame.isDmaBuf))
        return;
    if (mode == "encoder") {
        const int fps = m_run->encoderConfig.fps;
        if (fps > 0 && m_run->lastQueuedUs >= 0 && frame.timestamp >= m_run->lastQueuedUs &&
            frame.timestamp - m_run->lastQueuedUs < 990000 / fps)
            return;
        m_run->lastQueuedUs = frame.timestamp;
        if (frame.width < 2 || frame.width > 8192 || frame.height < 2 || frame.height > 4320 ||
            (!frame.isDmaBuf && (!frame.data || frame.stride <= 0 || frame.stride > 8192 * 4)))
            return;
    }
    // At most one queued producer buffer plus the one currently being encoded.
    if (!m_run->frames.empty()) {
        ++m_run->queueDrops;
        return;
    }
    QueuedFrame retained(frame);
    if (!retained.isDmaBuf && !retained.data)
        return;
    m_run->frames.push_back(std::move(retained));
    m_run->wake.notify_one();
}

void DmaBufTroubleshooter::cancel() {
    if (!busy())
        return;
    m_cancelled = true;
    stop(tr("Test cancelled."));
}

void DmaBufTroubleshooter::stop(const QString &reason) {
    if (!m_run)
        return;
    {
        std::lock_guard lock(m_run->mutex);
        if (m_run->stopping)
            return;
    }
    m_deadline.stop();
    m_audioReady = false;
    if (m_audioMixer) {
        m_audioSample.stop();
        sampleAudio();
        m_audioMixer->stopSourcesAsync();
    }
    m_stopReason = reason;
    m_stage = tr("Releasing capture and checking results…");
    m_capture->setFrameCallback({});
    m_capture->prepareStopCapture();
    {
        std::lock_guard lock(m_run->mutex);
        m_run->stopping = true;
    }
    m_run->wake.notify_one();
    emit changed();
}

void DmaBufTroubleshooter::poll() {
    if (!m_worker.valid() ||
        m_worker.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    if (m_audioMixer) {
        for (int role = 0; role < AudioMixer::kTrackCount; ++role)
            if (m_audioMixer->sourceOperationPending(role))
                return;
        m_audioMixer.reset();
    }
    m_worker.get();
    m_poll.stop();
    m_deadline.stop();
    m_result = m_mode == "dma-buf" ? m_run->evidence.report() : guidedResult();
    if (!m_stopReason.isEmpty() || m_cancelled) {
        m_result["status"] = m_cancelled ? QStringLiteral("cancelled") : QStringLiteral("failed");
        m_result["summary"] = m_stopReason.isEmpty() ? tr("Test cancelled.") : m_stopReason;
    }
    m_capture.reset();
    m_run.reset();
    m_stage = tr("Test complete");
    emit changed();
}

void DmaBufTroubleshooter::checkAudio() {
    if (!m_audioReady || !m_capture || !m_settings)
        return;
    m_audioReady = false;
    m_stage = tr("Finding the audio routes for the selected window…");
    m_deadline.start(20000);
    emit changed();
    if (!m_run || m_run->stopping)
        return;
    const auto input = RecordingEngine::snapshotAudio(*m_settings, m_capture.get(), {}, {}, true);
    const auto generation = m_generation;
    auto *watcher = new QFutureWatcher<RecordingEngine::AudioPreparation>(this);
    connect(watcher, &QFutureWatcher<RecordingEngine::AudioPreparation>::finished, this,
            [this, watcher, generation] {
                watcher->deleteLater();
                if (generation != m_generation || !m_run || m_run->stopping)
                    return;
                try {
                    const auto prepared = watcher->result();
                    m_audioMixer = std::make_unique<AudioMixer>(48000, 2);
                    const auto routing =
                        RecordingEngine::configureAudio(m_audioMixer.get(), prepared);
                    m_audioDesktop = prepared.mode == "desktop";
                    m_audioFallback = routing.gamePending;
                    m_audioVoice = prepared.voiceApp;
                    m_audioMixer->ensureSourcesStartedAsync();
                } catch (...) {
                    stop(tr("The audio routes could not be checked."));
                    return;
                }
                m_stage = tr("Checking audio for 8 seconds. Keep the sound playing and speak into "
                             "your microphone…");
                m_audioSample.start();
                m_deadline.start(8000);
                emit changed();
            });
    watcher->setFuture(
        QtConcurrent::run([input] { return RecordingEngine::lookupAudioPreparation(input); }));
}

void DmaBufTroubleshooter::sampleAudio() {
    for (int role = 0; role < AudioMixer::kTrackCount; ++role) {
        auto &evidence = m_audioEvidence[role];
        const auto signal = m_audioMixer->semanticAudioDiagnostics(role);
        const auto name = m_audioMixer->semanticSourceName(role);
        if (!name.isEmpty())
            evidence["name"] = name;
        evidence["received"] =
            evidence.value("received").toBool() || signal.value("received").toBool();
        evidence["clipped"] =
            evidence.value("clipped").toBool() || signal.value("clippingRisk").toBool();
        evidence["peak"] =
            std::max(evidence.value("peak").toDouble(), signal.value("peak").toDouble());
    }
}

QVariantMap DmaBufTroubleshooter::guidedResult() const {
    const auto &e = m_run->evidence;
    const auto delivered = e.dmaFrames + e.shmFrames;
    QString status = QStringLiteral("inconclusive");
    QString summary, details;
    if (m_mode == "capture") {
        if (delivered >= 3) {
            status = QStringLiteral("passed");
            summary = tr("The portal shared the selected window and PipeWire delivered video.");
        } else {
            summary = tr(
                "Too few frames arrived to verify capture. Retry with a visible, moving window.");
        }
        details = tr("Frames delivered: %1").arg(delivered);
    } else if (m_mode == "encoder") {
        if (!e.error.isEmpty() || e.dropped || e.accepted != e.decoded) {
            status = QStringLiteral("failed");
            summary =
                e.error.isEmpty() ? tr("Some encoder inputs failed or did not decode.") : e.error;
        } else if (e.decoded < 3) {
            summary = tr("Too few frames were encoded and decoded. Retry with a moving window.");
        } else {
            status = QStringLiteral("passed");
            summary =
                tr("All submitted frames encoded and decoded using the saved encoder settings.");
        }
        details = tr("Encoder: %1\nCaptured / accepted / decoded: %2 / %3 / %4\nSkipped by the "
                     "test queue: %5\nEncoder drops: %6")
                      .arg(e.encoder.isEmpty() ? tr("None") : e.encoder)
                      .arg(delivered)
                      .arg(e.accepted)
                      .arg(e.decoded)
                      .arg(m_run->queueDrops)
                      .arg(e.dropped);
        if (m_run->queueDrops)
            details +=
                "\n" + tr("Frames skipped by the test queue were never sent to the encoder.");
        if (m_run->packets)
            details +=
                "\n" + tr("95th-percentile encode call: %L1 ms").arg(m_run->p95Ms, 0, 'f', 2);
    } else {
        if (!m_audioEvidence[0].contains("received")) {
            return {{"status", status}, {"summary", tr("Audio sampling did not start.")}};
        }
        bool heardAll = !m_audioFallback, clipped = false;
        const QString roles[]{m_audioDesktop || m_audioFallback ? tr("System audio")
                                                                : tr("Selected app"),
                              tr("Voice chat"), tr("Microphone")};
        QStringList lines;
        for (int role = 0; role < AudioMixer::kTrackCount; ++role) {
            const auto &evidence = m_audioEvidence[role];
            const auto name = evidence.value("name").toString();
            const auto peak = evidence.value("peak").toDouble();
            QString detail;
            if (role == 1 && (m_audioDesktop || m_audioFallback))
                detail = tr("Not measured separately when using the desktop mix.");
            else if (role == 1 && m_audioVoice.isEmpty())
                detail = tr("No voice chat app configured.");
            else if (!evidence.value("received").toBool())
                detail = tr("No audio buffers arrived.");
            else if (peak == 0.0)
                detail = tr("Audio buffers arrived, but the source was silent.");
            else
                detail = tr("Signal received · peak %L1%.").arg(peak * 100, 0, 'f', 1);
            if (role != 1 || (!m_audioDesktop && !m_audioFallback && !m_audioVoice.isEmpty()))
                heardAll &= peak > 0.0;
            if (evidence.value("clipped").toBool()) {
                detail += " " + tr("Some samples reached full scale.");
                clipped = true;
            }
            lines << (name.isEmpty() ? tr("%1: %2").arg(roles[role], detail)
                                     : tr("%1 (%2): %3").arg(roles[role], name, detail));
        }
        details = lines.join('\n');
        if (m_audioFallback)
            summary = tr("No matching audio stream was found for the selected window. Trophy "
                         "checked the desktop mix instead.");
        else if (!heardAll)
            summary = tr("Some routes had no signal. Keep the app and voice audio playing and "
                         "speak while the test is running.");
        else if (clipped) {
            status = QStringLiteral("warning");
            summary = tr("All expected routes had signal, but some samples reached full scale.");
        } else {
            status = QStringLiteral("passed");
            summary = tr("All expected routes delivered an audio signal.");
        }
    }
    return {{"status", status}, {"summary", summary}, {"details", details}};
}

void DmaBufTroubleshooter::probe(Run &run, const std::function<void()> &complete) {
    probeWithEncoder(run, complete, createHardwareEncoder);
}

std::unique_ptr<IEncoder> DmaBufTroubleshooter::createHardwareEncoder(const EncoderConfig &config) {
    // Explicit hardware H.264 selection. Software success cannot pass this test.
    for (const auto &info : EncoderFactory::detectAvailableEncoders()) {
        if (info.type != IEncoder::EncoderType::NVENC_H264 &&
            info.type != IEncoder::EncoderType::VAAPI_H264)
            continue;
        auto candidate = EncoderFactory::create(info.type);
        if (candidate && candidate->initialize(config))
            return candidate;
    }
    return {};
}

void DmaBufTroubleshooter::probeWithEncoder(Run &run, const std::function<void()> &complete,
                                            const ProbeEncoderFactory &factory) {
    std::unique_ptr<IEncoder> encoder;
    FFmpegEncoder *native = nullptr;
    const bool dmaOnly = run.mode == "dma-buf";
    std::vector<double> timings;
    struct Decoder {
        AVCodecContext *context = nullptr;
        AVFrame *frame = av_frame_alloc();
        AVPacket *packet = av_packet_alloc();
        ~Decoder() {
            avcodec_free_context(&context);
            av_frame_free(&frame);
            av_packet_free(&packet);
        }
    } decoder;
    auto &e = run.evidence;
    auto drain = [&] {
        for (;;) {
            int rc = avcodec_receive_frame(decoder.context, decoder.frame);
            if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF)
                return true;
            if (rc < 0 || decoder.frame->decode_error_flags ||
                decoder.frame->width != encoder->width() ||
                decoder.frame->height != encoder->height())
                return false;
            ++e.decoded;
            av_frame_unref(decoder.frame);
        }
    };
    auto decode = [&](const std::vector<EncodedPacket> &packets) {
        for (const auto &packet : packets) {
            if (packet.data.empty() || packet.data.size() > 32 * 1024 * 1024 ||
                av_new_packet(decoder.packet, int(packet.data.size())) < 0)
                return false;
            memcpy(decoder.packet->data, packet.data.data(), packet.data.size());
            const int rc = avcodec_send_packet(decoder.context, decoder.packet);
            av_packet_unref(decoder.packet);
            if (rc < 0 || !drain())
                return false;
            ++run.packets;
        }
        return true;
    };
    int submitted = 0;
    int64_t originUs = 0, lastUs = -1;
    for (;;) {
        std::optional<QueuedFrame> queued;
        {
            std::unique_lock lock(run.mutex);
            run.wake.wait(lock, [&] { return run.stopping || !run.frames.empty(); });
            if (run.stopping) {
                run.frames.clear();
                break;
            }
            queued.emplace(std::move(run.frames.front()));
            run.frames.pop_front();
        }
        auto &frame = *queued;
        if (frame.width < 2 || frame.height < 2 || frame.width > 8192 || frame.height > 4320) {
            e.error = tr("The selected source has unsupported dimensions.");
            break;
        }
        if (!encoder) {
            auto config = run.encoderConfig;
            if (dmaOnly || run.nativeSize) {
                config.width = frame.width & ~1;
                config.height = frame.height & ~1;
            }
            if (dmaOnly) {
                config.fps = 30;
                config.bitrate = 8000;
                encoder = factory(config);
            } else if (config.width >= 2 && config.height >= 2 && config.width <= 8192 &&
                       config.height <= 4320) {
                auto candidate = EncoderFactory::create(run.encoderSelection);
                if (candidate && candidate->initialize(config)) {
                    encoder = std::move(candidate);
                }
            }
            if (!encoder) {
                e.error = dmaOnly
                              ? tr("DMA-BUF was delivered, but no H.264 hardware encoder could be "
                                   "initialized. Check the graphics driver. Software encoding does "
                                   "not verify GPU import.")
                              : tr("Could not initialize %1 at %2 × %3 with the saved settings.")
                                    .arg(run.encoderSelection)
                                    .arg(config.width)
                                    .arg(config.height);
                break;
            }
            native = dynamic_cast<FFmpegEncoder *>(encoder.get());
            e.encoder = encoder->name();
            QObject::connect(
                encoder.get(), &IEncoder::encodingError, encoder.get(),
                [&e](const QString &error) { e.error = error; }, Qt::DirectConnection);
            const auto *codec = avcodec_find_decoder(static_cast<AVCodecID>(encoder->codecId()));
            if (codec)
                decoder.context = avcodec_alloc_context3(codec);
            if (!native || !decoder.context || !decoder.frame || !decoder.packet) {
                e.error = tr("Could not allocate the diagnostic decoder.");
                break;
            }
            const auto extra = encoder->extraData();
            decoder.context->extradata =
                static_cast<uint8_t *>(av_mallocz(extra.size() + AV_INPUT_BUFFER_PADDING_SIZE));
            if (!decoder.context->extradata) {
                e.error = tr("Could not allocate decoder headers.");
                break;
            }
            if (!extra.empty())
                memcpy(decoder.context->extradata, extra.data(), extra.size());
            decoder.context->extradata_size = int(extra.size());
            decoder.context->thread_count = 1;
            decoder.context->err_recognition = AV_EF_EXPLODE;
            if (avcodec_open2(decoder.context, codec, nullptr) < 0) {
                e.error = tr("Could not open the diagnostic decoder.");
                break;
            }
            originUs = frame.timestamp;
        }
        frame.timestamp = dmaOnly ? int64_t(submitted) * 1000000 / 30
                                  : std::max(lastUs + 1, frame.timestamp - originUs);
        lastUs = frame.timestamp;
        ++submitted;
        const auto before =
            native->zeroCopyFrames() + native->eglImportFrames() + native->vaapiVppFrames();
        std::vector<EncodedPacket> packets;
        const auto started = std::chrono::steady_clock::now();
        encoder->encodeFrames(frame, packets);
        if (!dmaOnly)
            timings.push_back(std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - started)
                                  .count());
        const auto after =
            native->zeroCopyFrames() + native->eglImportFrames() + native->vaapiVppFrames();
        if (frame.isDmaBuf && after > before) {
            if (frame.dmaBufLayout().count > 1)
                ++e.multiPlane;
            else
                ++e.singlePlane;
        }
        if (!decode(packets)) {
            e.error = tr("The encoder's output could not be decoded cleanly.");
            break;
        }
        if (submitted >= (dmaOnly ? 90 : 360))
            break;
    }
    if (native) {
        // Import failures can leave an initialized hardware encoder with no
        // accepted pictures. Neither it nor the unused decoder needs EOF.
        if (e.error.isEmpty() && native->acceptedFrames() > 0) {
            std::vector<EncodedPacket> tail;
            if (encoder->flush(tail) < 0 || !decode(tail) ||
                avcodec_send_packet(decoder.context, nullptr) < 0 || !drain())
                e.error = tr("The diagnostic encoder/decoder could not finish cleanly.");
        }
        e.direct = native->zeroCopyFrames();
        e.egl = native->eglImportFrames();
        e.vpp = native->vaapiVppFrames();
        e.accepted = native->acceptedFrames();
        e.fallback = native->fallbackFrames();
        e.dropped = native->droppedFrames() + native->rejectedFrames();
    }
    if (!timings.empty()) {
        std::sort(timings.begin(), timings.end());
        run.p95Ms = timings[(95 * timings.size() + 99) / 100 - 1];
    }
    complete();
}
} // namespace TrophyBackend
