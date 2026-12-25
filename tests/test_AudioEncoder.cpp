/*
 * Trophy - Unit Tests
 * AudioEncoder: AAC/Opus init, packet production, flush, NaN safety.
 */

#include "encoding/AudioEncoder.h"
#include "encoding/CodecPacketPump.h"
#include "encoding/IEncoder.h"

#include <QCoreApplication>

#include <gtest/gtest.h>

#include <cmath>

extern "C" {
#include <libavcodec/avcodec.h>
}

using namespace TrophyBackend;

class AudioEncoderTestEnvironment : public ::testing::Environment {
public:
    void SetUp() override {
        if (!QCoreApplication::instance()) {
            static int argc = 1;
            static char arg0[] = "test";
            static char *argv[] = {arg0, nullptr};
            new QCoreApplication(argc, argv);
        }
    }
};

static auto *env = testing::AddGlobalTestEnvironment(new AudioEncoderTestEnvironment);

// Feed a sine sweep; returns total packets produced (encode + flush).
static int encodeSine(AudioEncoder &enc, int totalFrames, float freq = 440.0f) {
    const int ch = 2, rate = 48000;
    std::vector<float> buf(1024 * ch);
    EncodedPacket pkt;
    int produced = 0;
    int fed = 0;
    int batch = 0;
    while (fed < totalFrames) {
        int n = std::min(1024, totalFrames - fed);
        for (int i = 0; i < n; ++i)
            for (int c = 0; c < ch; ++c)
                buf[i * ch + c] = 0.3f * std::sin(2.0f * 3.14159265f * freq * (fed + i) / rate);
        if (enc.encodeAudio(buf.data(), n, pkt))
            ++produced;
        fed += n;
        if (++batch > 64)
            break; // safety: encoder must produce within a few frames
    }
    std::vector<EncodedPacket> flushed;
    produced += enc.flush(flushed);
    return produced;
}

TEST(AudioEncoderTest, AacInitializesAndProducesPackets) {
    if (!avcodec_find_encoder(AV_CODEC_ID_AAC))
        GTEST_SKIP() << "FFmpeg AAC encoder unavailable";

    AudioEncoder enc;
    AudioEncoderConfig cfg;
    cfg.sampleRate = 48000;
    cfg.channels = 2;
    cfg.bitrate = 128;
    cfg.codec = "aac";
    ASSERT_TRUE(enc.initialize(cfg));
    EXPECT_EQ(enc.codecId(), (int)AV_CODEC_ID_AAC);

    EXPECT_GT(encodeSine(enc, 8192), 0);
}

TEST(AudioEncoderTest, FlushEncodesAllCompleteBufferedFramesBeforeTail) {
    if (!avcodec_find_encoder(AV_CODEC_ID_AAC))
        GTEST_SKIP() << "FFmpeg AAC encoder unavailable";

    AudioEncoder enc;
    AudioEncoderConfig cfg;
    cfg.codec = "aac";
    ASSERT_TRUE(enc.initialize(cfg));

    constexpr int frameSize = 1024;
    constexpr int completeFrames = 7;
    constexpr int tailFrames = 137;
    const int inputFrames = completeFrames * frameSize + tailFrames;
    std::vector<float> samples(inputFrames * cfg.channels, 0.2f);
    EncodedPacket first;
    const bool gotFirst = enc.encodeAudio(samples.data(), inputFrames, first);
    std::vector<EncodedPacket> packets;
    if (gotFirst)
        packets.push_back(std::move(first));
    enc.flush(packets);

    int64_t encodedDurationMs = 0;
    for (const EncodedPacket &packet : packets)
        encodedDurationMs += packet.duration;
    EXPECT_GE(encodedDurationMs * cfg.sampleRate,
              static_cast<int64_t>(completeFrames) * frameSize * 1000)
        << "flush dropped complete frames left behind by a large input batch";
}

TEST(AudioEncoderTest, SustainedLargeBlocksProducePacketsWithoutWaitingForStop) {
    AudioEncoder enc;
    AudioEncoderConfig cfg;
    ASSERT_TRUE(enc.initialize(cfg));
    std::vector<float> samples(4096 * cfg.channels, 0.2f);
    size_t total = 0;
    for (int block = 0; block < 100; ++block) {
        std::vector<EncodedPacket> packets;
        ASSERT_TRUE(enc.encodeAudio(samples.data(), 4096, packets));
        total += packets.size();
        // AAC may delay the first packet, but must not retain complete input
        // frames on every callback. This bound is independent of wall time.
        EXPECT_GE(total + 2, size_t((block + 1) * 4));
    }
    std::vector<EncodedPacket> tail;
    EXPECT_GE(enc.flush(tail), 0);
    EXPECT_LE(tail.size(), 3u);
}

