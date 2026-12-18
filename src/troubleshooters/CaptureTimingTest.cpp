/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "CaptureTimingTest.h"

#include <QFile>
#include <QFileInfo>
#include <QtConcurrentRun>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

namespace TrophyBackend {
namespace {
constexpr int kScanSeconds = 30;
constexpr int kSampleWidth = 64, kSampleHeight = 36;
constexpr int kWarningMs = 150;
using Clock = std::chrono::steady_clock;
using Test = CaptureTimingTest;

struct Scan {
  const std::atomic_bool &cancelled;
  Clock::time_point deadline = Clock::now() + std::chrono::seconds(25);
  bool interrupted() const { return cancelled.load() || Clock::now() >= deadline; }
};

void require(bool ok, const char *message) {
  if (!ok) throw std::runtime_error(message);
}

// The reference has 200 ms flashes/tones with distinct 3 s and 4 s gaps.
// Match the complete cadence before interpreting timing or motion evidence.
std::optional<std::array<double, 3>> matchReference(const std::vector<double> &onsets) {
  std::optional<std::array<double, 3>> match;
  for (size_t i = 2; i < onsets.size(); ++i) {
    if (std::abs(onsets[i - 1] - onsets[i - 2] - 3.0) > 0.4 ||
        std::abs(onsets[i] - onsets[i - 1] - 4.0) > 0.4)
      continue;
    if (match) return {}; // Multiple runs: the A/V pairing would be ambiguous.
    match = {onsets[i - 2], onsets[i - 1], onsets[i]};
  }
  return match;
}

// Reject isolated samples and long bright/loud sections that aren't the test.
struct Pulses {
  std::vector<double> onsets;
  double start = 0;
  int count = 0;
  void add(double time, bool active) {
    if (!active) {
      if (count >= 2 && time - start >= 0.05 && time - start <= 0.48)
        onsets.push_back(start);
      count = 0;
      return;
    }
    if (count == 0) start = time;
    ++count;
  }
};

struct Picture {
  Pulses flashes;
  std::vector<double> times;
  std::vector<double> changes;
  using Sample = std::array<uint8_t, kSampleWidth * kSampleHeight>;
  Sample previous{};
  SwsContext *scaler = nullptr;
  ~Picture() { sws_freeContext(scaler); }

  void add(const AVFrame &frame, double time) {
    require(times.empty() || time >= times.back(), "Video timestamps went backwards.");
    require(frame.width > 0 && frame.width <= 8192 && frame.height > 0 &&
                frame.height <= 4320, "Unsupported video dimensions.");
    scaler = sws_getCachedContext(scaler, frame.width, frame.height,
                                  AVPixelFormat(frame.format), kSampleWidth, kSampleHeight,
                                  AV_PIX_FMT_GRAY8, SWS_AREA, nullptr, nullptr, nullptr);
    require(scaler, "Could not read the video picture.");
    Sample sample{};
    // libswscale can write SIMD padding at the end of a row.
    std::array<uint8_t, (kSampleWidth + 32) * kSampleHeight> pixels{};
    uint8_t *data[] = {pixels.data()};
    int stride[] = {kSampleWidth + 32};
    require(sws_scale(scaler, frame.data, frame.linesize, 0, frame.height, data, stride) ==
                kSampleHeight, "Could not sample the video picture.");
    for (int y = 0; y < kSampleHeight; ++y)
      std::copy_n(pixels.data() + y * stride[0], kSampleWidth, sample.data() + y * kSampleWidth);
    const auto center = sample[(kSampleHeight / 2) * kSampleWidth + kSampleWidth / 2];
    flashes.add(time, center > 190);
    // Ignore small codec/luma variations. The reference bar is much brighter
    // than its surroundings and moves continuously except at the wrap point.
    if (times.empty() || !std::equal(sample.begin(), sample.end(), previous.begin(),
        [](uint8_t a, uint8_t b) { return std::abs(int(a) - int(b)) <= 24; })) {
      changes.push_back(time);
      previous = sample;
    }
    times.push_back(time);
  }
};

struct Sound {
  Pulses tones;
  SwrContext *resampler = nullptr;
  AVChannelLayout inputLayout{};
  int inputFormat = AV_SAMPLE_FMT_NONE;
  int rate = 0, count = 0;
  double sine = 0, cosine = 0, power = 0, blockStart = 0;
  std::vector<double> sinTable, cosTable;
  double lastEnd = -1;
  ~Sound() {
    swr_free(&resampler);
    av_channel_layout_uninit(&inputLayout);
  }

