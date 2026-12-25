/* SPDX-License-Identifier: GPL-3.0-or-later */
// Read-only Game Library Inspector: the backend must dump every field the
// launcher census recorded for each installed game in one flat list, merging
// metadata entries by installation identity, and the wizard must update live
// and offer no action beyond closing.
#include "settings/SettingsManager.h"
#include "troubleshooters/GameLibraryInspector.h"

#include <QDir>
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

class FakeLibraryDetector : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList gameLibraries READ gameLibraries NOTIFY changed)
    Q_PROPERTY(bool librariesScanning READ scanning NOTIFY changed)
    Q_PROPERTY(bool gameLibrariesReady READ ready NOTIFY changed)
public:
    QVariantList gameLibraries() const {
        return m_libraries;
    }
    bool scanning() const {
        return m_scanning;
    }
    bool ready() const {
        return m_ready;
    }
    void setLibraries(const QVariantList &libraries) {
        m_libraries = libraries;
        emit changed();
    }
signals:
    void changed();

private:
    QVariantList m_libraries;
    bool m_scanning = false, m_ready = true;
};

class InspectorUiApp : public QObject {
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

// One raw catalogue entry, shaped exactly like GameDetectionService publishes
// the merged LauncherGame records.
QVariantMap catalogueEntry(const QString &name, uint steamId, const QString &productId,
                           const QString &directory, const QString &executable,
                           const QString &winePrefix = {}, const QStringList &sources = {},
                           const QStringList &installation = {}, bool bootstrap = false,
                           bool runtimeTool = false) {
    return {{"name", name},
            {"steamId", steamId},
            {"productId", productId},
            {"directory", directory},
            {"executable", executable},
            {"winePrefix", winePrefix},
            {"bootstrap", bootstrap},
            {"runtimeTool", runtimeTool},
            {"sources", sources},
            {"installation", installation}};
}

// Steam and Heroic both report the same Deadlock installation: the inspector
// must merge it into one game block while still showing both sources.
QVariantList defaultCatalogue() {
    const QStringList deadlock{"steam:1422450", "/games/deadlock", ""};
    const QStringList nucleares{"steam:1428420", "/games/nucleares", ""};
    return {catalogueEntry("Deadlock", 1422450, "steam:1422450", "/games/deadlock",
                           "/games/deadlock/deadlock", {}, {"Steam"}, deadlock),
            catalogueEntry("Nucleares", 1428420, "steam:1428420", "/games/nucleares",
                           "/games/nucleares/nucleares", {}, {"Steam"}, nucleares),
            catalogueEntry("Deadlock", 1422450, "steam:1422450", "/games/deadlock",
                           "/games/deadlock/deadlock", {}, {"Heroic (Steam)"}, deadlock)};
}

QString fieldValue(const QVariantMap &row, const QString &label) {
    for (const auto &value : row.value("fields").toList()) {
        const auto field = value.toMap();
        if (field.value("label").toString() == label)
            return field.value("value").toString();
    }
    return {};
}

QStringList fieldLabels(const QVariantMap &row) {
    QStringList labels;
    for (const auto &value : row.value("fields").toList())
        labels << value.toMap().value("label").toString();
    return labels;
}

void collectItemTexts(QQuickItem *item, const QString &objectName, QStringList &texts) {
    if (item->objectName() == objectName) {
        const auto text = item->property("text").toString();
        // Every delegate holds one item per row kind; only the row that matches
        // the kind carries text, the rest stay empty.
        if (!text.isEmpty())
            texts << text;
    }
    for (auto *child : item->childItems())
        collectItemTexts(child, objectName, texts);
}

QStringList collectTexts(QObject *list, const QString &objectName) {
    QStringList texts;
    // ListView delegates are not QObject children of the dialog, and Repeater
    // delegates only have a visual parent, so walk the instantiated items.
    const int count = list->property("count").toInt();
    for (int i = 0; i < count; ++i) {
        QQuickItem *delegate = nullptr;
        if (!QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, delegate),
                                       Q_ARG(int, i)) ||
            !delegate)
            continue;
        collectItemTexts(delegate, objectName, texts);
    }
    return texts;
}

} // namespace