TEST(CodecPacketPumpTest, DrainsBackpressureThenRetriesSameInputAndAllOutput) {
    int sends = 0, receives = 0;
    std::vector<int> order;
    const int result = pumpCodecPackets(
        [&] {
            order.push_back(1);
            return ++sends == 1 ? AVERROR(EAGAIN) : 0;
        },
        [&] {
            order.push_back(2);
            return ++receives == 3 || receives == 6 ? AVERROR(EAGAIN) : 0;
        });
    EXPECT_EQ(result, 0);
    EXPECT_EQ(sends, 2);
    EXPECT_EQ(receives, 6);
    EXPECT_EQ(order, (std::vector<int>{1, 2, 2, 2, 1, 2, 2, 2}));
}

TEST(CodecPacketPumpTest, NoProgressAndCodecErrorsAreFailuresNotSuccessfulDrain) {
    EXPECT_EQ(pumpCodecPackets([] { return AVERROR(EAGAIN); }, [] { return AVERROR(EAGAIN); }),
              AVERROR_BUG);
    EXPECT_EQ(pumpCodecPackets([] { return AVERROR(EIO); }, [] { return 0; }), AVERROR(EIO));
    EXPECT_EQ(pumpCodecPackets([] { return 0; }, [] { return AVERROR(EIO); }), AVERROR(EIO));
    EXPECT_EQ(pumpCodecPackets([] { return 0; }, [] { return AVERROR_EOF; }, true), 0);
    EXPECT_EQ(pumpCodecPackets([] { return 0; }, [] { return AVERROR(EAGAIN); }, true),
              AVERROR_BUG);
}

TEST(AudioEncoderTest, OpusInitializesWhenAvailable) {
    if (!avcodec_find_encoder(AV_CODEC_ID_OPUS))
        GTEST_SKIP() << "FFmpeg Opus encoder unavailable";

    AudioEncoder enc;
    AudioEncoderConfig cfg;
    cfg.codec = "opus";
    ASSERT_TRUE(enc.initialize(cfg));
    EXPECT_GT(encodeSine(enc, 960 * 8, 220.0f), 0);
}

TEST(AudioEncoderTest, UnknownCodecFailsInit) {
    AudioEncoder enc;
    AudioEncoderConfig cfg;
    cfg.codec = "not-a-codec";
    EXPECT_FALSE(enc.initialize(cfg));
}

TEST(AudioEncoderTest, StartOffsetShiftsFirstTimestampOnce) {
    if (!avcodec_find_encoder(AV_CODEC_ID_AAC))
        GTEST_SKIP() << "FFmpeg AAC encoder unavailable";

    AudioEncoder enc;
    AudioEncoderConfig cfg;
    cfg.sampleRate = 48000;
    cfg.channels = 2;
    cfg.bitrate = 128;
    cfg.codec = "aac";
    ASSERT_TRUE(enc.initialize(cfg));

    // 4800 samples @48kHz = 100ms: a track starting 100ms after video.
    enc.setStartOffsetSamples(4800);
    enc.setStartOffsetSamples(9600); // second call ignored (one-shot)

    std::vector<float> buf(1024 * 2, 0.0f);
    EncodedPacket pkt;
    bool produced = false;
    for (int i = 0; i < 8 && !produced; ++i)
        produced = enc.encodeAudio(buf.data(), 1024, pkt);
    ASSERT_TRUE(produced);
    // 100ms shift minus AAC's inherent one-frame priming delay
    // (1024 samples ≈ 21ms): proves the offset landed on the packet.
    EXPECT_GE(pkt.pts, 79);
    EXPECT_LE(pkt.pts, 100);
}

