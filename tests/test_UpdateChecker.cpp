/*
 * Trophy - Unit Tests
 * UpdateChecker: release tags, asset selection and simulated updates.
 */

#include "core/UpdateChecker.h"

#include <QColor>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSysInfo>

#include <gtest/gtest.h>

using namespace TrophyBackend;

namespace TrophyBackend {
class UpdateCheckerTestPeer {
public:
    static void release(UpdateChecker &checker, const QJsonArray &assets) {
        checker.processRelease({{"tag_name", "v2.3.4"},
                                {"html_url", "https://example.com/releases/v2.3.4"},
                                {"assets", assets}});
    }
};
} // namespace TrophyBackend

static QJsonObject releaseAsset(const QString &name) {
    return {{"name", name},
            {"browser_download_url", "https://example.com/releases/" + name},
            {"digest", "sha256:fixture"}};
}

class UpdateCheckerTestEnvironment : public ::testing::Environment {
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

static auto *env = testing::AddGlobalTestEnvironment(new UpdateCheckerTestEnvironment);

TEST(UpdateCheckerTest, ParsesReleaseTags) {
    int major = 0, minor = 0, patch = 0;
    EXPECT_TRUE(UpdateChecker::parseVersion("v0.9.0", &major, &minor, &patch));
    EXPECT_EQ(major, 0);
    EXPECT_EQ(minor, 9);
    EXPECT_EQ(patch, 0);

    // The "v" prefix is optional.
    EXPECT_TRUE(UpdateChecker::parseVersion("1.2.3", &major, &minor, &patch));
    EXPECT_EQ(major, 1);
    EXPECT_EQ(minor, 2);
    EXPECT_EQ(patch, 3);
}

TEST(UpdateCheckerTest, RejectsNonReleaseShapes) {
    int major = 0, minor = 0, patch = 0;
    // Branch stamps: "<base>-<branch>-<sha>" must never compare
    // against a release tag, or a dev build would read as
    // perpetually behind.
    EXPECT_FALSE(UpdateChecker::parseVersion("0.9.0-dev-abc1234", &major, &minor, &patch));
    EXPECT_FALSE(UpdateChecker::parseVersion("main-abc1234", &major, &minor, &patch));
    EXPECT_FALSE(UpdateChecker::parseVersion("", &major, &minor, &patch));
    EXPECT_FALSE(UpdateChecker::parseVersion("0.9", &major, &minor, &patch));
    EXPECT_FALSE(UpdateChecker::parseVersion("0.9.0.1", &major, &minor, &patch));
    EXPECT_FALSE(UpdateChecker::parseVersion("not-a-version", &major, &minor, &patch));
    // Prerelease suffixes are not plain release tags.
    EXPECT_FALSE(UpdateChecker::parseVersion("v0.10.0-rc1", &major, &minor, &patch));
}

TEST(UpdateCheckerTest, FormatsReleaseNotesForTheDialog) {
    UpdateChecker checker;
    const QString html = checker.formatReleaseNotes(
        QStringLiteral("## What's Changed\n\n- **Fixed** the thing"),
        QColor(QStringLiteral("#e94560")), QColor(QStringLiteral("#090909")));
    EXPECT_TRUE(html.contains(QStringLiteral("<h2")));
    EXPECT_TRUE(html.contains(QStringLiteral("<b>Fixed</b>")));
}

TEST(UpdateCheckerTest, CompareVersions) {
    // Newer
    EXPECT_EQ(UpdateChecker::compareVersions(1, 0, 0, 0, 9, 0), 1);
    EXPECT_EQ(UpdateChecker::compareVersions(0, 10, 0, 0, 9, 0), 1);
    EXPECT_EQ(UpdateChecker::compareVersions(0, 9, 1, 0, 9, 0), 1);
    // Older
    EXPECT_EQ(UpdateChecker::compareVersions(0, 8, 0, 0, 9, 0), -1);
    EXPECT_EQ(UpdateChecker::compareVersions(0, 9, 0, 1, 0, 0), -1);
    // Equal
    EXPECT_EQ(UpdateChecker::compareVersions(0, 9, 0, 0, 9, 0), 0);
    // Leading zeros / large components
    EXPECT_EQ(UpdateChecker::compareVersions(1, 0, 0, 0, 9, 0), 1);
    EXPECT_EQ(UpdateChecker::compareVersions(0, 0, 0, 0, 0, 0), 0);
}

TEST(UpdateCheckerTest, EmptyVersionFinishesWithoutNetwork) {
    // No current version (fresh state): checkNow must settle immediately
    // with "nothing newer" and never touch the network — in a sandbox
    // without --share=network the request would only burn the 15s abort
    // timeout. Default-constructed QNAM performs no I/O by itself.
    UpdateChecker checker;
    checker.setCurrentVersion(QString());
    QSignalSpy spy(&checker, &UpdateChecker::checkFinished);
    checker.checkNow();
    ASSERT_EQ(spy.count(), 1);
    EXPECT_FALSE(spy.last()[0].toBool());
    EXPECT_TRUE(spy.last()[1].toString().isEmpty());
    EXPECT_TRUE(spy.last()[2].toString().isEmpty());
}

TEST(UpdateCheckerTest, ArchReleaseUsesTheMatchingNativePackageAndClearsMissingAssets) {
    if (QSysInfo::buildCpuArchitecture() != QStringLiteral("x86_64"))
        GTEST_SKIP() << "The published Arch package targets x86_64";
    UpdateChecker checker;
    checker.setCurrentVersion("1.2.3");
    checker.setInstallKind(InstallKind::ArchPackage);
    checker.setArchPackageName("trophy-recorder");
    QSignalSpy checks(&checker, &UpdateChecker::checkFinished);
    QSignalSpy details(&checker, &UpdateChecker::detailsReady);
    QJsonArray assets{releaseAsset("Trophy-2.3.4-x86_64.AppImage"),
                      releaseAsset("Trophy-2.3.4-x86_64.rpm"),
                      releaseAsset("Trophy-2.3.4-aarch64.pkg.tar.zst"),
                      releaseAsset("Trophy-2.3.3-x86_64.pkg.tar.zst"),
                      releaseAsset("Trophy-2.3.4-debug-x86_64.pkg.tar.zst")};
    const QString name = "Trophy-2.3.4-x86_64.pkg.tar.zst";
    auto compatible = assets;
    compatible.append(QJsonObject{{"name", name}});
    compatible.append(releaseAsset(name));
    UpdateCheckerTestPeer::release(checker, compatible);
    ASSERT_EQ(details.count(), 1);
    EXPECT_EQ(details.last()[0].toString(), "https://example.com/releases/" + name);
    EXPECT_EQ(details.last()[1].toString(), name);
    EXPECT_EQ(details.last()[2].toString(), "sha256:fixture");
    EXPECT_EQ(checker.archUpdateCommand(name), "sudo pacman -U ./" + name);
    EXPECT_TRUE(checker.archUpdateCommand("Trophy-2.3.4-x86_64.AppImage").isEmpty());

    UpdateCheckerTestPeer::release(checker, assets);
    ASSERT_EQ(checks.count(), 2);
    EXPECT_TRUE(checks.last()[0].toBool());
    EXPECT_EQ(checks.last()[2].toString(), "https://example.com/releases/v2.3.4");
    ASSERT_EQ(details.count(), 2);
    for (const auto &field : details.last())
        EXPECT_TRUE(field.toString().isEmpty());
    EXPECT_TRUE(checker.archUpdateCommand(name).isEmpty());
}

TEST(UpdateCheckerTest, ArchBinaryVariantLeavesUpdatingToPackageManagement) {
    UpdateChecker checker;
    checker.setCurrentVersion("1.2.3");
    checker.setInstallKind(InstallKind::ArchPackage);
    checker.setArchPackageName("trophy-recorder-bin");
    QSignalSpy details(&checker, &UpdateChecker::detailsReady);
    UpdateCheckerTestPeer::release(checker, {releaseAsset("Trophy-2.3.4-x86_64.pkg.tar.zst")});
    checker.setForceFakeUpdate(true);
    checker.checkNow();
    ASSERT_EQ(details.count(), 2);
    for (const auto &result : details)
        for (const auto &field : result)
            EXPECT_TRUE(field.toString().isEmpty());
}

TEST(UpdateCheckerTest, RealAndSimulatedAssetsRespectTheInstalledFormat) {
    const std::pair<InstallKind, QString> formats[]{
        {InstallKind::AppImage, "Trophy-2.3.4-x86_64.AppImage"},
        {InstallKind::DebianPackage, "Trophy-2.3.4-amd64.deb"},
        {InstallKind::RpmPackage, "Trophy-2.3.4-x86_64.rpm"},
        {InstallKind::PortablePrefix, "Trophy-2.3.4.tar.xz"},
        {InstallKind::ArchPackage, "Trophy-2.3.4-x86_64.pkg.tar.zst"},
    };
    QJsonArray assets;
    for (const auto &[kind, name] : formats)
        assets.append(releaseAsset(name));
    for (const auto &[kind, name] : formats) {
        if (kind == InstallKind::ArchPackage &&
            QSysInfo::buildCpuArchitecture() != QStringLiteral("x86_64"))
            continue;
        UpdateChecker checker;
        checker.setCurrentVersion("1.2.3");
        checker.setInstallKind(kind);
        UpdateCheckerTestPeer::release(checker, assets);
        EXPECT_EQ(checker.latestAssetFileName(), name);
        checker.setForceFakeUpdate(true);
        checker.setFakeUpdateVersion("2.3.4");
        QSignalSpy checks(&checker, &UpdateChecker::checkFinished);
        checker.checkNow();
        EXPECT_EQ(checker.latestAssetFileName(), name);
        ASSERT_EQ(checks.count(), 1);
        EXPECT_TRUE(checks.last()[2].toString().isEmpty());
    }
}