  void add(AVFrame &frame, double time) {
    require(frame.sample_rate >= 8000 && frame.sample_rate <= 192000 &&
                frame.nb_samples > 0 && frame.nb_samples <= 32768 &&
                frame.ch_layout.nb_channels > 0 && frame.ch_layout.nb_channels <= 16,
            "Unsupported audio format.");
    if (!resampler) {
      rate = frame.sample_rate;
      inputFormat = frame.format;
      require(av_channel_layout_copy(&inputLayout, &frame.ch_layout) >= 0,
              "Could not read the audio layout.");
      AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
      require(swr_alloc_set_opts2(&resampler, &mono, AV_SAMPLE_FMT_FLT, rate,
                 &frame.ch_layout, AVSampleFormat(frame.format), rate, 0, nullptr) >= 0 &&
                 swr_init(resampler) >= 0, "Could not prepare the audio track.");
      for (int i = 0; i < rate / 100; ++i) {
        const double phase = 2 * std::numbers::pi * 1000 * i / rate;
        sinTable.push_back(std::sin(phase));
        cosTable.push_back(std::cos(phase));
      }
    }
    require(rate == frame.sample_rate && inputFormat == frame.format &&
                av_channel_layout_compare(&inputLayout, &frame.ch_layout) == 0,
            "The audio format changed during the test.");
    if (lastEnd >= 0 && std::abs(time - lastEnd) > 0.02) {
      count = 0;
      sine = cosine = power = 0;
      tones.count = 0;
    }
    std::vector<float> samples(frame.nb_samples);
    auto *output = reinterpret_cast<uint8_t *>(samples.data());
    const int size = swr_convert(resampler, &output, frame.nb_samples,
                                 const_cast<const uint8_t **>(frame.extended_data), frame.nb_samples);
    require(size >= 0, "Could not sample the audio track.");
    lastEnd = time + double(size) / rate;
    const int window = int(sinTable.size());
    for (int i = 0; i < size; ++i) {
      if (count == 0) blockStart = time + double(i) / rate;
      const double sample = samples[i];
      sine += sample * sinTable[count];
      cosine += sample * cosTable[count];
      power += sample * sample;
      if (++count != window) continue;
      const bool tone = power / window > 0.000025 &&
                        2 * (sine * sine + cosine * cosine) > 0.6 * window * power;
      tones.add(blockStart, tone);
      count = 0;
      sine = cosine = power = 0;
    }
  }
};

struct Decoder {
  AVCodecContext *context = nullptr;
  AVFrame *frame = av_frame_alloc();
  AVStream *stream = nullptr;
  ~Decoder() { av_frame_free(&frame); avcodec_free_context(&context); }

  void open(AVStream *input) {
    stream = input;
    const auto *codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (codec) context = avcodec_alloc_context3(codec);
    require(context && frame && avcodec_parameters_to_context(context, stream->codecpar) >= 0,
            "Could not prepare a decoder.");
    context->thread_count = 2;
    context->max_pixels = 8192LL * 4320;
    require(avcodec_open2(context, codec, nullptr) >= 0, "Could not open a decoder.");
  }