TEST(GameLibraryInspectorTest, SummaryDeduplicatesInstallationIdentity) {
    GameLibraryInspector inspector;
    inspector.setReady(true);
    inspector.setCatalogue(defaultCatalogue());
    const auto summary = inspector.summary();
    EXPECT_EQ(summary.value("entries").toInt(), 3);
    EXPECT_EQ(summary.value("games").toInt(), 2);
    EXPECT_EQ(
        inspector.summaryText(),
        QStringLiteral("2 games in the internal library catalogue (3 metadata entries merged)"));

    // Distinct installations never collapse, even with identical names.
    const QVariantList sameName{
        catalogueEntry("Portal", 1, "steam:1", "/games/portal-1", "/games/portal-1/portal", {},
                       {"Steam"}, {"steam:1", "/games/portal-1", ""}),
        catalogueEntry("Portal", 0, "lutris:2", "/games/portal-2", "/games/portal-2/portal", {},
                       {"Lutris"}, {"lutris:2", "/games/portal-2", ""})};
    inspector.setCatalogue(sameName);
    EXPECT_EQ(inspector.summary().value("games").toInt(), 2);
}

TEST(GameLibraryInspectorTest, RowsDumpEveryRecordedFieldFlat) {
    GameLibraryInspector inspector;
    inspector.setReady(true);
    inspector.setCatalogue(defaultCatalogue());
    const auto rows = inspector.rows();
    // One flat block per merged game: no launcher headings or location rows.
    ASSERT_EQ(rows.size(), 2);
    for (const auto &value : rows)
        EXPECT_EQ(value.toMap().value("kind").toString(), QStringLiteral("entry"));

    const auto deadlock = rows.at(0).toMap();
    EXPECT_EQ(deadlock.value("title").toString(), QStringLiteral("Deadlock"));
    EXPECT_EQ(deadlock.value("source").toString(), QStringLiteral("Steam, Heroic (Steam)"));
    EXPECT_EQ(fieldValue(deadlock, "Source"), QStringLiteral("Steam, Heroic (Steam)"));
    EXPECT_EQ(fieldValue(deadlock, "Steam App ID"), QStringLiteral("1422450"));
    EXPECT_EQ(fieldValue(deadlock, "Product ID"), QStringLiteral("steam:1422450"));
    EXPECT_EQ(fieldValue(deadlock, "Installation identity"),
              QStringLiteral("steam:1422450 · /games/deadlock"));
    EXPECT_EQ(fieldValue(deadlock, "Directory"), QStringLiteral("/games/deadlock"));
    EXPECT_EQ(fieldValue(deadlock, "Executable"), QStringLiteral("/games/deadlock/deadlock"));
    EXPECT_EQ(fieldValue(deadlock, "Metadata entries"), QStringLiteral("2"));
    // Empty fields are omitted instead of rendering blank values.
    EXPECT_FALSE(fieldLabels(deadlock).contains(QStringLiteral("Wine prefix")));

    const auto nucleares = rows.at(1).toMap();
    EXPECT_EQ(nucleares.value("title").toString(), QStringLiteral("Nucleares"));
    EXPECT_EQ(fieldValue(nucleares, "Steam App ID"), QStringLiteral("1428420"));
    EXPECT_FALSE(fieldLabels(nucleares).contains(QStringLiteral("Metadata entries")));

    // A game without an executable still exposes its directory, Wine prefix and
    // the reader's bootstrap/runtime flags.
    inspector.setCatalogue(
        {catalogueEntry("Hidden Paws", 0, "itch:236400", "/games/hidden-paws", "", {}, {"itch.io"},
                        {"itch:236400", "/games/hidden-paws", ""})});
    auto hiddenPaws = inspector.rows().at(0).toMap();
    EXPECT_EQ(hiddenPaws.value("title").toString(), QStringLiteral("Hidden Paws"));
    EXPECT_EQ(fieldValue(hiddenPaws, "Directory"), QStringLiteral("/games/hidden-paws"));
    EXPECT_FALSE(fieldLabels(hiddenPaws).contains(QStringLiteral("Executable")));

    inspector.setCatalogue({catalogueEntry(
        "World of Warcraft", 0, "lutris:wow", "/games/wow", "/games/wow/Launcher.exe",
        "/prefixes/wow", {"Lutris"}, {"lutris:wow", "/games/wow", "/prefixes/wow"}, true, true)});
    auto wine = inspector.rows().at(0).toMap();
    EXPECT_EQ(fieldValue(wine, "Wine prefix"), QStringLiteral("/prefixes/wow"));
    EXPECT_EQ(fieldValue(wine, "Bootstrap"), QStringLiteral("yes"));
    EXPECT_EQ(fieldValue(wine, "Runtime tool"), QStringLiteral("yes"));

    // The empty catalogue still says so instead of showing a blank pane.
    inspector.setCatalogue({});
    const auto empty = inspector.rows();
    ASSERT_EQ(empty.size(), 1);
    EXPECT_EQ(empty.at(0).toMap().value("kind").toString(), QStringLiteral("empty"));
    EXPECT_FALSE(empty.at(0).toMap().value("text").toString().isEmpty());
}

