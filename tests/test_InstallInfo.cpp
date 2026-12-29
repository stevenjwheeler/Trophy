#include "core/InstallInfo.h"

#include <QCoreApplication>
#include <QFile>
#include <QScopeGuard>
#include <QTemporaryDir>

#include <gtest/gtest.h>

using namespace TrophyBackend;

class InstallInfoTestEnvironment : public ::testing::Environment {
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
static auto *env = testing::AddGlobalTestEnvironment(new InstallInfoTestEnvironment);

TEST(InstallInfoTest, DetectsPacmanOwnershipForEitherArchVariant) {
    QTemporaryDir tools;
    ASSERT_TRUE(tools.isValid());
    const QByteArray oldPath = qgetenv("PATH");
    const QByteArray oldOverride = qgetenv("TROPHY_FAKE_INSTALL_KIND");
    const auto restoreEnvironment = qScopeGuard([&] {
        oldPath.isNull() ? qunsetenv("PATH") : qputenv("PATH", oldPath);
        oldOverride.isNull() ? qunsetenv("TROPHY_FAKE_INSTALL_KIND")
                             : qputenv("TROPHY_FAKE_INSTALL_KIND", oldOverride);
    });
    qunsetenv("TROPHY_FAKE_INSTALL_KIND");
    qputenv("PATH", tools.path().toLocal8Bit());
    QFile pacman(tools.filePath("pacman"));
    for (const QByteArray &name :
         {QByteArray("trophy-recorder"), QByteArray("trophy-recorder-bin")}) {
        ASSERT_TRUE(pacman.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const QByteArray script = "#!/bin/sh\n"
                                  "[ \"$1\" = -Qqo ] && [ \"$#\" = 2 ] && [ -x \"$2\" ] || exit 1\n"
                                  "printf '%s\\n' '" +
                                  name + "'\n";
        ASSERT_EQ(pacman.write(script), script.size());
        ASSERT_TRUE(pacman.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                          QFileDevice::ExeOwner));
        pacman.close();
        QString packageName;
        EXPECT_EQ(InstallInfo::detect(&packageName), InstallKind::ArchPackage);
        EXPECT_EQ(packageName, QString::fromUtf8(name));
    }
}

TEST(InstallInfoTest, NamesAndCommands) {
    EXPECT_EQ(InstallInfo::name(InstallKind::AppImage), "AppImage");
    EXPECT_EQ(InstallInfo::name(InstallKind::DebianPackage), "Debian package");
    EXPECT_EQ(InstallInfo::name(InstallKind::RpmPackage), "RPM package");
    EXPECT_EQ(InstallInfo::name(InstallKind::ArchPackage), "Arch package");
    EXPECT_EQ(InstallInfo::name(InstallKind::PortablePrefix), "Portable install");
    EXPECT_EQ(InstallInfo::name(InstallKind::Unknown), "Unknown");

    EXPECT_EQ(InstallInfo::manualCommand(InstallKind::DebianPackage, "Trophy-1.0.0-amd64.deb"),
              "sudo apt install ./Trophy-1.0.0-amd64.deb");
    EXPECT_EQ(InstallInfo::manualCommand(InstallKind::RpmPackage, "Trophy-1.0.0-x86_64.rpm"),
              "sudo dnf install ./Trophy-1.0.0-x86_64.rpm");
    EXPECT_TRUE(InstallInfo::manualCommand(InstallKind::AppImage, "x").isEmpty());
    EXPECT_EQ(
        InstallInfo::manualCommand(InstallKind::ArchPackage, "Trophy-99.0.0-x86_64.pkg.tar.zst"),
        "sudo pacman -U ./Trophy-99.0.0-x86_64.pkg.tar.zst");
    EXPECT_TRUE(
        InstallInfo::manualCommand(InstallKind::ArchPackage, "Trophy-99.0.0-x86_64.AppImage")
            .isEmpty());
    EXPECT_TRUE(InstallInfo::manualCommand(InstallKind::Unknown, "x").isEmpty());
}