TEST(AudioEncoderTest, ReinitializeClearsStartOffsetAndBufferedSamples) {
    if (!avcodec_find_encoder(AV_CODEC_ID_AAC))
        GTEST_SKIP() << "FFmpeg AAC encoder unavailable";

    AudioEncoder enc;
    AudioEncoderConfig cfg;
    cfg.sampleRate = 48000;
    cfg.channels = 2;
    cfg.bitrate = 128;
    cfg.codec = "aac";
    ASSERT_TRUE(enc.initialize(cfg));
    enc.setStartOffsetSamples(48000); // one second
    std::vector<float> buf(1024 * 2, 0.0f);
    EncodedPacket pkt;
    // Leave the old codec with buffered input and a one-shot offset.
    enc.encodeAudio(buf.data(), 1024, pkt);

    ASSERT_TRUE(enc.initialize(cfg));
    bool produced = false;
    for (int i = 0; i < 8 && !produced; ++i)
        produced = enc.encodeAudio(buf.data(), 1024, pkt);
    ASSERT_TRUE(produced);
    // Fresh session should start at its own origin (AAC may prime one
    // negative frame), not inherit the prior session's +1000ms offset.
    EXPECT_LT(pkt.pts, 100);
}

TEST(AudioEncoderTest, DiscontinuityPreservesBufferedTailAndNeverMovesBackwards) {
    if (!avcodec_find_encoder(AV_CODEC_ID_AAC))
        GTEST_SKIP() << "AAC unavailable";
    AudioEncoder encoder;
    AudioEncoderConfig config;
    ASSERT_TRUE(encoder.initialize(config));
    std::vector<EncodedPacket> packets;
    std::vector<float> old((7 * 1024 + 137) * config.channels, 0.1f);
    EncodedPacket packet;
    if (encoder.encodeAudio(old.data(), 7 * 1024 + 137, packet))
        packets.push_back(std::move(packet));
    ASSERT_TRUE(encoder.advanceToSamplePosition(2 * config.sampleRate, packets));
    // Old complete frames and the padded tail must keep their original origin.
    std::vector<float> fresh(1024 * config.channels, 0.2f);
    for (int i = 0; i < 5; ++i) {
        if (encoder.encodeAudio(fresh.data(), 1024, packet))
            packets.push_back(std::move(packet));
    }
    ASSERT_TRUE(encoder.advanceToSamplePosition(config.sampleRate, packets)); // Cannot rewind.
    encoder.flush(packets);
    int oldPackets = 0, resumedPackets = 0;
    int64_t last = INT64_MIN;
    for (const auto &value : packets) {
        EXPECT_GE(value.pts, last);
        last = value.pts;
        if (value.pts < 200)
            ++oldPackets;
        else {
            EXPECT_GE(value.pts, 1970);
            ++resumedPackets;
        }
    }
    EXPECT_GE(oldPackets, 7);
    EXPECT_GE(resumedPackets, 4);
    EXPECT_LT(packets.size(), 20u); // No gap-sized silence allocation/encoding.
}

TEST(AudioEncoderTest, NanInputDoesNotCrash) {
    if (!avcodec_find_encoder(AV_CODEC_ID_AAC))
        GTEST_SKIP() << "FFmpeg AAC encoder unavailable";

    AudioEncoder enc;
    AudioEncoderConfig cfg;
    ASSERT_TRUE(enc.initialize(cfg));

    std::vector<float> nanBuf(1024 * 2, std::nanf(""));
    EncodedPacket pkt;
    // Must not crash; return value only signals packet production.
    for (int i = 0; i < 4; ++i)
        enc.encodeAudio(nanBuf.data(), 1024, pkt);
    std::vector<EncodedPacket> flushed;
    enc.flush(flushed);
    SUCCEED();
}

TEST(AudioEncoderTest, PtsNonDecreasingAfterPriming) {
    if (!avcodec_find_encoder(AV_CODEC_ID_AAC))
        GTEST_SKIP() << "FFmpeg AAC encoder unavailable";

    AudioEncoder enc;
    AudioEncoderConfig cfg;
    ASSERT_TRUE(enc.initialize(cfg));

    std::vector<float> buf(1024 * 2, 0.1f);
    EncodedPacket pkt;
    // NOTE: the first packet may carry negative pts from encoder priming
    // samples; monotonicity only holds from the second packet on.
    bool haveFirst = false;
    int64_t lastPts = 0;
    int packets = 0;
    for (int i = 0; i < 12; ++i) {
        if (enc.encodeAudio(buf.data(), 1024, pkt)) {
            if (haveFirst)
                EXPECT_GE(pkt.pts, lastPts);
            haveFirst = true;
            lastPts = pkt.pts;
            ++packets;
        }
    }
    EXPECT_GT(packets, 0);
}