TEST(GameLibraryInspectorTest, SummaryTextTracksScanState) {
    GameLibraryInspector inspector;
    EXPECT_EQ(inspector.summaryText(), QStringLiteral("Waiting for the first library scan…"));
    inspector.setScanning(true);
    EXPECT_EQ(inspector.summaryText(), QStringLiteral("Scanning launcher metadata…"));
    inspector.setReady(true);
    inspector.setCatalogue(defaultCatalogue());
    EXPECT_EQ(
        inspector.summaryText(),
        QStringLiteral(
            "2 games in the internal library catalogue (3 metadata entries merged) · rescanning"));
    inspector.setScanning(false);
    EXPECT_EQ(
        inspector.summaryText(),
        QStringLiteral("2 games in the internal library catalogue (3 metadata entries merged)"));
    inspector.setCatalogue({});
    EXPECT_EQ(inspector.summaryText(),
              QStringLiteral("No games in the internal library catalogue"));
}

TEST(GameLibraryInspectorTest, SettersNotifyLiveUpdates) {
    GameLibraryInspector inspector;
    int changes = 0;
    QObject::connect(&inspector, &GameLibraryInspector::changed, &inspector, [&] { ++changes; });
    inspector.setCatalogue(defaultCatalogue());
    inspector.setScanning(true);
    inspector.setReady(true);
    EXPECT_EQ(changes, 3);
}