  template <typename Sample>
  void decode(const AVPacket *packet, const Scan &scan, double origin, Sample &output) {
    require(avcodec_send_packet(context, packet) >= 0, "The sample could not be decoded.");
    while (!scan.interrupted()) {
      const int rc = avcodec_receive_frame(context, frame);
      if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return;
      require(rc >= 0 && !frame->decode_error_flags, "The sample contains a damaged frame.");
      if (frame->best_effort_timestamp != AV_NOPTS_VALUE) {
        const double time = frame->best_effort_timestamp * av_q2d(stream->time_base) - origin;
        if (time <= kScanSeconds) output.add(*frame, time);
      }
      av_frame_unref(frame);
    }
  }
};

double longestGap(const std::vector<double> &times, double begin, double end) {
  double largest = 0, previous = begin;
  for (double time : times) {
    if (time <= begin) continue;
    if (time >= end) break;
    largest = std::max(largest, time - previous);
    previous = time;
  }
  return std::max(largest, end - previous);
}

QVariantMap makeResult(QString status, QString detail) {
  return {{"status", std::move(status)}, {"detail", std::move(detail)}};
}
} // namespace

CaptureTimingTest::CaptureTimingTest(QObject *parent) : QObject(parent) {
  connect(&m_worker, &QFutureWatcher<QVariantMap>::finished, this, [this] {
    m_result = m_cancelled.load() ? QVariantMap{} : m_worker.result();
    m_busy = false;
    emit changed();
  });
}

CaptureTimingTest::~CaptureTimingTest() {
  cancel();
  m_worker.waitForFinished();
}

void CaptureTimingTest::analyze(const QUrl &file) {
  if (busy() || !file.isLocalFile()) return;
  m_cancelled.store(false);
  m_busy = true;
  m_result.clear();
  m_worker.setFuture(QtConcurrent::run([this, path = file.toLocalFile()] {
    return inspect(path, m_cancelled);
  }));
  emit changed();
}

void CaptureTimingTest::cancel() {
  m_cancelled.store(true);
}

QVariantMap CaptureTimingTest::inspect(const QString &path, const std::atomic_bool &cancelled) {
  try {
    Scan scan{cancelled};
    const QFileInfo file(path);
    require(file.isFile(), "Choose a regular local recording file.");
    const auto extension = file.suffix().toLower();
    require(extension == "mkv" || extension == "mp4", "Choose an MKV or MP4 recording.");
    const auto *format = av_find_input_format(extension == "mkv" ? "matroska" : "mov");
    require(format, "Could not find the recording demuxer.");
    AVFormatContext *input = avformat_alloc_context();
    require(input, "Could not allocate the recording reader.");
    input->interrupt_callback = {[](void *opaque) {
      return int(static_cast<const Scan *>(opaque)->interrupted());
    }, &scan};
    input->format_whitelist = av_strdup(format->name);
    input->protocol_whitelist = av_strdup("file");
    const int opened = avformat_open_input(&input, QFile::encodeName(file.absoluteFilePath()).constData(),
                                           format, nullptr);
    const auto close = [](AVFormatContext *context) { avformat_close_input(&context); };
    std::unique_ptr<AVFormatContext, decltype(close)> owned(input, close);
    require(opened >= 0 && avformat_find_stream_info(input, nullptr) >= 0,
            "Could not read the recording.");
    Decoder video, audio;
    for (unsigned i = 0; i < input->nb_streams; ++i) {
      auto *stream = input->streams[i];
      if (!video.stream && stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
          !(stream->disposition & AV_DISPOSITION_ATTACHED_PIC))
        video.open(stream);
      if (!audio.stream && stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
        audio.open(stream);
    }
    require(video.stream, "No video track was found.");
    const double origin = input->start_time == AV_NOPTS_VALUE ? 0 : input->start_time / double(AV_TIME_BASE);
    const auto freePacket = [](AVPacket *packet) { av_packet_free(&packet); };
    std::unique_ptr<AVPacket, decltype(freePacket)> packet(av_packet_alloc(), freePacket);
    require(bool(packet), "Could not allocate the recording packet.");
    Picture picture;
    Sound sound;
    bool scanComplete = false;
    int read = 0;
    for (int i = 0; i < 20000 && !scan.interrupted(); ++i) {
      read = av_read_frame(input, packet.get());
      if (read < 0) { scanComplete = read == AVERROR_EOF; break; }
      const auto *stream = input->streams[packet->stream_index];
      if (packet->dts != AV_NOPTS_VALUE &&
          packet->dts * av_q2d(stream->time_base) - origin > kScanSeconds + 1) {
        scanComplete = true;
        break;
      }
      if (stream == video.stream) video.decode(packet.get(), scan, origin, picture);
      if (stream == audio.stream) audio.decode(packet.get(), scan, origin, sound);
      av_packet_unref(packet.get());
    }
    if (scan.interrupted()) return makeResult("unverified", tr("The analysis was cancelled or timed out."));
    require(scanComplete, "The recording could not be read within the scan limits.");
    video.decode(nullptr, scan, origin, picture);
    if (audio.stream) audio.decode(nullptr, scan, origin, sound);
    if (scan.interrupted()) return makeResult("unverified", tr("The analysis was cancelled or timed out."));
    const auto flashes = matchReference(picture.flashes.onsets);
    if (!flashes)
      return makeResult("unverified", tr("Could not identify all three reference flashes. Record the reference window itself and play it once within the first 30 seconds."));

    const auto gap = qRound(1000 * longestGap(picture.times, flashes->front(), flashes->back()));
    const auto stall = qRound(1000 * longestGap(picture.changes, flashes->front(), flashes->back()));
    const bool videoWarning = std::max(gap, stall) >= kWarningMs;
    QString detail = tr("Video (%1): longest timestamp gap %2 ms; longest unchanged picture %3 ms. "
                        "These observations cannot identify where a frame was lost.")
                         .arg(videoWarning ? tr("Check") : tr("Passed")).arg(gap).arg(stall);
    const auto tones = matchReference(sound.tones.onsets);
    if (!tones)
      return makeResult(videoWarning ? "warning" : "unverified",
                    detail + "\n" + tr("A/V sync: not verified. The three test tones were not found "
                                      "on the first audio track. Check that it includes desktop playback."));
    std::array<int, 3> offsets;
    for (size_t i = 0; i < offsets.size(); ++i)
      offsets[i] = qRound(1000 * ((*tones)[i] - (*flashes)[i]));
    if (std::ranges::any_of(offsets, [](int offset) { return std::abs(offset) > 1000; }))
      return makeResult(videoWarning ? "warning" : "unverified",
                        detail + "\n" + tr("A/V sync: the flash and tone sequences could not be paired confidently."));
    const auto drift = offsets.back() - offsets.front();
    const bool syncWarning = std::abs(drift) >= 100 ||
        std::ranges::any_of(offsets, [](int offset) { return std::abs(offset) >= 100; });
    detail += "\n" + tr("A/V sync: audio minus video at the three markers: %1, %2, %3 ms "
                       "(positive means audio is late). The offset changed by %4 ms over about 7 seconds.")
                        .arg(offsets[0]).arg(offsets[1]).arg(offsets[2]).arg(drift);
    return makeResult(syncWarning || videoWarning ? "warning" : "passed", detail);
  } catch (const std::exception &error) {
    return makeResult("failed", QString::fromUtf8(error.what()));
  }
}
} // namespace TrophyBackend
