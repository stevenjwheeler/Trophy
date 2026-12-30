#include "audio/AudioRoutingInfo.h"
#include "core/StorageManager.h"
#include "library/RecordingAnnotations.h"
#include "library/ShareExportEngine.h"
#include "library/ShareExporter.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}
using namespace TrophyBackend;
class ShareEnvironment : public testing::Environment {
    void SetUp() override {
        if (!QCoreApplication::instance()) {
            static int argc = 1;
            static char arg[] = "test";
            static char *argv[]{arg, nullptr};
            qputenv("QT_QPA_PLATFORM", "offscreen");
            new QGuiApplication(argc, argv);
        }
    }
};
static auto *environment = testing::AddGlobalTestEnvironment(new ShareEnvironment);

class OriginalCopyTest : public testing::Test {
protected:
    QTemporaryDir library, destination;
    QString source;
    QByteArray bytes = QByteArray(2 * 1024 * 1024, 'x') + QByteArray("\0#%original", 11);
    void SetUp() override {
        ASSERT_TRUE(library.isValid());
        ASSERT_TRUE(destination.isValid());
        source = library.filePath(QString::fromUtf8("Original #1 % café.mkv"));
        QFile file(source);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write(bytes), bytes.size());
    }
    bool wait(ShareExporter &service) {
        QElapsedTimer timer;
        timer.start();
        while ((service.busy() || service.inspecting()) && timer.elapsed() < 10000) {
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }
        return !service.busy() && !service.inspecting();
    }
    QByteArray read(const QString &path) {
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::ReadOnly));
        return file.readAll();
    }
    QStringList partials() {
        return QDir(destination.path()).entryList({"*.part"}, QDir::Files | QDir::Hidden);
    }
};
TEST_F(OriginalCopyTest, CopiesExactBytesSequentiallyWithoutOverwritingAndReleasesPins) {
    StorageManager storage(library.path());
    ShareExporter service(&storage);
    QSignalSpy settled(&service, &ShareExporter::jobSettled);
    ASSERT_TRUE(service.copyOriginals({source, source}, destination.path()));
    ASSERT_EQ(service.jobs().size(), 2);
    EXPECT_TRUE(service.jobs()[0].toMap()["copyOriginal"].toBool());
    EXPECT_FALSE(service.jobs()[1].toMap()["active"].toBool());
    EXPECT_FALSE(storage.reserveRecordings({source}));
    ASSERT_TRUE(wait(service));
    ASSERT_EQ(settled.count(), 2);
    const auto first = settled[0][2].toString(), second = settled[1][2].toString();
    ASSERT_FALSE(first.isEmpty());
    ASSERT_FALSE(second.isEmpty());
    EXPECT_NE(first, second);
    EXPECT_EQ(read(first), bytes);
    EXPECT_EQ(read(second), bytes);
    EXPECT_EQ(read(source), bytes);
    EXPECT_TRUE(settled[0][5].toBool());
    EXPECT_TRUE(settled[1][5].toBool());
    EXPECT_TRUE(partials().isEmpty());
    EXPECT_TRUE(storage.reserveRecordings({source}));
    storage.releaseRecordings({source});
}
TEST_F(OriginalCopyTest, MissingBatchInputRollsBackAndCancellingKeepsOtherJobsReserved) {
    StorageManager storage(library.path());
    ShareExporter service(&storage);
    EXPECT_FALSE(
        service.copyOriginals({source, library.filePath("missing.mkv")}, destination.path()));
    EXPECT_TRUE(service.jobs().isEmpty());
    EXPECT_TRUE(storage.reserveRecordings({source}));
    storage.releaseRecordings({source});
    EXPECT_FALSE(service.copyOriginals({source}, library.path()));
    ASSERT_TRUE(service.copyOriginals({source, source}, destination.path()));
    const auto jobs = service.jobs();
    service.cancelJob(jobs[1].toMap()["id"].toString());
    EXPECT_EQ(service.jobs().size(), 1);
    service.cancelJob(jobs[0].toMap()["id"].toString());
    EXPECT_FALSE(storage.reserveRecordings({source})); // Active worker must settle first.
    ASSERT_TRUE(wait(service));
    EXPECT_TRUE(partials().isEmpty());
    EXPECT_EQ(read(source), bytes);
    EXPECT_TRUE(storage.reserveRecordings({source}));
    storage.releaseRecordings({source});
}
TEST_F(OriginalCopyTest, CopyFailureReportsItsIdentityAndQueueContinues) {
    StorageManager storage(library.path());
    ShareExporter service(&storage);
    QSignalSpy settled(&service, &ShareExporter::jobSettled);
    const auto removed = destination.filePath("removed");
    ASSERT_TRUE(QDir().mkdir(removed));
    ASSERT_TRUE(service.copyOriginals({source}, destination.path()));
    ASSERT_TRUE(service.copyOriginals({source}, removed));
    ASSERT_TRUE(service.copyOriginals({source}, destination.path()));
    ASSERT_TRUE(QDir().rmdir(removed)); // Queued copy has not opened its destination.
    ASSERT_TRUE(wait(service));
    ASSERT_EQ(settled.count(), 3);
    EXPECT_FALSE(settled[0][2].toString().isEmpty());
    EXPECT_TRUE(settled[1][2].toString().isEmpty());
    EXPECT_FALSE(settled[1][3].toString().isEmpty());
    EXPECT_TRUE(settled[1][5].toBool());
    EXPECT_FALSE(settled[2][2].toString().isEmpty());
    EXPECT_TRUE(partials().isEmpty());
}
TEST_F(OriginalCopyTest, DestructionJoinsCopyBeforeReleasingItsSource) {
    StorageManager storage(library.path());
    {
        ShareExporter service(&storage);
        ASSERT_TRUE(service.copyOriginals({source, source}, destination.path()));
        EXPECT_FALSE(storage.reserveRecordings({source}));
    }
    EXPECT_TRUE(storage.reserveRecordings({source}));
    storage.releaseRecordings({source});
    EXPECT_TRUE(partials().isEmpty());
    EXPECT_EQ(read(source), bytes);
}
TEST_F(OriginalCopyTest, RealWriteLimitFailurePreservesDestinationAndRemovesPartial) {
    const auto existing = destination.filePath(QFileInfo(source).fileName());
    QFile file(existing);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(file.write("keep"), 4);
    file.close();
    const auto pid = fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
        struct rlimit limit {
            1024, 1024
        };
        if (setrlimit(RLIMIT_FSIZE, &limit) != 0)
            _exit(77);
        signal(SIGXFSZ, SIG_IGN);
        StorageManager storage(library.path());
        ShareExporter service(&storage);
        QSignalSpy settled(&service, &ShareExporter::jobSettled);
        const bool queued = service.copyOriginals({source}, destination.path());
        const bool done = wait(service);
        _exit(queued && done && settled.count() == 1 && settled[0][2].toString().isEmpty() &&
                      !settled[0][3].toString().isEmpty() && partials().isEmpty()
                  ? 0
                  : 1);
    }
    int status = 0;
    ASSERT_EQ(waitpid(pid, &status, 0), pid);
    ASSERT_TRUE(WIFEXITED(status));
    if (WEXITSTATUS(status) == 77)
        GTEST_SKIP() << "Cannot set child write limit";
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_EQ(read(existing), "keep");
    EXPECT_EQ(read(source), bytes);
    EXPECT_TRUE(partials().isEmpty());
}

