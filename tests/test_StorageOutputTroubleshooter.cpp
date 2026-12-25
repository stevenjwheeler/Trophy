/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/StorageManager.h"
#include "troubleshooters/StorageOutputTroubleshooter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>

#include <gtest/gtest.h>

using namespace TrophyBackend;

namespace {

class StorageOutputUiApp : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool trayAvailable READ no CONSTANT)
    Q_PROPERTY(bool runWithoutTraySupported READ no CONSTANT)
    Q_PROPERTY(bool canRestartTrophy READ no CONSTANT)
    Q_PROPERTY(bool useNativeDialogs READ no CONSTANT)
public:
    bool no() const {
        return false;
    }
    Q_INVOKABLE bool isEncoderAvailable(const QString &) const {
        return true;
    }
};

QVariantList fieldsOf(const QVariantMap &row) {
    return row.value(QStringLiteral("fields")).toList();
}

QString fieldValue(const QVariantMap &row, const QString &label) {
    for (const auto &value : fieldsOf(row)) {
        const auto field = value.toMap();
        if (field.value(QStringLiteral("label")).toString() == label)
            return field.value(QStringLiteral("value")).toString();
    }
    return {};
}

QVariantMap rowById(const StorageOutputTroubleshooter &tester, const QString &id) {
    for (const auto &value : tester.rows()) {
        const auto row = value.toMap();
        if (row.value(QStringLiteral("id")).toString() == id)
            return row;
    }
    return {};
}

bool writeFile(const QString &path, int bytes) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return file.write(QByteArray(bytes, 'x')) == bytes;
}

QStringList probeEntries(const QDir &dir) {
    return dir.entryList({QStringLiteral(".trophy-output-probe-*")},
                         QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
}

void waitForProbe(StorageOutputTroubleshooter &tester) {
    for (int i = 0; tester.busy() && i < 500; ++i)
        QTest::qWait(10);
    ASSERT_FALSE(tester.busy());
}

// ListView delegates are visual children of the view's content item, not
// QObject children of the dialog, so walk QQuickItem::childItems().
void collectItems(QQuickItem *item, QStringList *names, QStringList *texts) {
    if (!item)
        return;
    if (!item->objectName().isEmpty())
        names->append(item->objectName());
    const auto text = item->property("text");
    if (text.isValid() && !text.toString().isEmpty())
        texts->append(text.toString());
    const auto children = item->childItems();
    for (auto *child : children)
        collectItems(child, names, texts);
}

} // namespace

namespace TrophyBackend {
class StorageOutputTroubleshooterTest : public ::testing::Test {
protected:
    QTemporaryDir temp;
    QString libraryPath;