TEST(GameLibraryInspectorUiTest, ShowsEveryFieldWithoutLauncherGrouping) {
    GameLibraryInspector inspector;
    inspector.setReady(true);
    inspector.setCatalogue(defaultCatalogue());
    QQmlEngine engine;
    QStringList warnings;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&](const QList<QQmlError> &items) {
        for (const auto &item : items)
            warnings << item.toString();
    });
    QQmlComponent component(&engine, QUrl::fromLocalFile(GAMELIBRARY_DIALOG_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    QQuickWindow window;
    window.resize(900, 900);
    window.show();
    auto dialog = std::unique_ptr<QObject>(component.createWithInitialProperties(
        {{"parent", QVariant::fromValue(window.contentItem())},
         {"inspector", QVariant::fromValue<QObject *>(&inspector)}}));
    ASSERT_NE(dialog, nullptr) << component.errorString().toStdString();
    ASSERT_TRUE(QMetaObject::invokeMethod(dialog.get(), "open"));
    QTest::qWait(250);

    auto *summary = dialog->findChild<QObject *>("gameLibraryInspectorSummary");
    ASSERT_NE(summary, nullptr);
    EXPECT_EQ(
        summary->property("text").toString(),
        QStringLiteral("2 games in the internal library catalogue (3 metadata entries merged)"));

    auto *list = dialog->findChild<QObject *>("gameLibraryInspectorList");
    ASSERT_NE(list, nullptr);
    EXPECT_EQ(list->property("count").toInt(), 0);
    auto *inspect = dialog->findChild<QObject *>("inspectGameLibrary");
    ASSERT_NE(inspect, nullptr);
    ASSERT_TRUE(QMetaObject::invokeMethod(inspect, "clicked"));
    QTest::qWait(100);
    EXPECT_EQ(list->property("count").toInt(), 2);
    EXPECT_EQ(collectTexts(list, "gameLibraryInspectorEntryName"),
              QStringList({"Deadlock", "Nucleares"}));
    EXPECT_EQ(collectTexts(list, "gameLibraryInspectorEntrySource"),
              QStringList({"Steam, Heroic (Steam)", "Steam"}));
    const auto values = collectTexts(list, "gameLibraryInspectorFieldValue");
    EXPECT_TRUE(values.contains(QStringLiteral("/games/deadlock/deadlock")))
        << values.join(" | ").toStdString();
    EXPECT_TRUE(values.contains(QStringLiteral("steam:1422450 · /games/deadlock")))
        << values.join(" | ").toStdString();
    EXPECT_TRUE(values.contains(QStringLiteral("1422450"))) << values.join(" | ").toStdString();

    // Live: a later scan grows the dump without reopening.
    auto catalogue = defaultCatalogue();
    catalogue.append(catalogueEntry("Phasmophobia", 739630, "steam:739630", "/games/phasmophobia",
                                    "/games/phasmophobia/phasmophobia", {}, {"Steam"},
                                    {"steam:739630", "/games/phasmophobia", ""}));
    inspector.setCatalogue(catalogue);
    QTest::qWait(150);
    EXPECT_EQ(
        summary->property("text").toString(),
        QStringLiteral("3 games in the internal library catalogue (4 metadata entries merged)"));
    EXPECT_EQ(list->property("count").toInt(), 3);
    EXPECT_EQ(collectTexts(list, "gameLibraryInspectorEntryName"),
              QStringList({"Deadlock", "Nucleares", "Phasmophobia"}));

    // Optional offscreen screenshots for manual inspection, matching the
    // DMA-BUF wizard test convention.
    const auto captureDirectory = qEnvironmentVariable("TROPHY_UI_CAPTURE_DIR");
    if (!captureDirectory.isEmpty()) {
        ASSERT_TRUE(QDir().mkpath(captureDirectory));
        EXPECT_TRUE(window.grabWindow().save(captureDirectory + "/game-library-inspector.png"));
    }

    ASSERT_TRUE(QMetaObject::invokeMethod(dialog.get(), "close"));
    QTest::qWait(50);
    EXPECT_TRUE(warnings.isEmpty()) << warnings.join('\n').toStdString();
}

TEST(GameLibraryInspectorUiTest, ReportsScanStateAndIsReadOnly) {
    GameLibraryInspector inspector;
    inspector.setScanning(true);
    QQmlEngine engine;
    QQmlComponent component(&engine, QUrl::fromLocalFile(GAMELIBRARY_DIALOG_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    QQuickWindow window;
    window.resize(900, 900);
    window.show();
    auto dialog = std::unique_ptr<QObject>(component.createWithInitialProperties(
        {{"parent", QVariant::fromValue(window.contentItem())},
         {"inspector", QVariant::fromValue<QObject *>(&inspector)}}));
    ASSERT_NE(dialog, nullptr) << component.errorString().toStdString();
    ASSERT_TRUE(QMetaObject::invokeMethod(dialog.get(), "open"));
    QTest::qWait(200);

    auto *summary = dialog->findChild<QObject *>("gameLibraryInspectorSummary");
    ASSERT_NE(summary, nullptr);
    EXPECT_EQ(summary->property("text").toString(), QStringLiteral("Scanning launcher metadata…"));
    auto *busy = dialog->findChild<QObject *>("gameLibraryInspectorBusy");
    ASSERT_NE(busy, nullptr);
    EXPECT_FALSE(busy->property("running").toBool());
    auto *inspect = dialog->findChild<QObject *>("inspectGameLibrary");
    ASSERT_NE(inspect, nullptr);
    ASSERT_TRUE(QMetaObject::invokeMethod(inspect, "clicked"));
    EXPECT_TRUE(busy->property("running").toBool());

    inspector.setScanning(false);
    QTest::qWait(100);
    EXPECT_EQ(summary->property("text").toString(),
              QStringLiteral("Waiting for the first library scan…"));
    inspector.setReady(true);
    inspector.setCatalogue(defaultCatalogue());
    QTest::qWait(100);
    EXPECT_EQ(
        summary->property("text").toString(),
        QStringLiteral("2 games in the internal library catalogue (3 metadata entries merged)"));

    // Inspection only reveals the existing catalogue and never starts a scan.
    auto *actions = dialog->findChild<QObject *>("gameLibraryInspectorActions");
    ASSERT_NE(actions, nullptr);
    QStringList buttons;
    for (const auto *child : actions->findChildren<QObject *>())
        if (child->inherits("QQuickAbstractButton") && child->property("visible").toBool())
            buttons << child->property("text").toString();
    EXPECT_EQ(buttons, QStringList({"Close"}));
    EXPECT_EQ(dialog->findChild<QObject *>("rescanGameLibrariesButton"), nullptr);
    EXPECT_EQ(dialog->findChild<QObject *>("startGameLibraryInspector"), nullptr);

    ASSERT_TRUE(QMetaObject::invokeMethod(dialog.get(), "close"));
    QTest::qWait(50);
}

TEST(GameLibraryInspectorUiTest, FitsAndScrollsOnSmallWindows) {
    GameLibraryInspector inspector;
    inspector.setReady(true);
    QVariantList games;
    for (int i = 0; i < 40; ++i)
        games << catalogueEntry(
            QStringLiteral("Game %1").arg(i), 1000 + i, QStringLiteral("steam:%1").arg(1000 + i),
            QStringLiteral("/games/game-%1").arg(i), QStringLiteral("/games/game-%1/game").arg(i),
            {}, {QStringLiteral("Steam")},
            {QStringLiteral("steam:%1").arg(1000 + i), QStringLiteral("/games/game-%1").arg(i),
             QString()});
    inspector.setCatalogue(games);
    QQmlEngine engine;
    QStringList warnings;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&](const QList<QQmlError> &items) {
        for (const auto &item : items)
            warnings << item.toString();
    });
    QQmlComponent component(&engine, QUrl::fromLocalFile(GAMELIBRARY_DIALOG_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    QQuickWindow window;
    window.resize(800, 800);
    window.show();
    auto dialog = std::unique_ptr<QObject>(component.createWithInitialProperties(
        {{"parent", QVariant::fromValue(window.contentItem())},
         {"inspector", QVariant::fromValue<QObject *>(&inspector)}}));
    ASSERT_NE(dialog, nullptr) << component.errorString().toStdString();
    ASSERT_TRUE(QMetaObject::invokeMethod(dialog.get(), "open"));
    QTest::qWait(250);

    auto *background = dialog->property("background").value<QQuickItem *>();
    auto *title = dialog->findChild<QQuickItem *>("gameLibraryInspectorTitle");
    auto *close = dialog->findChild<QQuickItem *>("closeGameLibraryInspector");
    auto *list = dialog->findChild<QQuickItem *>("gameLibraryInspectorList");
    ASSERT_NE(background, nullptr);
    ASSERT_NE(title, nullptr);
    ASSERT_NE(close, nullptr);
    ASSERT_NE(list, nullptr);
    auto *inspect = dialog->findChild<QObject *>("inspectGameLibrary");
    ASSERT_NE(inspect, nullptr);
    ASSERT_TRUE(QMetaObject::invokeMethod(inspect, "clicked"));
    for (const auto &size : {QSize(800, 800), QSize(520, 360)}) {
        window.resize(size);
        QTest::qWait(300);
        const auto topLeft = title->mapToItem(background, QPointF());
        const auto actionEnd =
            close->mapToItem(background, QPointF(close->width(), close->height()));
        EXPECT_GE(topLeft.x(), 23);
        EXPECT_GE(topLeft.y(), 23);
        EXPECT_LE(actionEnd.x(), background->width() - 23);
        EXPECT_LE(actionEnd.y(), background->height() - 23);
        EXPECT_LE(dialog->property("height").toDouble(), size.height() - 47);
        // Forty games cannot fit: the wizard must scroll rather than clip them.
        EXPECT_GT(list->property("contentHeight").toDouble(), list->height());
        // The scroll region keeps a usable height instead of collapsing to nothing
        // behind the title and the pinned actions.
        EXPECT_GE(list->height(), 80);
    }

    const auto captureDirectory = qEnvironmentVariable("TROPHY_UI_CAPTURE_DIR");
    if (!captureDirectory.isEmpty()) {
        ASSERT_TRUE(QDir().mkpath(captureDirectory));
        EXPECT_TRUE(
            window.grabWindow().save(captureDirectory + "/game-library-inspector-small.png"));
    }

    ASSERT_TRUE(QMetaObject::invokeMethod(dialog.get(), "close"));
    QTest::qWait(50);
    EXPECT_TRUE(warnings.isEmpty()) << warnings.join('\n').toStdString();
}

TEST(GameLibraryInspectorUiTest, HandlesMissingInspectorWithoutWarning) {
    QQmlEngine engine;
    QStringList warnings;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&](const QList<QQmlError> &items) {
        for (const auto &item : items)
            warnings << item.toString();
    });
    QQmlComponent component(&engine, QUrl::fromLocalFile(GAMELIBRARY_DIALOG_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    QQuickWindow window;
    window.resize(800, 800);
    window.show();
    auto dialog = std::unique_ptr<QObject>(component.createWithInitialProperties(
        {{"parent", QVariant::fromValue(window.contentItem())}}));
    ASSERT_NE(dialog, nullptr) << component.errorString().toStdString();
    ASSERT_TRUE(QMetaObject::invokeMethod(dialog.get(), "open"));
    QTest::qWait(150);
    auto *summary = dialog->findChild<QObject *>("gameLibraryInspectorSummary");
    ASSERT_NE(summary, nullptr);
    EXPECT_EQ(summary->property("text").toString(),
              QStringLiteral("Library data is unavailable in this build."));
    auto *list = dialog->findChild<QObject *>("gameLibraryInspectorList");
    ASSERT_NE(list, nullptr);
    EXPECT_EQ(list->property("count").toInt(), 0);
    ASSERT_TRUE(QMetaObject::invokeMethod(dialog.get(), "close"));
    QTest::qWait(50);
    EXPECT_TRUE(warnings.isEmpty()) << warnings.join('\n').toStdString();
}

TEST(GameLibraryInspectorUiTest, SettingsSectionOpensInspector) {
    SettingsManager settings;
    InspectorUiApp app;
    FakeLibraryDetector detector;
    detector.setLibraries({});
    GameLibraryInspector inspector;
    inspector.setReady(true);
    inspector.setCatalogue(defaultCatalogue());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("settingsManager", &settings);
    engine.rootContext()->setContextProperty("app", &app);
    engine.rootContext()->setContextProperty("gameDetector", &detector);
    engine.rootContext()->setContextProperty("gameLibraryInspector", &inspector);
    for (const auto *name :
         {"recordingManager", "replayManager", "storageManager", "audioDeviceEnumerator",
          "globalShortcuts", "hardwareInfo", "dmaBufTroubleshooter"})
        engine.rootContext()->setContextProperty(name, static_cast<QObject *>(nullptr));
    QStringList warnings;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&](const QList<QQmlError> &items) {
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

    auto *open = page->findChild<QObject *>("openGameLibraryInspector");
    ASSERT_NE(open, nullptr);
    EXPECT_TRUE(open->property("enabled").toBool());
    ASSERT_TRUE(QMetaObject::invokeMethod(open, "clicked"));
    QTest::qWait(250);
    auto *wizard = page->findChild<QObject *>("gameLibraryInspectorWizard");
    ASSERT_NE(wizard, nullptr);
    EXPECT_TRUE(wizard->property("visible").toBool());
    EXPECT_EQ(wizard->property("inspector").value<QObject *>(), &inspector);
    auto *inspect = wizard->findChild<QObject *>("inspectGameLibrary");
    ASSERT_NE(inspect, nullptr);
    ASSERT_TRUE(QMetaObject::invokeMethod(inspect, "clicked"));
    auto *summary = wizard->findChild<QObject *>("gameLibraryInspectorSummary");
    ASSERT_NE(summary, nullptr);
    EXPECT_EQ(
        summary->property("text").toString(),
        QStringLiteral("2 games in the internal library catalogue (3 metadata entries merged)"));
    ASSERT_TRUE(QMetaObject::invokeMethod(wizard, "close"));
    QTest::qWait(100);
    EXPECT_TRUE(warnings.isEmpty()) << warnings.join('\n').toStdString();
}

int main(int argc, char **argv) {
    QTemporaryDir home;
    qputenv("XDG_CONFIG_HOME", home.path().toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    QGuiApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

#include "test_GameLibraryInspector.moc"