class ShareExportTest : public testing::Test {
protected:
    QTemporaryDir directory;
    std::atomic_bool cancel{false};
    std::atomic<double> progress{0};
    QString source;
    void SetUp() override {
        ASSERT_TRUE(directory.isValid());
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty() ||
            !avcodec_find_encoder_by_name("libx264") || !avcodec_find_encoder_by_name("aac"))
            GTEST_SKIP() << "Optional ffmpeg fixture tool / software codecs unavailable";
        source = directory.filePath("Game #1 %.mkv");
        QProcess ffmpeg;
        ffmpeg.start("ffmpeg", {"-y",
                                "-v",
                                "error",
                                "-f",
                                "lavfi",
                                "-i",
                                "testsrc2=size=320x180:rate=30:duration=2",
                                "-f",
                                "lavfi",
                                "-i",
                                "sine=frequency=440:sample_rate=48000:duration=2",
                                "-itsoffset",
                                "0.4",
                                "-f",
                                "lavfi",
                                "-i",
                                "sine=frequency=880:sample_rate=48000:duration=1.6",
                                "-map",
                                "0:v",
                                "-map",
                                "1:a",
                                "-map",
                                "2:a",
                                "-c:v",
                                "mpeg4",
                                "-g",
                                "12",
                                "-c:a",
                                "pcm_s16le",
                                "-metadata",
                                "title=Game",
                                "-metadata:s:a:0",
                                "title=Game",
                                "-metadata:s:a:1",
                                "title=Voice",
                                source});
        ASSERT_TRUE(ffmpeg.waitForFinished(30000));
        ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();
    }
    ShareExportResult run(const QList<int> &tracks) {
        return ShareExportEngine::run(source, directory.path(), {tracks}, cancel, progress);
    }
    std::vector<float> audio(const QString &path) {
        QProcess ffmpeg;
        ffmpeg.start("ffmpeg", {"-v", "error", "-i", path, "-map", "0:a:0", "-f", "f32le", "-ac",
                                "2", "-ar", "48000", "-"});
        EXPECT_TRUE(ffmpeg.waitForFinished(30000));
        EXPECT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();
        const auto bytes = ffmpeg.readAllStandardOutput();
        std::vector<float> result(size_t(bytes.size()) / sizeof(float));
        std::memcpy(result.data(), bytes.constData(), result.size() * sizeof(float));
        return result;
    }
    // Largest gap between consecutive presentation timestamps and the number of
    // frames: the property that makes a player wait. Per-packet *durations* are
    // container-dependent (FFmpeg 6 writes one frame's duration, FFmpeg 9 the
    // whole gap), so they cannot express this across versions.
    QPair<double, int> ptsGap(const QString &path) {
        QProcess probe;
        probe.start("ffprobe", {"-v", "error", "-select_streams", "v:0", "-show_entries",
                                "packet=pts_time", "-of", "csv=p=0", path});
        EXPECT_TRUE(probe.waitForFinished(60000));
        const auto rows =
            QString::fromUtf8(probe.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts);
        std::vector<double> times;
        for (const auto &row : rows) {
            bool ok = false;
            const double time = row.trimmed().toDouble(&ok);
            if (ok)
                times.push_back(time);
        }
        std::sort(times.begin(), times.end());
        double longest = 0;
        for (size_t i = 1; i < times.size(); ++i)
            longest = std::max(longest, times[i] - times[i - 1]);
        return {longest, int(times.size())};
    }

    // Payload-only digest of the video packets: a re-encode would change it.
    QPair<qint64, quint64> videoDigest(const QString &path) {
        AVFormatContext *ctx = nullptr;
        if (avformat_open_input(&ctx, QFile::encodeName(path).constData(), nullptr, nullptr) < 0)
            return {-1, 0};
        avformat_find_stream_info(ctx, nullptr);
        const int v = av_find_best_stream(ctx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        AVPacket *p = av_packet_alloc();
        qint64 bytes = 0;
        quint64 hash = 1469598103934665603ULL;
        while (av_read_frame(ctx, p) >= 0) {
            if (p->stream_index == v) {
                bytes += p->size;
                for (int i = 0; i < p->size; ++i) {
                    hash ^= p->data[i];
                    hash *= 1099511628211ULL;
                }
            }
            av_packet_unref(p);
        }
        av_packet_free(&p);
        avformat_close_input(&ctx);
        return {bytes, hash};
    }
    // Payload-only digest of one stream (0-based per media type), so a copy and
    // a re-encode cannot be confused.
    QPair<qint64, quint64> digest(const QString &path, AVMediaType type, int ordinal) {
        AVFormatContext *ctx = nullptr;
        if (avformat_open_input(&ctx, QFile::encodeName(path).constData(), nullptr, nullptr) < 0)
            return {-1, 0};
        avformat_find_stream_info(ctx, nullptr);
        int streamIndex = -1, seen = 0;
        for (unsigned i = 0; i < ctx->nb_streams; ++i)
            if (ctx->streams[i]->codecpar->codec_type == type && seen++ == ordinal)
                streamIndex = int(i);
        AVPacket *p = av_packet_alloc();
        qint64 bytes = 0;
        quint64 hash = 1469598103934665603ULL;
        while (av_read_frame(ctx, p) >= 0) {
            if (p->stream_index == streamIndex) {
                bytes += p->size;
                for (int i = 0; i < p->size; ++i) {
                    hash ^= p->data[i];
                    hash *= 1099511628211ULL;
                }
            }
            av_packet_unref(p);
        }
        av_packet_free(&p);
        avformat_close_input(&ctx);
        return {bytes, hash};
    }
    // Quietest 10 ms window in [start, start+span]: a gap at a segment join
    // shows up as a near-silent window.
    double minWindowRms(const std::vector<float> &samples, double start, double span) {
        const int window = 480;
        const int begin = int(start * 48000), end = int((start + span) * 48000);
        double quietest = 1.0;
        for (int at = begin; at + window <= end && (at + window) * 2 <= int(samples.size());
             at += window / 2) {
            double sum = 0;
            for (int i = 0; i < window; ++i) {
                const double value = samples[size_t(at + i) * 2];
                sum += value * value;
            }
            quietest = std::min(quietest, std::sqrt(sum / window));
        }
        return quietest;
    }
    double tone(const std::vector<float> &samples, double frequency, double start = 0.6,
                double span = 0.4) {
        double sine = 0, cosine = 0;
        const int begin = int(start * 48000), count = int(span * 48000);
        if (samples.size() < size_t(begin + count) * 2)
            return 0;
        for (int i = 0; i < count; ++i) {
            const double phase = 2 * 3.141592653589793 * frequency * i / 48000;
            sine += samples[size_t(begin + i) * 2] * std::sin(phase);
            cosine += samples[size_t(begin + i) * 2] * std::cos(phase);
        }
        return 2 * std::hypot(sine, cosine) / count;
    }
    bool wait(ShareExporter &service) {
        QElapsedTimer timer;
        timer.start();
        while ((service.busy() || service.inspecting()) && timer.elapsed() < 30000) {
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }
        return !service.busy() && !service.inspecting();
    }
};
TEST_F(ShareExportTest, FolderUrlsPreserveSpecialCharactersAndRejectNonLocalUrls) {
    StorageManager storage(directory.path());
    ShareExporter service(&storage);
    const auto path = directory.filePath(QString::fromUtf8("Share #1 % café"));
    EXPECT_EQ(service.localFolderPath(QUrl::fromLocalFile(path)), path);
    EXPECT_TRUE(service.localFolderPath(QUrl("https://example.com/folder")).isEmpty());
    EXPECT_TRUE(service.localFolderPath(QUrl()).isEmpty());
}
TEST_F(ShareExportTest, LegacyThreeTrackNamesAreExplicitlyEstimatedAndRoutingOverridesThem) {
    const auto legacy = directory.filePath("legacy.mkv");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-y",     "-v",
                            "error",  "-i",
                            source,   "-map",
                            "0:v",    "-map",
                            "0:a:0",  "-map",
                            "0:a:1",  "-map",
                            "0:a:0",  "-c",
                            "copy",   "-metadata:s:a:0",
                            "title=", "-metadata:s:a:1",
                            "title=", "-metadata:s:a:2",
                            "title=", legacy});
    ASSERT_TRUE(ffmpeg.waitForFinished(30000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();
    auto info = ShareExportEngine::inspect(legacy, cancel);
    auto tracks = info.value("tracks").toList();
    ASSERT_EQ(tracks.size(), 3);
    EXPECT_EQ(tracks[0].toMap()["label"].toString(), "Game / System");
    EXPECT_EQ(tracks[1].toMap()["label"].toString(), "Voice");
    EXPECT_EQ(tracks[2].toMap()["label"].toString(), "Microphone");
    for (const auto &track : tracks) {
        EXPECT_TRUE(track.toMap()["inferred"].toBool());
        EXPECT_FALSE(track.toMap()["defaultExcluded"].toBool());
    }
    AudioRoutingInfo routing;
    routing.known = routing.system = routing.separate = true;
    routing.primary = 0;
    routing.voiceTrack = 1;
    routing.micTrack = 2;
    ASSERT_TRUE(RecordingAnnotations::setAudioRouting(legacy, routing.toJson()));
    tracks = ShareExportEngine::inspect(legacy, cancel).value("tracks").toList();
    ASSERT_EQ(tracks.size(), 3);
    EXPECT_EQ(tracks[0].toMap()["label"].toString(), "System");
    EXPECT_FALSE(tracks[0].toMap()["inferred"].toBool());
    EXPECT_TRUE(tracks[1].toMap()["defaultExcluded"].toBool());
}
TEST_F(ShareExportTest, InspectAndMixProducesFastStartCompatibleMp4) {
    const auto info = ShareExportEngine::inspect(source, cancel);
    ASSERT_FALSE(info.contains("error")) << info.value("error").toString().toStdString();
    ASSERT_EQ(info.value("tracks").toList().size(), 2);
    EXPECT_EQ(info.value("tracks").toList()[0].toMap()["label"].toString(), "Game");
    const auto output = run({1, 2});
    ASSERT_TRUE(output.error.isEmpty()) << output.error.toStdString();
    AVFormatContext *ctx = nullptr;
    ASSERT_GE(
        avformat_open_input(&ctx, QFile::encodeName(output.path).constData(), nullptr, nullptr), 0);
    ASSERT_GE(avformat_find_stream_info(ctx, nullptr), 0);
    ASSERT_EQ(ctx->nb_streams, 2u);
    // Stream copy: identical codec/geometry, no frame-rate retiming.
    EXPECT_EQ(ctx->streams[0]->codecpar->codec_id, AV_CODEC_ID_MPEG4);
    EXPECT_EQ(ctx->streams[0]->codecpar->width, 320);
    EXPECT_EQ(ctx->streams[0]->codecpar->height, 180);
    // This older/untagged MPEG-4 fixture has no known primaries or transfer.
    // Export must not apply recording's sRGB policy to arbitrary input files.
    EXPECT_EQ(ctx->streams[0]->codecpar->color_primaries, AVCOL_PRI_UNSPECIFIED);
    EXPECT_EQ(ctx->streams[0]->codecpar->color_trc, AVCOL_TRC_UNSPECIFIED);
    EXPECT_EQ(ctx->streams[0]->nb_frames, 60); // 2s at 30fps, copied 1:1.
    // The mix is AAC: MP3-in-MP4 is legal but Apple's players do not reliably
    // handle mp4a/MPEG-1, which would defeat a compatibility export.
    EXPECT_EQ(ctx->streams[1]->codecpar->codec_id, AV_CODEC_ID_AAC);
    EXPECT_EQ(ctx->streams[1]->codecpar->ch_layout.nb_channels, 2);
    avformat_close_input(&ctx);
    QFile file(output.path);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const auto bytes = file.readAll();
    EXPECT_GT(bytes.indexOf("mdat"), bytes.indexOf("moov"));
    // Standard iTunes-style tags. The keys/mdta form (movflags=use_metadata_tags)
    // makes ffmpeg itself warn "UDTA parsing failed retrying raw", and stricter
    // players refuse the file.
    EXPECT_GT(bytes.indexOf(QByteArrayLiteral("\xA9nam")), -1);
    EXPECT_EQ(bytes.indexOf(QByteArrayLiteral("mdta")), -1);
    const auto pcm = audio(output.path);
    EXPECT_GT(tone(pcm, 440), 0.02);
    EXPECT_GT(tone(pcm, 880), 0.02);
    EXPECT_DOUBLE_EQ(progress.load(), 1.0);
    EXPECT_TRUE(QFile::exists(source));
}
TEST_F(ShareExportTest, FriendlyCodecLabelsAndShareability) {
    const auto info = ShareExportEngine::inspect(source, cancel);
    EXPECT_EQ(info.value("videoCodec").toString(), "mpeg4");
    EXPECT_EQ(info.value("videoCodecLabel").toString(), "MPEG-4 Part 2");
    EXPECT_FALSE(info.value("shareable").toBool());
    EXPECT_TRUE(info.value("copyable").toBool());

    const QString h264 = directory.filePath("GameH264.mkv");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-y", "-v", "error", "-f", "lavfi", "-i",
                            "testsrc2=size=320x180:rate=30:duration=0.5", "-c:v", "libx264",
                            "-pix_fmt", "yuv420p", h264});
    ASSERT_TRUE(ffmpeg.waitForFinished(30000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();
    const auto h = ShareExportEngine::inspect(h264, cancel);
    EXPECT_EQ(h.value("videoCodecLabel").toString(), "H.264");
    EXPECT_TRUE(h.value("shareable").toBool());
    EXPECT_TRUE(h.value("copyable").toBool());
}

TEST_F(ShareExportTest, ConvertModeProducesH264AndAac) {
    ShareExportOptions options;
    options.audioStreams = {1, 2};
    options.mode = ShareExportOptions::Mode::Convert;
    options.maxHeight = 0;
    const auto result = ShareExportEngine::run(source, directory.path(), options, cancel, progress);
    ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();

    AVFormatContext *ctx = nullptr;
    ASSERT_GE(
        avformat_open_input(&ctx, QFile::encodeName(result.path).constData(), nullptr, nullptr), 0);
    ASSERT_GE(avformat_find_stream_info(ctx, nullptr), 0);
    ASSERT_EQ(ctx->nb_streams, 2u);
    EXPECT_EQ(ctx->streams[0]->codecpar->codec_id, AV_CODEC_ID_H264);
    EXPECT_EQ(ctx->streams[0]->codecpar->width, 320);
    EXPECT_EQ(ctx->streams[0]->codecpar->height, 180);
    EXPECT_EQ(ctx->streams[0]->codecpar->color_primaries, AVCOL_PRI_UNSPECIFIED);
    EXPECT_EQ(ctx->streams[0]->codecpar->color_trc, AVCOL_TRC_UNSPECIFIED);
    EXPECT_EQ(ctx->streams[1]->codecpar->codec_id, AV_CODEC_ID_AAC);
    EXPECT_EQ(ctx->streams[1]->codecpar->ch_layout.nb_channels, 2);
    avformat_close_input(&ctx);

    QFile file(result.path);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const auto bytes = file.readAll();
    EXPECT_GT(bytes.indexOf("mdat"), bytes.indexOf("moov")); // fast start
    const auto pcm = audio(result.path);
    EXPECT_GT(tone(pcm, 440), 0.02);
    EXPECT_GT(tone(pcm, 880), 0.02);
    EXPECT_TRUE(QFile::exists(source));
}

TEST_F(ShareExportTest, ColorCharacteristicsSurviveCopyAndConversion) {
    for (bool full709 : {false, true}) {
        const QString tagged = directory.filePath(full709 ? "full709.mkv" : "srgb601.mkv");
        const QString matrix = full709 ? "bt709" : "bt470bg";
        const QString transfer = full709 ? "bt709" : "iec61966-2-1";
        const QString range = full709 ? "pc" : "tv";
        QProcess fixture;
        fixture.start("ffmpeg",
                      {"-y",
                       "-v",
                       "error",
                       "-f",
                       "lavfi",
                       "-i",
                       "color=c=red:size=320x180:rate=30:duration=0.4",
                       "-vf",
                       "scale=in_range=tv:out_range=" + range + ":out_color_matrix=" + matrix +
                           ",setparams=range=" + range +
                           ":color_primaries=bt709:color_trc=" + transfer + ":colorspace=" + matrix,
                       "-c:v",
                       "libx264",
                       "-preset",
                       "ultrafast",
                       "-crf",
                       "10",
                       "-color_range",
                       range,
                       "-colorspace",
                       matrix,
                       "-color_primaries",
                       "bt709",
                       "-color_trc",
                       transfer,
                       tagged});
        ASSERT_TRUE(fixture.waitForFinished(30000));
        ASSERT_EQ(fixture.exitCode(), 0) << fixture.readAllStandardError().toStdString();
        const auto checkColor = [&](const QString &path) {
            AVFormatContext *input = nullptr;
            ASSERT_EQ(
                avformat_open_input(&input, QFile::encodeName(path).constData(), nullptr, nullptr),
                0);
            struct Close {
                AVFormatContext **input;
                ~Close() {
                    avformat_close_input(input);
                }
            } close{&input};
            ASSERT_GE(avformat_find_stream_info(input, nullptr), 0);
            const auto *par = input->streams[0]->codecpar;
            EXPECT_EQ(par->color_primaries, AVCOL_PRI_BT709);
            EXPECT_EQ(par->color_trc, full709 ? AVCOL_TRC_BT709 : AVCOL_TRC_IEC61966_2_1);
            EXPECT_EQ(par->color_space, full709 ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG);
            EXPECT_EQ(par->color_range, full709 ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG);
        };
        checkColor(tagged); // Verify the fixture before asserting preservation.
        QProcess decodedSource;
        decodedSource.start("ffmpeg", {"-v", "error", "-i", tagged, "-frames:v", "1", "-pix_fmt",
                                       "yuv420p", "-f", "rawvideo", "-"});
        ASSERT_TRUE(decodedSource.waitForFinished(30000));
        ASSERT_EQ(decodedSource.exitCode(), 0);
        const auto sourcePixels = decodedSource.readAllStandardOutput();
        ASSERT_EQ(sourcePixels.size(), 320 * 180 * 3 / 2);
        for (auto mode : {ShareExportOptions::Mode::Copy, ShareExportOptions::Mode::Convert}) {
            ShareExportOptions options;
            options.mode = mode;
            const auto result =
                ShareExportEngine::run(tagged, directory.path(), options, cancel, progress);
            ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
            checkColor(result.path);
            QProcess decodedOutput;
            decodedOutput.start("ffmpeg", {"-v", "error", "-i", result.path, "-frames:v", "1",
                                           "-pix_fmt", "yuv420p", "-f", "rawvideo", "-"});
            ASSERT_TRUE(decodedOutput.waitForFinished(30000));
            ASSERT_EQ(decodedOutput.exitCode(), 0);
            const auto outputPixels = decodedOutput.readAllStandardOutput();
            ASSERT_EQ(outputPixels.size(), sourcePixels.size());
            // Central solid patches avoid chroma-edge/scaler/kernel differences.
            for (const int offset :
                 {90 * 320 + 160, 320 * 180 + 45 * 160 + 80, 320 * 180 * 5 / 4 + 45 * 160 + 80})
                EXPECT_NEAR(uint8_t(outputPixels[offset]), uint8_t(sourcePixels[offset]), 4);
            if (mode == ShareExportOptions::Mode::Copy)
                EXPECT_EQ(videoDigest(tagged), videoDigest(result.path));
        }
    }
}

TEST_F(ShareExportTest, ConvertModeScalesToRequestedHeight) {
    const QString big = directory.filePath("BigSource.mkv");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-y",
                            "-v",
                            "error",
                            "-f",
                            "lavfi",
                            "-i",
                            "testsrc2=size=1440x900:rate=30:duration=1",
                            "-f",
                            "lavfi",
                            "-i",
                            "sine=frequency=440:sample_rate=48000:duration=1",
                            "-map",
                            "0:v",
                            "-map",
                            "1:a",
                            "-c:v",
                            "mpeg4",
                            "-c:a",
                            "aac",
                            "-ac",
                            "2",
                            big});
    ASSERT_TRUE(ffmpeg.waitForFinished(60000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();

    ShareExportOptions options;
    options.audioStreams = {1};
    options.mode = ShareExportOptions::Mode::Convert;
    options.maxHeight = 720;
    const auto result = ShareExportEngine::run(big, directory.path(), options, cancel, progress);
    ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
    AVFormatContext *ctx = nullptr;
    ASSERT_GE(
        avformat_open_input(&ctx, QFile::encodeName(result.path).constData(), nullptr, nullptr), 0);
    ASSERT_GE(avformat_find_stream_info(ctx, nullptr), 0);
    EXPECT_EQ(ctx->streams[0]->codecpar->height, 720);
    EXPECT_EQ(ctx->streams[0]->codecpar->width, 1152); // 1440 * 720/900, even
    avformat_close_input(&ctx);
}

TEST_F(ShareExportTest, CopiesVideoPacketsVerbatim) {
    const auto expected = videoDigest(source);
    ASSERT_GT(expected.first, 0);
    const auto result = run({});
    ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
    // Stream copy: the same payload bytes, not a re-encode of the same scene.
    EXPECT_EQ(videoDigest(result.path), expected);
    EXPECT_NE(result.path, source);
    EXPECT_TRUE(QFile::exists(source));
}

TEST_F(ShareExportTest, HiddenShareMixIsCopiedOnlyForUneditedAudio) {
    const QString tagged = directory.filePath("Premixed.mkv");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-v",
                            "error",
                            "-i",
                            source,
                            "-f",
                            "lavfi",
                            "-i",
                            "sine=frequency=660:sample_rate=48000:duration=2",
                            "-map",
                            "0:v",
                            "-map",
                            "0:a",
                            "-map",
                            "1:a",
                            "-c:v",
                            "copy",
                            "-c:a",
                            "aac",
                            "-ac",
                            "2",
                            "-metadata:s:a:2",
                            "trophy-share-mix=1",
                            tagged});
    ASSERT_TRUE(ffmpeg.waitForFinished(30000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();

    AudioRoutingInfo routing;
    routing.known = routing.game = routing.separate = routing.shareMixComplete = true;
    routing.primary = 0;
    routing.micTrack = 1;
    ASSERT_TRUE(RecordingAnnotations::setAudioRouting(tagged, routing.toJson()));
    const auto tracks = ShareExportEngine::inspect(tagged, cancel).value("tracks").toList();
    ASSERT_EQ(tracks.size(), 2);
    const auto expected = digest(tagged, AVMEDIA_TYPE_AUDIO, 2);
    ASSERT_GT(expected.first, 0);

    for (auto mode : {ShareExportOptions::Mode::Copy, ShareExportOptions::Mode::Convert}) {
        ShareExportOptions options;
        options.audioStreams = {2, 1};
        options.mode = mode;
        const auto fast =
            ShareExportEngine::run(tagged, directory.path(), options, cancel, progress);
        ASSERT_TRUE(fast.error.isEmpty()) << fast.error.toStdString();
        EXPECT_EQ(digest(fast.path, AVMEDIA_TYPE_AUDIO, 0), expected);

        options.audioGains = {0.5, 1.0};
        const auto edited =
            ShareExportEngine::run(tagged, directory.path(), options, cancel, progress);
        ASSERT_TRUE(edited.error.isEmpty()) << edited.error.toStdString();
        EXPECT_NE(digest(edited.path, AVMEDIA_TYPE_AUDIO, 0), expected);
    }

    const auto omitted = ShareExportEngine::run(tagged, directory.path(), {{1}}, cancel, progress);
    ASSERT_TRUE(omitted.error.isEmpty()) << omitted.error.toStdString();
    EXPECT_EQ(digest(omitted.path, AVMEDIA_TYPE_AUDIO, 0), digest(tagged, AVMEDIA_TYPE_AUDIO, 0));

    routing.shareMixComplete = false;
    ASSERT_TRUE(RecordingAnnotations::setAudioRouting(tagged, routing.toJson()));
    const auto fallback =
        ShareExportEngine::run(tagged, directory.path(), {{1, 2}}, cancel, progress);
    ASSERT_TRUE(fallback.error.isEmpty()) << fallback.error.toStdString();
    EXPECT_NE(digest(fallback.path, AVMEDIA_TYPE_AUDIO, 0), expected);

    const QString shortMix = directory.filePath("IncompleteTail.mkv");
    ffmpeg.start("ffmpeg", {"-v",
                            "error",
                            "-i",
                            tagged,
                            "-f",
                            "lavfi",
                            "-i",
                            "sine=frequency=660:sample_rate=48000:duration=1",
                            "-map",
                            "0:v",
                            "-map",
                            "0:a:0",
                            "-map",
                            "0:a:1",
                            "-map",
                            "1:a",
                            "-c",
                            "copy",
                            "-c:a:2",
                            "aac",
                            "-ac:a:2",
                            "2",
                            "-metadata:s:a:2",
                            "trophy-share-mix=1",
                            shortMix});
    ASSERT_TRUE(ffmpeg.waitForFinished(30000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();
    routing.shareMixComplete = true;
    ASSERT_TRUE(RecordingAnnotations::setAudioRouting(shortMix, routing.toJson()));
    const auto rebuilt =
        ShareExportEngine::run(shortMix, directory.path(), {{1, 2}}, cancel, progress);
    ASSERT_TRUE(rebuilt.error.isEmpty()) << rebuilt.error.toStdString();
    EXPECT_NE(digest(rebuilt.path, AVMEDIA_TYPE_AUDIO, 0), digest(shortMix, AVMEDIA_TYPE_AUDIO, 2));
}

TEST_F(ShareExportTest, SingleStereoTrackIsCopiedWithoutReencoding) {
    // Real recordings carry AAC; selecting exactly one stereo AAC track must
    // copy its packets verbatim instead of decoding, mixing and re-encoding.
    const QString aacSource = directory.filePath("AacCopy.mkv");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-y",
                            "-v",
                            "error",
                            "-f",
                            "lavfi",
                            "-i",
                            "testsrc2=size=320x180:rate=30:duration=1",
                            "-f",
                            "lavfi",
                            "-i",
                            "sine=frequency=440:sample_rate=48000:duration=1",
                            "-map",
                            "0:v",
                            "-map",
                            "1:a",
                            "-c:v",
                            "mpeg4",
                            "-c:a",
                            "aac",
                            "-ac",
                            "2",
                            aacSource});
    ASSERT_TRUE(ffmpeg.waitForFinished(30000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();

    const auto expected = digest(aacSource, AVMEDIA_TYPE_AUDIO, 0);
    ASSERT_GT(expected.first, 0);
    const auto result =
        ShareExportEngine::run(aacSource, directory.path(), {{1}}, cancel, progress);
    ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
    EXPECT_EQ(digest(result.path, AVMEDIA_TYPE_AUDIO, 0), expected);

    // A reduced gain cannot be expressed by copying: the track is re-encoded
    // and the mix is scaled.
    ShareExportOptions reduced;
    reduced.audioStreams = {1};
    reduced.audioGains = {0.5};
    const auto quiet =
        ShareExportEngine::run(aacSource, directory.path(), reduced, cancel, progress);
    ASSERT_TRUE(quiet.error.isEmpty()) << quiet.error.toStdString();
    EXPECT_NE(digest(quiet.path, AVMEDIA_TYPE_AUDIO, 0), expected);
    const double copiedTone = tone(audio(result.path), 440);
    const double quietTone = tone(audio(quiet.path), 440);
    EXPECT_GT(copiedTone, 0.04);
    EXPECT_NEAR(quietTone, copiedTone * 0.5, 0.02);
}

TEST_F(ShareExportTest, PerTrackGainsScaleTheMixAndZeroIsSilent) {
    ShareExportOptions full;
    full.audioStreams = {1};
    const auto fullResult =
        ShareExportEngine::run(source, directory.path(), full, cancel, progress);
    ASSERT_TRUE(fullResult.error.isEmpty()) << fullResult.error.toStdString();
    const double fullTone = tone(audio(fullResult.path), 440);

    ShareExportOptions half;
    half.audioStreams = {1};
    half.audioGains = {0.5};
    const auto halfResult =
        ShareExportEngine::run(source, directory.path(), half, cancel, progress);
    ASSERT_TRUE(halfResult.error.isEmpty()) << halfResult.error.toStdString();
    const double halfTone = tone(audio(halfResult.path), 440);
    EXPECT_GT(fullTone, 0.04);
    EXPECT_NEAR(halfTone, fullTone * 0.5, 0.015);

    ShareExportOptions silent;
    silent.audioStreams = {1};
    silent.audioGains = {0.0};
    const auto silentResult =
        ShareExportEngine::run(source, directory.path(), silent, cancel, progress);
    ASSERT_TRUE(silentResult.error.isEmpty()) << silentResult.error.toStdString();
    EXPECT_LT(tone(audio(silentResult.path), 440), 0.001);
}

TEST_F(ShareExportTest, ServiceForwardsAudioGainsToTheEngine) {
    ShareExportOptions reference;
    reference.audioStreams = {1};
    const auto full = ShareExportEngine::run(source, directory.path(), reference, cancel, progress);
    ASSERT_TRUE(full.error.isEmpty()) << full.error.toStdString();
    const double fullTone = tone(audio(full.path), 440);

    QTemporaryDir output;
    ASSERT_TRUE(output.isValid());
    StorageManager storage(directory.path());
    ShareExporter service(&storage);
    ASSERT_TRUE(service.inspect(source));
    ASSERT_TRUE(wait(service));
    ASSERT_TRUE(service.start(output.path(), {1}, 0, 0, {0.5}));
    ASSERT_TRUE(wait(service));
    ASSERT_TRUE(service.error().isEmpty()) << service.error().toStdString();
    ASSERT_FALSE(service.resultPath().isEmpty());
    EXPECT_NEAR(tone(audio(service.resultPath()), 440), fullTone * 0.5, 0.015);
    service.release();
    EXPECT_TRUE(storage.reserveRecordings({source}));
    storage.releaseRecordings({source});
}

TEST_F(ShareExportTest, TrackSelectionExcludesVoiceAndPreservesLateOffset) {
    auto game = run({1});
    ASSERT_TRUE(game.error.isEmpty()) << game.error.toStdString();
    auto pcm = audio(game.path);
    EXPECT_GT(tone(pcm, 440), 0.04);
    EXPECT_LT(tone(pcm, 880), 0.005);
    auto voice = run({2});
    ASSERT_TRUE(voice.error.isEmpty()) << voice.error.toStdString();
    pcm = audio(voice.path);
    EXPECT_LT(tone(pcm, 880, 0.05, 0.2), 0.001);
    EXPECT_GT(tone(pcm, 880), 0.04);
}
TEST_F(ShareExportTest, SilentCopyAndCollisionsPreserveExistingFiles) {
    const auto existing = directory.filePath("Game #1 %_Share.mp4");
    QFile sentinel(existing);
    ASSERT_TRUE(sentinel.open(QIODevice::WriteOnly));
    sentinel.write("keep");
    sentinel.close();
    auto result = run({});
    ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
    EXPECT_NE(result.path, existing);
    ASSERT_TRUE(sentinel.open(QIODevice::ReadOnly));
    EXPECT_EQ(sentinel.readAll(), "keep");
    AVFormatContext *ctx = nullptr;
    ASSERT_GE(
        avformat_open_input(&ctx, QFile::encodeName(result.path).constData(), nullptr, nullptr), 0);
    ASSERT_GE(avformat_find_stream_info(ctx, nullptr), 0);
    EXPECT_EQ(ctx->nb_streams, 1u);
    avformat_close_input(&ctx);
}
TEST_F(ShareExportTest, CancelAndInvalidOptionsLeaveNoPartialFiles) {
    cancel.store(true);
    auto result = run({1});
    EXPECT_TRUE(result.path.isEmpty());
    EXPECT_FALSE(result.error.isEmpty());
    cancel.store(false);
    EXPECT_FALSE(run({0}).error.isEmpty()); // Video is not an audio track.
    EXPECT_FALSE(run({1, 1}).error.isEmpty());
    EXPECT_FALSE(run({99}).error.isEmpty()); // Not an audio stream.
    EXPECT_TRUE(QDir(directory.path()).entryList({"*.part"}, QDir::Files | QDir::Hidden).isEmpty());
    EXPECT_TRUE(QFile::exists(source));
}
TEST_F(ShareExportTest, ServicePinsSourceAcrossProbeAndExportAndReleasesOnClose) {
    QTemporaryDir output;
    StorageManager storage(directory.path());
    ShareExporter service(&storage);
    ASSERT_TRUE(service.inspect(source));
    EXPECT_FALSE(storage.deleteRecording(source));
    ASSERT_TRUE(wait(service));
    ASSERT_TRUE(service.error().isEmpty()) << service.error().toStdString();
    EXPECT_FALSE(storage.reserveRecordings({source}));
    EXPECT_FALSE(service.start(directory.path(), {1, 2}));
    ASSERT_TRUE(service.start(output.path(), {1, 2}));
    EXPECT_TRUE(storage.renameRecording(source, "Other").isEmpty());
    ASSERT_TRUE(wait(service));
    EXPECT_TRUE(service.error().isEmpty()) << service.error().toStdString();
    EXPECT_FALSE(service.resultPath().isEmpty());
    EXPECT_EQ(service.resultFolder().toLocalFile(), output.path());
    service.release();
    EXPECT_TRUE(storage.reserveRecordings({source}));
    storage.releaseRecordings({source});
}

TEST_F(ShareExportTest, BatchQueuesDifferentCapturesWithIndependentAudioAndReservations) {
    const auto second = directory.filePath("Second.mkv");
    ASSERT_TRUE(QFile::copy(source, second));
    StorageManager storage(directory.path());
    ShareExporter service(&storage);
    QTemporaryDir output;
    QSignalSpy completed(&service, &ShareExporter::finished);
    ASSERT_TRUE(service.inspect(second)); // The batch form retains its last probe.
    ASSERT_TRUE(wait(service));
    ASSERT_TRUE(service.startBatch(
        output.path(), {QVariantMap{{"sourcePath", source},
                                    {"audioStreams", QVariantList{1}},
                                    {"audioGains", QVariantList{0.0}}},
                        QVariantMap{{"sourcePath", second}, {"audioStreams", QVariantList{}}}}));
    ASSERT_EQ(service.jobs().size(), 2);
    EXPECT_TRUE(service.jobs()[0].toMap()["active"].toBool());
    EXPECT_FALSE(service.jobs()[1].toMap()["active"].toBool());
    EXPECT_FALSE(storage.reserveRecordings({source}));
    EXPECT_FALSE(storage.reserveRecordings({second}));
    service.release();
    ASSERT_TRUE(wait(service));
    ASSERT_EQ(completed.size(), 2);
    for (int i = 0; i < 2; ++i) {
        AVFormatContext *ctx = nullptr;
        const auto path = completed[i][0].toString();
        ASSERT_GE(avformat_open_input(&ctx, QFile::encodeName(path).constData(), nullptr, nullptr),
                  0);
        ASSERT_GE(avformat_find_stream_info(ctx, nullptr), 0);
        EXPECT_EQ(ctx->nb_streams, i == 0 ? 2u : 1u);
        avformat_close_input(&ctx);
        // The per-capture gain travelled with the batch row.
        if (i == 0)
            EXPECT_LT(tone(audio(path), 440), 0.001);
    }
    EXPECT_TRUE(storage.reserveRecordings({source, second}));
    storage.releaseRecordings({source, second});
}
TEST_F(ShareExportTest, BatchFailureRollsBackReservationsWithoutPublishingPartialJobs) {
    StorageManager storage(directory.path());
    ShareExporter service(&storage);
    QTemporaryDir output;
    EXPECT_FALSE(service.startBatch(
        output.path(), {QVariantMap{{"sourcePath", source}, {"audioStreams", QVariantList{1}}},
                        QVariantMap{{"sourcePath", directory.filePath("missing.mkv")},
                                    {"audioStreams", QVariantList{}}}}));
    EXPECT_TRUE(service.jobs().isEmpty());
    EXPECT_TRUE(storage.reserveRecordings({source}));
    storage.releaseRecordings({source});
    EXPECT_FALSE(service.startBatch(
        directory.path(),
        {QVariantMap{{"sourcePath", source}, {"audioStreams", QVariantList{1}}}}));
    EXPECT_FALSE(service.startBatch(
        output.path(),
        {QVariantMap{{"sourcePath", source}, {"audioStreams", QVariantList{1, 1}}}}));
    EXPECT_TRUE(service.jobs().isEmpty());
}
TEST_F(ShareExportTest, RejectedBatchKeepsExistingQueueAndOtherOwnersReservations) {
    const auto second = directory.filePath("Reserved.mkv");
    ASSERT_TRUE(QFile::copy(source, second));
    StorageManager storage(directory.path());
    ShareExporter service(&storage);
    QTemporaryDir output;
    ASSERT_TRUE(service.inspect(source));
    ASSERT_TRUE(wait(service));
    ASSERT_TRUE(service.start(output.path(), {1}));
    ASSERT_TRUE(storage.reserveRecordings({second}));
    EXPECT_FALSE(service.startBatch(
        output.path(), {QVariantMap{{"sourcePath", source}, {"audioStreams", QVariantList{1}}},
                        QVariantMap{{"sourcePath", second}, {"audioStreams", QVariantList{1}}}}));
    EXPECT_EQ(service.jobs().size(), 1);
    EXPECT_TRUE(storage.recordingInUse(source));
    EXPECT_TRUE(storage.recordingInUse(second));
    service.release();
    ASSERT_TRUE(wait(service));
    EXPECT_FALSE(storage.recordingInUse(source));
    EXPECT_TRUE(storage.recordingInUse(second));
    storage.releaseRecordings({second});
}
TEST_F(ShareExportTest, QueueRunsOneAtATimeInOrderAndKeepsSharedPins) {
    QTemporaryDir output;
    StorageManager storage(directory.path());
    ShareExporter service(&storage);
    ASSERT_TRUE(service.inspect(source));
    ASSERT_TRUE(wait(service));
    QSignalSpy completed(&service, &ShareExporter::finished);
    QSignalSpy settled(&service, &ShareExporter::jobSettled);
    ASSERT_TRUE(service.start(output.path(), {1}));
    ASSERT_TRUE(service.start(output.path(), {2}));
    ASSERT_TRUE(service.start(output.path(), {}));
    auto jobs = service.jobs();
    ASSERT_EQ(jobs.size(), 3);
    EXPECT_TRUE(jobs[0].toMap()["active"].toBool());
    EXPECT_FALSE(jobs[1].toMap()["active"].toBool());
    EXPECT_FALSE(jobs[2].toMap()["active"].toBool());
    const auto secondId = jobs[1].toMap()["id"].toString();
    service.cancelJob(secondId);
    EXPECT_EQ(service.jobs().size(), 2);
    service.release(); // Closing the form must not cancel or release queued jobs.
    EXPECT_FALSE(storage.reserveRecordings({source}));
    ASSERT_TRUE(wait(service));
    ASSERT_EQ(completed.count(), 2);
    ASSERT_EQ(settled.count(), 2);
    EXPECT_EQ(settled[0][0].toString(), jobs[0].toMap()["id"].toString());
    EXPECT_EQ(settled[1][0].toString(), jobs[2].toMap()["id"].toString());
    EXPECT_EQ(settled[0][1].toString(), QFileInfo(source).canonicalFilePath());
    EXPECT_EQ(settled[0][2].toString(), completed[0][0].toString());
    EXPECT_TRUE(settled[0][3].toString().isEmpty());
    EXPECT_FALSE(settled[0][4].toBool());
    const auto first = completed[0][0].toString();
    const auto last = completed[1][0].toString();
    EXPECT_NE(first, last);
    std::atomic_bool stop{false};
    EXPECT_EQ(ShareExportEngine::inspect(first, stop)["tracks"].toList().size(), 1);
    EXPECT_TRUE(ShareExportEngine::inspect(last, stop)["tracks"].toList().isEmpty());
    EXPECT_TRUE(storage.reserveRecordings({source}));
    storage.releaseRecordings({source});
}
TEST_F(ShareExportTest, QueueContinuesAfterFailureAndActiveCancellation) {
    QTemporaryDir output;
    StorageManager storage(directory.path());
    ShareExporter service(&storage);
    ASSERT_TRUE(service.inspect(source));
    ASSERT_TRUE(wait(service));
    QSignalSpy completed(&service, &ShareExporter::finished);
    QSignalSpy failures(&service, &ShareExporter::failed);
    QSignalSpy settled(&service, &ShareExporter::jobSettled);
    ASSERT_TRUE(service.start(output.filePath("missing"), {}));
    ASSERT_TRUE(service.start(output.path(), {}));
    service.release();
    ASSERT_TRUE(wait(service));
    EXPECT_EQ(failures.count(), 1);
    EXPECT_EQ(completed.count(), 1);
    ASSERT_EQ(settled.count(), 2);
    EXPECT_TRUE(settled[0][2].toString().isEmpty());
    EXPECT_FALSE(settled[0][3].toString().isEmpty());
    ASSERT_TRUE(service.inspect(source));
    ASSERT_TRUE(wait(service));
    ASSERT_TRUE(service.start(output.path(), {1}));
    ASSERT_TRUE(service.start(output.path(), {}));
    service.cancelJob(service.jobs()[0].toMap()["id"].toString());
    service.release();
    ASSERT_TRUE(wait(service));
    EXPECT_EQ(failures.count(), 1); // Cancellation does not report a failure.
    ASSERT_EQ(settled.count(), 4);
    EXPECT_TRUE(settled[2][4].toBool());
    EXPECT_GE(completed.count(), 2);
    EXPECT_TRUE(storage.reserveRecordings({source}));
    storage.releaseRecordings({source});
}
TEST_F(ShareExportTest, QueueAllowsIndependentProbeAndJoinsBeforeReleasingOnDestruction) {
    QTemporaryDir output;
    StorageManager storage(directory.path());
    {
        ShareExporter service(&storage);
        ASSERT_TRUE(service.inspect(source));
        ASSERT_TRUE(wait(service));
        ASSERT_TRUE(service.start(output.path(), {1}));
        ASSERT_TRUE(service.start(output.path(), {2}));
        service.release();
        ASSERT_TRUE(service.inspect(source)); // Another form may inspect a pinned capture.
        EXPECT_TRUE(service.inspecting());
        EXPECT_EQ(service.jobs().size(), 2);
        EXPECT_FALSE(storage.reserveRecordings({source}));
    }
    EXPECT_TRUE(storage.reserveRecordings({source}));
    storage.releaseRecordings({source});
    EXPECT_TRUE(QDir(output.path()).entryList({"*.part"}, QDir::Files | QDir::Hidden).isEmpty());
}
TEST_F(ShareExportTest, AacResamplingPreservesLateAudioAndAudibleTail) {
    source = directory.filePath("LateAAC.mkv");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-y",
                            "-v",
                            "error",
                            "-f",
                            "lavfi",
                            "-i",
                            "testsrc2=size=320x180:rate=30:duration=2",
                            "-itsoffset",
                            "0.4",
                            "-f",
                            "lavfi",
                            "-i",
                            "sine=frequency=880:sample_rate=44100:duration=1.6",
                            "-map",
                            "0:v",
                            "-map",
                            "1:a",
                            "-c:v",
                            "mpeg4",
                            "-c:a",
                            "aac",
                            source});
    ASSERT_TRUE(ffmpeg.waitForFinished(30000));
    ASSERT_EQ(ffmpeg.exitCode(), 0);
    const auto result = run({1});
    ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
    const auto pcm = audio(result.path);
    EXPECT_LT(tone(pcm, 880, 0.05, 0.2), 0.001);
    EXPECT_GT(tone(pcm, 880), 0.04);
    EXPECT_GT(tone(pcm, 880, 1.6, 0.2), 0.04);
}

TEST_F(ShareExportTest, MutingAnotherTrackDoesNotChangeRemainingTrackGain) {
    for (auto mode : {ShareExportOptions::Mode::Copy, ShareExportOptions::Mode::Convert}) {
        ShareExportOptions options;
        options.mode = mode;
        options.audioStreams = {1};
        const auto single =
            ShareExportEngine::run(source, directory.path(), options, cancel, progress);
        ASSERT_TRUE(single.error.isEmpty()) << single.error.toStdString();
        const double reference = tone(audio(single.path), 440);
        ASSERT_GT(reference, 0.04);
        options.audioStreams = {1, 2};
        options.audioGains = {1.0, 0.01};
        const auto mixed =
            ShareExportEngine::run(source, directory.path(), options, cancel, progress);
        ASSERT_TRUE(mixed.error.isEmpty()) << mixed.error.toStdString();
        EXPECT_NEAR(tone(audio(mixed.path), 440), reference, reference * 0.08);
    }
}

TEST_F(ShareExportTest, ConversionRejectsDuplicateAudioStreams) {
    ShareExportOptions options;
    options.mode = ShareExportOptions::Mode::Convert;
    options.audioStreams = {1, 1};
    const auto result = ShareExportEngine::run(source, directory.path(), options, cancel, progress);
    EXPECT_TRUE(result.path.isEmpty());
    EXPECT_TRUE(result.error.contains("audio selection")) << result.error.toStdString();
}

TEST_F(ShareExportTest, ShortResampledAudioSurvivesEntirelyBufferedFilterTail) {
    const auto tiny = directory.filePath("tiny-audio.mkv");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-y",
                            "-v",
                            "error",
                            "-f",
                            "lavfi",
                            "-i",
                            "color=size=64x64:rate=10:duration=2",
                            "-f",
                            "lavfi",
                            "-i",
                            "aevalsrc=0.5:s=44100,atrim=end_sample=32",
                            "-map",
                            "0:v",
                            "-map",
                            "1:a",
                            "-c:v",
                            "mpeg4",
                            "-c:a",
                            "pcm_s16le",
                            tiny});
    ASSERT_TRUE(ffmpeg.waitForFinished(30000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();
    for (auto mode : {ShareExportOptions::Mode::Copy, ShareExportOptions::Mode::Convert}) {
        ShareExportOptions options;
        options.mode = mode;
        options.audioStreams = {1};
        const auto result =
            ShareExportEngine::run(tiny, directory.path(), options, cancel, progress);
        ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
        const auto pcm = audio(result.path);
        double energy = 0;
        // Widen before squaring: a float product would round (and could overflow)
        // before the sum, which CodeQL rightly flags as a precision hazard.
        for (float sample : pcm) {
            const double value = sample;
            energy += value * value;
        }
        EXPECT_GT(energy, 0.5) << "resampler-buffered audio vanished at EOF";
    }
}

TEST_F(ShareExportTest, LongVideoGapStreamsAudioOnDemandWithoutLosingContent) {
    const auto gapped = directory.filePath("audio-ahead.mkv");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-y",
                            "-v",
                            "error",
                            "-f",
                            "lavfi",
                            "-i",
                            "color=size=64x64:rate=10:duration=0.2",
                            "-f",
                            "lavfi",
                            "-i",
                            "sine=sample_rate=48000:duration=40",
                            "-map",
                            "0:v",
                            "-map",
                            "1:a",
                            "-map",
                            "1:a",
                            "-map",
                            "1:a",
                            "-vf",
                            "setpts=N*100/TB",
                            "-fps_mode",
                            "passthrough",
                            "-c:v",
                            "mpeg4",
                            "-c:a",
                            "pcm_s16le",
                            gapped});
    ASSERT_TRUE(ffmpeg.waitForFinished(30000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();
    for (auto mode : {ShareExportOptions::Mode::Copy, ShareExportOptions::Mode::Convert}) {
        ShareExportOptions options;
        options.mode = mode;
        options.audioStreams = {1, 2, 3};
        const auto result =
            ShareExportEngine::run(gapped, directory.path(), options, cancel, progress);
        ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
        const auto pcm = audio(result.path);
        // Three 40-second streams formerly exceeded the 32 MiB queue while the
        // video cursor waited for its next frame at 100 seconds. They must now
        // export all the way through, retaining their summed gain and timing.
        EXPECT_GT(tone(pcm, 440, 0.5, 0.2), 0.20);
        EXPECT_GT(tone(pcm, 440, 20.0, 0.2), 0.20);
        EXPECT_GT(tone(pcm, 440, 39.5, 0.2), 0.20);
        EXPECT_LT(tone(pcm, 440, 41.0, 0.2), 0.001);
        EXPECT_TRUE(
            QDir(directory.path()).entryList({"*.part"}, QDir::Files | QDir::Hidden).isEmpty());
        EXPECT_TRUE(QFile::exists(gapped));
    }
}

TEST_F(ShareExportTest, CopyAudioTailUsesLastPacketDurationNotAverageFrameRate) {
    const auto variable = directory.filePath("variable-duration.mov");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-y",
                            "-v",
                            "error",
                            "-f",
                            "lavfi",
                            "-i",
                            "testsrc2=size=64x64:rate=10:duration=0.3",
                            "-f",
                            "lavfi",
                            "-i",
                            "sine=sample_rate=48000:duration=0.1",
                            "-map",
                            "0:v",
                            "-map",
                            "1:a",
                            "-vf",
                            "setpts='if(eq(N,2),9,N)/(10*TB)'",
                            "-fps_mode",
                            "passthrough",
                            "-c:v",
                            "mpeg4",
                            "-c:a",
                            "pcm_s16le",
                            variable});
    ASSERT_TRUE(ffmpeg.waitForFinished(30000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();
    const auto result = ShareExportEngine::run(variable, directory.path(), {{1}}, cancel, progress);
    ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
    AVFormatContext *ctx = nullptr;
    ASSERT_GE(
        avformat_open_input(&ctx, QFile::encodeName(result.path).constData(), nullptr, nullptr), 0);
    ASSERT_GE(avformat_find_stream_info(ctx, nullptr), 0);
    const int index = av_find_best_stream(ctx, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    ASSERT_GE(index, 0);
    const auto *stream = ctx->streams[index];
    EXPECT_NEAR(stream->duration * av_q2d(stream->time_base), 1.0, 0.05);
    avformat_close_input(&ctx);
}

TEST_F(ShareExportTest, DemandAudioPreservesGapsLateTracksAndTailBeyondVideoEof) {
    const auto late = directory.filePath("late-long-audio.mkv");
    QProcess ffmpeg;
    ffmpeg.start(
        "ffmpeg",
        {"-y",
         "-v",
         "error",
         "-f",
         "lavfi",
         "-i",
         "testsrc2=size=64x64:rate=30:duration=0.3",
         "-f",
         "lavfi",
         "-i",
         "sine=frequency=440:sample_rate=44100:duration=3,aselect='not(between(t,0.8,1.8))'",
         "-itsoffset",
         "1.2",
         "-f",
         "lavfi",
         "-i",
         "sine=frequency=880:sample_rate=32000:duration=1.8",
         "-map",
         "0:v",
         "-map",
         "1:a",
         "-map",
         "2:a",
         "-c:v",
         "mpeg4",
         "-c:a",
         "pcm_s16le",
         late});
    ASSERT_TRUE(ffmpeg.waitForFinished(30000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();
    for (auto mode : {ShareExportOptions::Mode::Copy, ShareExportOptions::Mode::Convert}) {
        ShareExportOptions options;
        options.mode = mode;
        options.audioStreams = {2, 1}; // Cursor/stream order must not change gains.
        options.audioGains = {0.25, 0.75};
        const auto result =
            ShareExportEngine::run(late, directory.path(), options, cancel, progress);
        ASSERT_TRUE(result.error.isEmpty()) << result.error.toStdString();
        const auto pcm = audio(result.path);
        EXPECT_NEAR(double(pcm.size()) / (48000 * 2), 3.0, 0.05);
        EXPECT_GT(tone(pcm, 440, 0.5, 0.2), 0.04);
        EXPECT_LT(tone(pcm, 880, 0.5, 0.2), 0.001);
        EXPECT_LT(tone(pcm, 440, 1.3, 0.2), 0.001);
        EXPECT_GT(tone(pcm, 880, 1.3, 0.2), 0.015);
        EXPECT_GT(tone(pcm, 440, 2.5, 0.2), 0.04);
        EXPECT_GT(tone(pcm, 880, 2.5, 0.2), 0.015);
    }
}

TEST_F(ShareExportTest, CancelDuringStillFrameExpansionStopsAndRemovesPartial) {
    // Start a fresh process, rather than forking an initialized GPU runtime.
    // The parent bounds a regression that would otherwise encode for hours.
    if (!qEnvironmentVariableIsSet("TROPHY_TEST_EXPORT_CANCEL_CHILD")) {
        QProcess child;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("TROPHY_TEST_EXPORT_CANCEL_CHILD", "1");
        child.setProcessEnvironment(env);
        child.setProcessChannelMode(QProcess::MergedChannels);
        child.start(QCoreApplication::applicationFilePath(),
                    {"--gtest_filter=ShareExportTest."
                     "CancelDuringStillFrameExpansionStopsAndRemovesPartial"});
        ASSERT_TRUE(child.waitForStarted());
        if (!child.waitForFinished(10000)) {
            child.kill();
            child.waitForFinished();
            FAIL() << "export kept expanding still frames after cancellation";
        }
        ASSERT_EQ(child.exitStatus(), QProcess::NormalExit) << child.readAll().toStdString();
        EXPECT_EQ(child.exitCode(), 0) << child.readAll().toStdString();
        return;
    }
    const auto gapped = directory.filePath("cancel-gap.mkv");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg",
                 {"-y", "-v", "error", "-f", "lavfi", "-i",
                  "testsrc2=size=64x64:rate=30:duration=0.066", "-vf", "setpts=N*36000/TB",
                  "-fps_mode", "passthrough", "-c:v", "mpeg4", gapped});
    ASSERT_TRUE(ffmpeg.waitForFinished(30000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();
    std::atomic_bool expanding{false};
    // The two tiny source frames cannot write 32 KiB on their own. Waiting
    // for output proves cancellation happened inside the repeat loop, not
    // before encoder initialization or demux.
    std::thread stop([&] {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 5000) {
            const auto files =
                QDir(directory.path()).entryInfoList({"*.part"}, QDir::Files | QDir::Hidden);
            for (const auto &file : files) {
                if (file.size() >= 32768) {
                    expanding = true;
                    cancel = true;
                    return;
                }
            }
            QThread::msleep(1);
        }
        cancel = true;
    });
    ShareExportOptions options;
    options.mode = ShareExportOptions::Mode::Convert;
    const auto result = ShareExportEngine::run(gapped, directory.path(), options, cancel, progress);
    stop.join();
    EXPECT_TRUE(expanding);
    EXPECT_TRUE(result.path.isEmpty());
    EXPECT_TRUE(result.error.contains("cancel", Qt::CaseInsensitive)) << result.error.toStdString();
    EXPECT_TRUE(QDir(directory.path()).entryList({"*.part"}, QDir::Files | QDir::Hidden).isEmpty());
}

TEST_F(ShareExportTest, RealOutputWriteLimitFailureLeavesNoPartialOrDeletedSource) {
    const auto pid = fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
        struct rlimit limit {
            1024, 1024
        };
        if (setrlimit(RLIMIT_FSIZE, &limit) != 0)
            _exit(77);
        signal(SIGXFSZ, SIG_IGN);
        const auto result = run({1, 2});
        _exit(result.path.isEmpty() && !result.error.isEmpty() ? 0 : 1);
    }
    int status = 0;
    ASSERT_EQ(waitpid(pid, &status, 0), pid);
    ASSERT_TRUE(WIFEXITED(status));
    if (WEXITSTATUS(status) == 77)
        GTEST_SKIP() << "Cannot install child-only file size limit";
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_TRUE(QFile::exists(source));
    EXPECT_TRUE(QDir(directory.path()).entryList({"*.part"}, QDir::Files | QDir::Hidden).isEmpty());
}

TEST_F(ShareExportTest, CancellingBackgroundExportRetainsPinsUntilSettlement) {
    QTemporaryDir output;
    StorageManager storage(directory.path());
    ShareExporter service(&storage);
    QSignalSpy failures(&service, &ShareExporter::failed);
    ASSERT_TRUE(service.inspect(source));
    ASSERT_TRUE(wait(service));
    ASSERT_TRUE(service.start(output.path(), {1, 2}));
    service.cancel();
    service.release();
    EXPECT_FALSE(storage.reserveRecordings({source}));
    ASSERT_TRUE(wait(service));
    EXPECT_TRUE(QFile::exists(source));
    EXPECT_TRUE(storage.reserveRecordings({source}));
    storage.releaseRecordings({source});
    EXPECT_TRUE(QDir(output.path()).entryList({"*.part"}, QDir::Files | QDir::Hidden).isEmpty());
    EXPECT_TRUE(failures.isEmpty());
}

TEST_F(ShareExportTest, BackgroundFailureReportsOnceAndReleasesSource) {
    QTemporaryDir output;
    StorageManager storage(directory.path());
    ShareExporter service(&storage);
    ASSERT_TRUE(service.inspect(source));
    ASSERT_TRUE(wait(service));
    QSignalSpy failures(&service, &ShareExporter::failed);
    ASSERT_TRUE(service.start(output.filePath("missing-directory"), {1}));
    ASSERT_TRUE(wait(service));
    EXPECT_EQ(failures.count(), 1);
    EXPECT_FALSE(service.error().isEmpty());
    EXPECT_TRUE(service.resultPath().isEmpty());
    EXPECT_TRUE(QFile::exists(source));
    EXPECT_TRUE(storage.reserveRecordings({source}));
    storage.releaseRecordings({source});
}

// MP4 carries HEVC as 'hev1' or 'hvc1'. Apple's players accept only 'hvc1',
// so a copied HEVC recording must be tagged hvc1 or the export is unusable on
// Safari, QuickTime and iOS.
TEST_F(ShareExportTest, CopiedHevcIsTaggedHvc1ForApplePlayers) {
    if (!avcodec_find_encoder_by_name("libx265"))
        GTEST_SKIP() << "libx265 unavailable";
    const QString hevc = directory.filePath("hevc-source.mkv");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-y", "-v", "error", "-f", "lavfi", "-i",
                            "testsrc2=size=320x180:rate=30:duration=1", "-c:v", "libx265",
                            "-x265-params", "log-level=error", hevc});
    ASSERT_TRUE(ffmpeg.waitForFinished(60000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();

    const auto info = ShareExportEngine::inspect(hevc, cancel);
    ASSERT_FALSE(info.contains("error")) << info.value("error").toString().toStdString();
    EXPECT_EQ(info.value("videoCodecLabel").toString(), "HEVC (H.265)");
    EXPECT_FALSE(info.value("shareable").toBool()); // copy is not universally playable
    EXPECT_TRUE(info.value("copyable").toBool());   // but MP4 can carry it

    const auto output = ShareExportEngine::run(hevc, directory.path(),
                                               {
                                                   {},
                                               },
                                               cancel, progress);
    ASSERT_TRUE(output.error.isEmpty()) << output.error.toStdString();
    QFile file(output.path);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const auto bytes = file.readAll();
    file.close();
    // 'hvc1' appears in the sample description; 'hev1' must not.
    EXPECT_GT(bytes.indexOf(QByteArrayLiteral("hvc1")), 0);
    EXPECT_EQ(bytes.indexOf(QByteArrayLiteral("hev1")), -1);
}

// A still stretch in the recording (a loading screen produces no frames) is
// copied as one long sample rather than filled: repeating a keyframe over a
// gap breaks every prediction that follows it, which corrupts playback.
TEST_F(ShareExportTest, StillStretchIsCopiedThroughUnchanged) {
    const QString gapped = directory.filePath("gapped.mkv");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-y", "-v", "error", "-i", source, "-map", "0", "-vf",
                            "select='not(between(t,0.5,1.5))'", "-fps_mode", "passthrough", "-c:v",
                            "libx264", "-g", "12", "-c:a", "copy", gapped});
    ASSERT_TRUE(ffmpeg.waitForFinished(60000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();

    const auto output = ShareExportEngine::run(gapped, directory.path(), {{1}}, cancel, progress);
    ASSERT_TRUE(output.error.isEmpty()) << output.error.toStdString();

    const auto [longest, frames] = ptsGap(output.path);
    // The hole is still there, and nothing was inserted to fill it.
    EXPECT_GT(longest, 0.5);
    EXPECT_LT(frames, 45); // roughly the source's own frames
}

// Conversion re-encodes, so it can fill a still stretch honestly: the repeated
// frames are near-empty P-frames, no sample spans the hole, and nothing
// downstream is corrupted (unlike repeating a keyframe in a remux).
TEST_F(ShareExportTest, ConversionFillsAStretchLeftByAStillScreen) {
    const QString gapped = directory.filePath("gapped-convert.mkv");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-y", "-v", "error", "-i", source, "-map", "0", "-vf",
                            "select='not(between(t,0.5,1.5))'", "-fps_mode", "passthrough", "-c:v",
                            "libx264", "-g", "12", "-c:a", "copy", gapped});
    ASSERT_TRUE(ffmpeg.waitForFinished(60000));
    ASSERT_EQ(ffmpeg.exitCode(), 0) << ffmpeg.readAllStandardError().toStdString();

    ShareExportOptions options;
    options.audioStreams = {1};
    options.mode = ShareExportOptions::Mode::Convert;
    const auto output = ShareExportEngine::run(gapped, directory.path(), options, cancel, progress);
    ASSERT_TRUE(output.error.isEmpty()) << output.error.toStdString();

    const auto [longest, frames] = ptsGap(output.path);
    EXPECT_LT(longest, 0.2) << "the timeline still has a hole";
    // ~2 s at 30 fps, so the hole is filled rather than skipped.
    EXPECT_GE(frames, 50);
}
