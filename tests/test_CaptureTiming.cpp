/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "troubleshooters/CaptureTimingTest.h"

#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <gtest/gtest.h>

using TrophyBackend::CaptureTimingTest;

TEST(CaptureTimingTest, ReferenceHasMotionAndAlignedAudio) {
  QFile embedded(":/diagnostics/capture-timing.mp4");
  QFile reference(QStringLiteral(TIMING_REFERENCE_FILE));
  ASSERT_TRUE(embedded.open(QIODevice::ReadOnly));
  ASSERT_TRUE(reference.open(QIODevice::ReadOnly));
  EXPECT_EQ(embedded.readAll(), reference.readAll());
  const auto report = CaptureTimingTest::inspect(QStringLiteral(TIMING_REFERENCE_FILE), false);
  EXPECT_EQ(report.value("status").toString(), "passed") << qPrintable(report.value("detail").toString());
}

TEST(CaptureTimingTest, ReportsDelayedAudioAndDistinguishesMissingAudio) {
  const auto ffmpeg = QStandardPaths::findExecutable("ffmpeg");
  if (ffmpeg.isEmpty()) GTEST_SKIP() << "ffmpeg CLI not available";
  QTemporaryDir temp;
  ASSERT_TRUE(temp.isValid());
  const auto reference = QStringLiteral(TIMING_REFERENCE_FILE);
  const auto delayed = temp.filePath("delayed.mkv");
  ASSERT_EQ(QProcess::execute(ffmpeg, {"-v", "error", "-i", reference, "-itsoffset", "0.25",
                                     "-i", reference, "-map", "0:v", "-map", "1:a",
                                     "-c", "copy", delayed}), 0);
  auto report = CaptureTimingTest::inspect(delayed, false);
  const auto detail = report.value("detail").toString();
  EXPECT_EQ(report.value("status").toString(), "warning") << qPrintable(detail);
  const auto offsets = QRegularExpression("markers: (\\d+), (\\d+), (\\d+) ms").match(detail);
  ASSERT_TRUE(offsets.hasMatch()) << qPrintable(detail);
  for (int i = 1; i <= 3; ++i)
    EXPECT_NEAR(offsets.captured(i).toInt(), 250, 15);

  const auto silent = temp.filePath("silent.mkv");
  ASSERT_EQ(QProcess::execute(ffmpeg, {"-v", "error", "-i", reference, "-an",
                                     "-c", "copy", silent}), 0);
  report = CaptureTimingTest::inspect(silent, false);
  EXPECT_EQ(report.value("status").toString(), "unverified");
  EXPECT_TRUE(report.value("detail").toString().contains("first audio track"));
}

TEST(CaptureTimingTest, DetectsAFreezeEvenWithRegularVideoTimestamps) {
  const auto ffmpeg = QStandardPaths::findExecutable("ffmpeg");
  if (ffmpeg.isEmpty()) GTEST_SKIP() << "ffmpeg CLI not available";
  QTemporaryDir temp;
  ASSERT_TRUE(temp.isValid());
  const auto frozen = temp.filePath("frozen.mkv");
  ASSERT_EQ(QProcess::execute(ffmpeg, {"-v", "error", "-i", QStringLiteral(TIMING_REFERENCE_FILE),
                                     "-vf", "select='not(between(t,3,3.5))',fps=30",
                                     "-c:v", "libx264", "-c:a", "copy", frozen}), 0);
  const auto report = CaptureTimingTest::inspect(frozen, false);
  const auto detail = report.value("detail").toString();
  EXPECT_EQ(report.value("status").toString(), "warning") << qPrintable(detail);
  const auto video = QRegularExpression("timestamp gap (\\d+) ms; longest unchanged picture (\\d+) ms")
                         .match(detail);
  ASSERT_TRUE(video.hasMatch()) << qPrintable(detail);
  EXPECT_LT(video.captured(1).toInt(), 50);
  EXPECT_GT(video.captured(2).toInt(), 450);
}