    void SetUp() override {
        ASSERT_TRUE(temp.isValid());
        libraryPath = temp.filePath(QStringLiteral("recordings"));
        ASSERT_TRUE(QDir().mkpath(libraryPath));
    }
    static QString mediaFile(const QString &dir, const QString &name) {
        return QDir(dir).filePath(name);
    }
};

TEST_F(StorageOutputTroubleshooterTest, ProbeWritesFlushesRenamesVerifiesAndCleansUp) {
    const auto result = StorageOutputTroubleshooter::performProbe(libraryPath, 4096);
    EXPECT_TRUE(result.ran);
    EXPECT_TRUE(result.passed) << result.reason.toStdString();
    EXPECT_TRUE(result.cleanedUp);
    EXPECT_EQ(result.bytesWritten, 4096);
    EXPECT_EQ(result.bytesReadBack, 4096);
    EXPECT_FALSE(result.directory.isEmpty());
    // The unique probe folder is always removed again, leaving the library empty.
    const QDir dir(libraryPath);
    EXPECT_FALSE(QFileInfo::exists(result.directory));
    EXPECT_TRUE(probeEntries(dir).isEmpty());
    EXPECT_TRUE(dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty());
}

TEST_F(StorageOutputTroubleshooterTest, ProbeDoesNotLeaveMediaLookingFiles) {
    ASSERT_TRUE(StorageOutputTroubleshooter::performProbe(libraryPath, 1024).passed);
    StorageManager manager(libraryPath);
    manager.refresh();
    // Probe names carry no media extension, so the library accounting never saw
    // them and nothing was left for automatic cleanup to consider.
    EXPECT_EQ(manager.usedSize(), 0);
    EXPECT_TRUE(manager.enforceStorageLimit());
}

TEST_F(StorageOutputTroubleshooterTest, ProbeOnMissingFolderFailsAndTouchesNothing) {
    const auto missing = temp.filePath(QStringLiteral("does-not-exist"));
    const auto result = StorageOutputTroubleshooter::performProbe(missing, 512);
    EXPECT_TRUE(result.ran);
    EXPECT_FALSE(result.passed);
    EXPECT_FALSE(result.reason.isEmpty());
    EXPECT_FALSE(QFileInfo::exists(missing));
}

TEST_F(StorageOutputTroubleshooterTest, ProbeOnReadOnlyFolderFailsWithAReason) {
    ASSERT_TRUE(QFile::setPermissions(libraryPath, QFile::ReadOwner | QFile::ExeOwner |
                                                       QFile::ReadGroup | QFile::ExeGroup |
                                                       QFile::ReadOther | QFile::ExeOther));
    const auto result = StorageOutputTroubleshooter::performProbe(libraryPath, 512);
    QFile::setPermissions(libraryPath, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    if (result.passed) {
        GTEST_SKIP() << "This account can write into a read-only folder (root?)";
    }
    EXPECT_TRUE(result.ran);
    EXPECT_FALSE(result.passed);
    EXPECT_FALSE(result.reason.isEmpty());
    EXPECT_TRUE(probeEntries(QDir(libraryPath)).isEmpty());
}

TEST_F(StorageOutputTroubleshooterTest, HeadroomGateRefusesLimitsAndLowSpace) {
    QString reason;
    const qint64 probe = 1 << 20;
    // Over the configured limit: refill a real recording instead of testing.
    EXPECT_FALSE(
        StorageOutputTroubleshooter::hasHeadroom(2 << 20, 1 << 20, 1LL << 40, probe, &reason));
    EXPECT_TRUE(reason.contains(QStringLiteral("limit")));
    // At the limit is also refused (the probe could push usage past it).
    EXPECT_FALSE(
        StorageOutputTroubleshooter::hasHeadroom(1 << 20, 1 << 20, 1LL << 40, probe, &reason));
    // Unknown free space is not treated as safe.
    EXPECT_FALSE(StorageOutputTroubleshooter::hasHeadroom(0, 0, -1, probe, &reason));
    EXPECT_TRUE(reason.contains(QStringLiteral("could not be read")));
    // Too little headroom.
    EXPECT_FALSE(StorageOutputTroubleshooter::hasHeadroom(0, 0, 40LL << 20, probe, &reason));
    EXPECT_TRUE(reason.contains(QStringLiteral("free")));
    // Unlimited library on a healthy volume is safe.
    EXPECT_TRUE(StorageOutputTroubleshooter::hasHeadroom(0, 0, 1LL << 40, probe, &reason));
    EXPECT_TRUE(reason.isEmpty());
    // Under a limit with room left is safe too.
    EXPECT_TRUE(
        StorageOutputTroubleshooter::hasHeadroom(1 << 20, 10LL << 30, 1LL << 40, probe, &reason));
}

TEST_F(StorageOutputTroubleshooterTest, WriteTestRunsOnAWorkerAndPublishesAPassedRow) {
    auto manager = std::make_unique<StorageManager>(libraryPath);
    StorageOutputTroubleshooter tester;
    tester.setStorageManager(manager.get());
    ASSERT_TRUE(tester.available());
    ASSERT_FALSE(tester.busy());

    tester.runWriteTest();
    EXPECT_TRUE(tester.busy());
    waitForProbe(tester);

    const auto row = rowById(tester, QStringLiteral("write-test"));
    ASSERT_FALSE(row.isEmpty());
    EXPECT_EQ(row.value(QStringLiteral("status")).toString(), QStringLiteral("passed"));
    EXPECT_EQ(row.value(QStringLiteral("statusText")).toString(), QStringLiteral("Passed"));
    EXPECT_EQ(fieldValue(row, QStringLiteral("Cleaned up")), QStringLiteral("yes"));
    EXPECT_EQ(fieldValue(row, QStringLiteral("Bytes written")), QStringLiteral("1048576"));
    // Every probe artefact was removed again.
    EXPECT_TRUE(probeEntries(QDir(libraryPath)).isEmpty());
    const auto summary = tester.summary();
    EXPECT_GE(summary.value(QStringLiteral("passed")).toInt(), 1);
    EXPECT_EQ(summary.value(QStringLiteral("total")).toInt(), tester.rows().size());
    EXPECT_FALSE(tester.summaryText().contains(QStringLiteral("testing output")));
}

TEST_F(StorageOutputTroubleshooterTest, OverLimitWriteTestIsRefusedAndLeavesRecordingsUntouched) {
    const auto recording = mediaFile(libraryPath, QStringLiteral("Game.mkv"));
    ASSERT_TRUE(writeFile(recording, 8192));
    auto manager = std::make_unique<StorageManager>(libraryPath);
    manager->setAutoDeleteOldest(true);
    manager->setMaxSize(1024);
    ASSERT_EQ(manager->usedSize(), 8192);

    StorageOutputTroubleshooter tester;
    tester.setStorageManager(manager.get());
    tester.runWriteTest();
    EXPECT_FALSE(tester.busy());
    const auto row = rowById(tester, QStringLiteral("write-test"));
    EXPECT_EQ(row.value(QStringLiteral("status")).toString(), QStringLiteral("unverified"));
    EXPECT_TRUE(row.value(QStringLiteral("detail")).toString().contains(QStringLiteral("limit")));
    // The real recording survived and nothing was created in the library.
    EXPECT_TRUE(QFileInfo::exists(recording));
    EXPECT_EQ(QFileInfo(recording).size(), 8192);
    EXPECT_TRUE(probeEntries(QDir(libraryPath)).isEmpty());
    EXPECT_EQ(manager->usedSize(), 8192);
}

TEST_F(StorageOutputTroubleshooterTest, RowsDescribeFolderSpaceAndLimitWithoutChangingAnything) {
    auto manager = std::make_unique<StorageManager>(libraryPath);
    manager->setMaxSize(0); // StorageManager starts with its own default limit.
    StorageOutputTroubleshooter tester;
    tester.setStorageManager(manager.get());

    const auto pathRow = rowById(tester, QStringLiteral("output-path"));
    ASSERT_FALSE(pathRow.isEmpty());
    EXPECT_EQ(pathRow.value(QStringLiteral("status")).toString(), QStringLiteral("passed"));
    EXPECT_EQ(fieldValue(pathRow, QStringLiteral("Path")), libraryPath);
    EXPECT_EQ(fieldValue(pathRow, QStringLiteral("Type")), QStringLiteral("Directory"));
    EXPECT_FALSE(fieldValue(pathRow, QStringLiteral("Permissions")).isEmpty());

    const auto spaceRow = rowById(tester, QStringLiteral("disk-space"));
    ASSERT_FALSE(spaceRow.isEmpty());
    EXPECT_FALSE(fieldValue(spaceRow, QStringLiteral("Free space")).isEmpty());
    EXPECT_FALSE(fieldValue(spaceRow, QStringLiteral("Volume capacity")).isEmpty());

    const auto limitRow = rowById(tester, QStringLiteral("storage-limit"));
    ASSERT_FALSE(limitRow.isEmpty());
    EXPECT_EQ(fieldValue(limitRow, QStringLiteral("Configured limit")), QStringLiteral("No limit"));
    EXPECT_EQ(fieldValue(limitRow, QStringLiteral("Automatic cleanup")), QStringLiteral("Off"));

    const auto probeRow = rowById(tester, QStringLiteral("write-test"));
    EXPECT_EQ(probeRow.value(QStringLiteral("status")).toString(), QStringLiteral("unverified"));
    EXPECT_TRUE(probeRow.value(QStringLiteral("detail"))
                    .toString()
                    .contains(QStringLiteral("Not run yet")));

    // Every row is a check row with a stable status and fields list.
    for (const auto &value : tester.rows()) {
        const auto row = value.toMap();
        EXPECT_EQ(row.value(QStringLiteral("kind")).toString(), QStringLiteral("check"));
        EXPECT_TRUE(row.contains(QStringLiteral("fields")));
        const auto status = row.value(QStringLiteral("status")).toString();
        EXPECT_TRUE(status == QLatin1String("passed") || status == QLatin1String("failed") ||
                    status == QLatin1String("unverified"));
    }

    // Over the limit without cleanup is a hard failure, not a silent pass.
    manager->setMaxSize(512);
    ASSERT_TRUE(writeFile(mediaFile(libraryPath, QStringLiteral("Old.mp4")), 4096));
    manager->refresh();
    const auto over = rowById(tester, QStringLiteral("storage-limit"));
    EXPECT_EQ(over.value(QStringLiteral("status")).toString(), QStringLiteral("failed"));
    EXPECT_TRUE(over.value(QStringLiteral("detail"))
                    .toString()
                    .contains(QStringLiteral("automatic cleanup is off")));
}

TEST_F(StorageOutputTroubleshooterTest, MissingManagerIsUnavailableAndReadOnly) {
    StorageOutputTroubleshooter tester;
    EXPECT_FALSE(tester.available());
    EXPECT_TRUE(tester.rows().isEmpty());
    EXPECT_TRUE(tester.summaryText().contains(QStringLiteral("unavailable")));
    tester.runWriteTest();
    EXPECT_FALSE(tester.busy());
}

TEST_F(StorageOutputTroubleshooterTest, DialogShowsChecksAndRunsTheWriteTest) {
    auto manager = std::make_unique<StorageManager>(libraryPath);
    StorageOutputTroubleshooter tester;
    tester.setStorageManager(manager.get());
    QQmlEngine engine;
    QStringList warnings;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine,
                     [&warnings](const QList<QQmlError> &items) {
                         for (const auto &item : items)
                             warnings << item.toString();
                     });
    QQmlComponent component(&engine, QUrl::fromLocalFile(STORAGE_OUTPUT_DIALOG_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    QQuickWindow window;
    window.resize(800, 800);
    window.show();
    auto dialog = std::unique_ptr<QObject>(component.createWithInitialProperties(
        {{"parent", QVariant::fromValue(window.contentItem())},
         {"troubleshooter", QVariant::fromValue<QObject *>(&tester)}}));
    ASSERT_NE(dialog, nullptr) << component.errorString().toStdString();
    ASSERT_TRUE(QMetaObject::invokeMethod(dialog.get(), "open"));
    QTest::qWait(250);

    auto *list = dialog->findChild<QQuickItem *>("storageOutputList");
    ASSERT_NE(list, nullptr);
    EXPECT_FALSE(list->isVisible());
    auto *checkOnly = dialog->findChild<QObject *>("refreshStorageOutput");
    ASSERT_NE(checkOnly, nullptr);
    ASSERT_TRUE(QMetaObject::invokeMethod(checkOnly, "clicked"));
    EXPECT_FALSE(tester.busy());
    QTest::qWait(100);
    EXPECT_TRUE(list->isVisible());
    QStringList itemNames;
    QStringList itemTexts;
    collectItems(list, &itemNames, &itemTexts);
    EXPECT_TRUE(itemNames.contains(QStringLiteral("storageOutputCheckTitle")));
    EXPECT_TRUE(itemTexts.contains(QStringLiteral("Recording folder")));
    EXPECT_TRUE(itemTexts.contains(QStringLiteral("Output write test")));
    auto *note = dialog->findChild<QObject *>("storageOutputNote");
    ASSERT_NE(note, nullptr);
    EXPECT_FALSE(note->property("text").toString().isEmpty());

    auto *run = dialog->findChild<QObject *>("runStorageWriteTest");
    ASSERT_NE(run, nullptr);
    ASSERT_TRUE(run->property("enabled").toBool());
    ASSERT_TRUE(QMetaObject::invokeMethod(run, "clicked"));
    waitForProbe(tester);
    EXPECT_EQ(
        rowById(tester, QStringLiteral("write-test")).value(QStringLiteral("status")).toString(),
        QStringLiteral("passed"));
    EXPECT_FALSE(tester.busy());
    EXPECT_TRUE(run->property("enabled").toBool());
    EXPECT_TRUE(list->isVisible());
    EXPECT_EQ(run->property("text").toString(), QStringLiteral("Test Again"));
    EXPECT_TRUE(warnings.isEmpty()) << warnings.join('\n').toStdString();
    ASSERT_TRUE(QMetaObject::invokeMethod(dialog.get(), "close"));
}

TEST_F(StorageOutputTroubleshooterTest, DialogHasPaddedReadableRowsAndPinnedActionsOnSmallWindows) {
    auto manager = std::make_unique<StorageManager>(libraryPath);
    StorageOutputTroubleshooter tester;
    tester.setStorageManager(manager.get());
    QQmlEngine engine;
    QQmlComponent component(&engine, QUrl::fromLocalFile(STORAGE_OUTPUT_DIALOG_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    QQuickWindow window;
    window.resize(800, 800);
    window.show();
    auto dialog = std::unique_ptr<QObject>(component.createWithInitialProperties(
        {{"parent", QVariant::fromValue(window.contentItem())},
         {"troubleshooter", QVariant::fromValue<QObject *>(&tester)}}));
    ASSERT_NE(dialog, nullptr) << component.errorString().toStdString();
    ASSERT_TRUE(QMetaObject::invokeMethod(dialog.get(), "open"));
    QTest::qWait(250);
    auto *background = dialog->property("background").value<QQuickItem *>();
    auto *title = dialog->findChild<QQuickItem *>("storageOutputTitle");
    auto *actions = dialog->findChild<QQuickItem *>("storageOutputActions");
    auto *list = dialog->findChild<QQuickItem *>("storageOutputList");
    ASSERT_NE(background, nullptr);
    ASSERT_NE(title, nullptr);
    ASSERT_NE(actions, nullptr);
    ASSERT_NE(list, nullptr);
    auto *checkOnly = dialog->findChild<QObject *>("refreshStorageOutput");
    ASSERT_NE(checkOnly, nullptr);
    ASSERT_TRUE(QMetaObject::invokeMethod(checkOnly, "clicked"));
    EXPECT_EQ(title->property("font").value<QFont>().pixelSize(), 20);
    EXPECT_GE(dialog->property("padding").toDouble(), 16);

    for (const auto &size : {QSize(800, 800), QSize(520, 360)}) {
        window.resize(size);
        QTest::qWait(300);
        const auto topLeft = title->mapToItem(background, QPointF());
        const auto actionEnd =
            actions->mapToItem(background, QPointF(actions->width(), actions->height()));
        EXPECT_GE(topLeft.x(), 23);
        EXPECT_GE(topLeft.y(), 23);
        EXPECT_LE(actionEnd.x(), background->width() - 23);
        EXPECT_LE(actionEnd.y(), background->height() - 23);
        EXPECT_LE(dialog->property("height").toDouble(), size.height() - 47);
        // The checks stay scrollable instead of the footer note squeezing them out.
        EXPECT_GE(list->height(), 80) << size.width();
    }

    // Read-only inventory: refresh, one explicit write test, close. No control
    // deletes, cleans up, edits settings or uploads.
    QStringList actionsFound;
    for (auto *button : actions->findChildren<QObject *>()) {
        const auto name = button->objectName();
        if (name == QStringLiteral("refreshStorageOutput") ||
            name == QStringLiteral("runStorageWriteTest") ||
            name == QStringLiteral("closeStorageOutput"))
            actionsFound << name;
    }
    actionsFound.sort();
    EXPECT_EQ(actionsFound, (QStringList{QStringLiteral("closeStorageOutput"),
                                         QStringLiteral("refreshStorageOutput"),
                                         QStringLiteral("runStorageWriteTest")}));
    for (auto *button : actions->findChildren<QObject *>()) {
        const auto text = button->property("text").toString().toLower();
        EXPECT_FALSE(text.contains(QStringLiteral("delete")));
        EXPECT_FALSE(text.contains(QStringLiteral("clean")));
    }
    ASSERT_TRUE(QMetaObject::invokeMethod(dialog.get(), "close"));
}

TEST_F(StorageOutputTroubleshooterTest, SettingsSectionOpensWizardAndTracksAvailability) {
    StorageManager manager(libraryPath);
    StorageOutputTroubleshooter tester;
    tester.setStorageManager(&manager);
    StorageOutputUiApp app;
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("app", &app);
    engine.rootContext()->setContextProperty("storageOutputTroubleshooter", &tester);
    for (const auto *name : {"recordingManager", "replayManager", "storageManager",
                             "audioDeviceEnumerator", "globalShortcuts", "hardwareInfo",
                             "gameDetector", "settingsManager", "dmaBufTroubleshooter"})
        engine.rootContext()->setContextProperty(name, static_cast<QObject *>(nullptr));
    QStringList warnings;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine,
                     [&warnings](const QList<QQmlError> &items) {
                         for (const auto &item : items)
                             warnings << item.toString();
                     });
    QQmlComponent component(&engine, QUrl::fromLocalFile(SETTINGS_QML_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    QQuickWindow window;
    window.resize(1024, 720);
    auto page = std::unique_ptr<QObject>(component.create());
    ASSERT_NE(page, nullptr) << component.errorString().toStdString();
    auto *item = qobject_cast<QQuickItem *>(page.get());
    ASSERT_NE(item, nullptr);
    item->setParentItem(window.contentItem());
    item->setSize(QSizeF(1024, 720));
    window.show();
    ASSERT_TRUE(
        QMetaObject::invokeMethod(page.get(), "scrollToSection",
                                  Q_ARG(QVariant, QVariant(QStringLiteral("Troubleshooters")))));
    QTest::qWait(500);

    auto *open = page->findChild<QObject *>("openStorageOutputTester");
    ASSERT_NE(open, nullptr);
    EXPECT_TRUE(open->property("enabled").toBool());
    ASSERT_TRUE(QMetaObject::invokeMethod(open, "clicked"));
    QTest::qWait(250);
    auto *wizard = page->findChild<QObject *>("storageOutputWizard");
    ASSERT_NE(wizard, nullptr);
    EXPECT_TRUE(wizard->property("visible").toBool());
    auto *run = wizard->findChild<QObject *>("runStorageWriteTest");
    ASSERT_NE(run, nullptr);
    EXPECT_TRUE(run->property("enabled").toBool());
    ASSERT_TRUE(QMetaObject::invokeMethod(wizard, "close"));

    // Without a backend the wizard still explains itself and the write test is
    // disabled instead of pretending to run.
    tester.setStorageManager(nullptr);
    EXPECT_FALSE(tester.available());
    ASSERT_TRUE(QMetaObject::invokeMethod(open, "clicked"));
    QTest::qWait(250);
    EXPECT_TRUE(wizard->property("visible").toBool());
    EXPECT_FALSE(run->property("enabled").toBool());
    EXPECT_TRUE(wizard->property("summaryText").toString().contains(QStringLiteral("unavailable")));
    ASSERT_TRUE(QMetaObject::invokeMethod(wizard, "close"));
    EXPECT_TRUE(warnings.isEmpty()) << warnings.join('\n').toStdString();
}
} // namespace TrophyBackend

int main(int argc, char **argv) {
    QTemporaryDir home;
    qputenv("XDG_CONFIG_HOME", home.path().toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    QGuiApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

#include "test_StorageOutputTroubleshooter.moc"
