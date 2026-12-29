/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "TestConfigIsolation.h"
#include "core/InstallInfo.h"
#include "core/UpdateChecker.h"
#include "core/UpdateInstaller.h"
#include "core/WheelScrollNormalizer.h"
#include "settings/SettingsManager.h"

#include <QFont>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStyleHints>
#include <QSysInfo>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextFragment>

#include <gtest/gtest.h>

#include <memory>

static QQuickItem *findItem(QQuickItem *root, const QString &name) {
    if (root->objectName() == name)
        return root;
    for (auto *child : root->childItems())
        if (auto *item = findItem(child, name))
            return item;
    return nullptr;
}

static int missingLaunchers(QQuickItem *root) {
    int count = root->property("text").toString() == "Not detected" ? 1 : 0;
    for (auto *child : root->childItems())
        count += missingLaunchers(child);
    return count;
}

static bool containsText(QQuickItem *root, const QString &text) {
    if (root->property("text").toString() == text)
        return true;
    for (auto *child : root->childItems())
        if (containsText(child, text))
            return true;
    return false;
}

class LibraryUiBackend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList gameLibraries MEMBER rows NOTIFY changed)
    Q_PROPERTY(bool librariesScanning MEMBER scanning NOTIFY changed)
    Q_PROPERTY(bool gameLibrariesReady MEMBER ready NOTIFY changed)
public:
    LibraryUiBackend() {
        connect(this, &LibraryUiBackend::changed, this, &LibraryUiBackend::gameLibrariesChanged);
    }
    QVariantList rows;
    bool scanning = false;
    bool ready = true;
    int rescans = 0;
    QString automaticLauncher;
    bool automatic = true;
    Q_INVOKABLE void setLibraryAutomatic(const QString &id, bool enabled) {
        automaticLauncher = id;
        automatic = enabled;
        for (auto &value : rows) {
            auto row = value.toMap();
            if (row.value("id").toString() == id) {
                row["automatic"] = enabled;
                value = row;
            }
        }
        emit changed();
    }
    Q_INVOKABLE void rescanGameLibraries() {
        ++rescans;
        scanning = true;
        emit changed();
    }
signals:
    void gameLibrariesChanged();
    void changed();
};

class LibraryUiApp : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool trayAvailable READ no CONSTANT)
    Q_PROPERTY(bool runWithoutTraySupported READ no CONSTANT)
    Q_PROPERTY(bool canRestartTrophy READ no CONSTANT)
    Q_PROPERTY(bool useNativeDialogs READ no CONSTANT)
public:
    int archUpdateRequests = 0;
    Q_INVOKABLE void installUpdate(bool useArchRelease) {
        if (useArchRelease)
            ++archUpdateRequests;
    }
    bool no() const {
        return false;
    }
    Q_INVOKABLE bool isEncoderAvailable(const QString &) const {
        return true;
    }
};

class SetupUiAudio : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList audioApps MEMBER apps NOTIFY changed)
    Q_PROPERTY(QVariantList inputDevices READ inputs CONSTANT)
    Q_PROPERTY(QVariantList outputDevices READ inputs CONSTANT)
public:
    QVariantList apps;
    QVariantList inputs() const {
        return {};
    }
    int refreshes = 0;
    Q_INVOKABLE void refreshAudioApps() {
        ++refreshes;
    }
signals:
    void changed();
};

class SetupUiLibrary : public QObject {
    Q_OBJECT
public:
    Q_INVOKABLE QUrl localFileUrl(const QString &path) {
        return QUrl::fromLocalFile(path);
    }
};

class SetupUiHardware : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool nvencAvailable READ no CONSTANT)
    Q_PROPERTY(bool vaapiAvailable READ no CONSTANT)
    Q_PROPERTY(bool dmaBufAvailable READ no CONSTANT)
    Q_PROPERTY(bool hasNvidiaGpu READ no CONSTANT)
    Q_PROPERTY(bool hasAmdGpu READ no CONSTANT)
    Q_PROPERTY(bool hasIntelGpu READ no CONSTANT)
    Q_PROPERTY(QStringList gpuDescriptions READ descriptions CONSTANT)
    Q_PROPERTY(QString recommendedEncoderName READ encoder CONSTANT)
    Q_PROPERTY(QString recommendedEncoderDisplayName READ encoder CONSTANT)
public:
    bool no() const {
        return false;
    }
    QStringList descriptions() const {
        return {};
    }
    QString encoder() const {
        return "x264";
    }
};

class SetupUiShortcuts : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ no CONSTANT)
    Q_PROPERTY(bool bound READ no CONSTANT)
    Q_PROPERTY(QVariantMap boundShortcuts READ shortcuts CONSTANT)
    Q_PROPERTY(QString lastError READ error CONSTANT)
public:
    int requests = 0;
    bool no() const {
        return false;
    }
    QVariantMap shortcuts() const {
        return {};
    }
    QString error() const {
        return {};
    }
    Q_INVOKABLE void ensureSetup() {
        ++requests;
    }
};

class SettingsStorageFake : public QObject {
    Q_OBJECT
    Q_PROPERTY(qint64 usedSize MEMBER used NOTIFY changed)
    Q_PROPERTY(qint64 maxSize MEMBER max NOTIFY changed)
    Q_PROPERTY(qint64 driveCapacityBytes MEMBER capacity CONSTANT)
    Q_PROPERTY(bool autoDeleteOldest MEMBER autoDelete NOTIFY changed)
public:
    qint64 used = 100;
    qint64 max = 50;
    qint64 capacity = 500;
    bool autoDelete = false;
    int cleanupCalls = 0;
    Q_INVOKABLE void requestCleanup(bool = false) {
        ++cleanupCalls;
    }
signals:
    void changed();
};

class SettingsCaptureCapabilities : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool dmaBufAvailable MEMBER dmaBufAvailable NOTIFY changed)
    Q_PROPERTY(QString recommendedEncoderName MEMBER recommendedEncoderName NOTIFY changed)
    Q_PROPERTY(bool isRecording MEMBER isRecording NOTIFY changed)
public:
    bool dmaBufAvailable = false;
    QString recommendedEncoderName = "nvenc_h264";
    bool isRecording = false;
signals:
    void changed();
};

static bool visibleText(QQuickItem *root, const QString &text) {
    if (!root->isVisible())
        return false;
    if (root->property("text").toString() == text)
        return true;
    for (auto *child : root->childItems())
        if (visibleText(child, text))
            return true;
    return false;
}

TEST(SetupWizardUiTest, SevenPagesNavigateFinishAndSummarizeLibrariesWithoutRefresh) {
    TrophyBackend::SettingsManager settings;
    settings.setVoiceChatApp("discord");
    LibraryUiApp app;
    SetupUiAudio audio;
    SetupUiLibrary library;
    SetupUiHardware hardware;
    SetupUiShortcuts shortcuts;
    LibraryUiBackend detector;
    detector.scanning = true;
    detector.ready = false;
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("settingsManager", &settings);
    engine.rootContext()->setContextProperty("app", &app);
    engine.rootContext()->setContextProperty("audioDeviceEnumerator", &audio);
    engine.rootContext()->setContextProperty("recordingLibrary", &library);
    engine.rootContext()->setContextProperty("hardwareInfo", &hardware);
    engine.rootContext()->setContextProperty("globalShortcuts", &shortcuts);
    engine.rootContext()->setContextProperty("gameDetector", &detector);
    for (const auto *name : {"recordingManager", "storageManager"})
        engine.rootContext()->setContextProperty(name, static_cast<QObject *>(nullptr));
    QStringList errors;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine,
                     [&](const QList<QQmlError> &warnings) {
                         for (const auto &warning : warnings)
                             errors.append(warning.toString());
                     });
    QQmlComponent component(&engine, QUrl::fromLocalFile(WIZARD_QML_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    std::unique_ptr<QObject> wizard(component.create());
    ASSERT_NE(wizard, nullptr) << component.errorString().toStdString();
    auto *item = qobject_cast<QQuickItem *>(wizard.get());
    ASSERT_NE(item, nullptr);
    QQuickWindow window;
    window.resize(900, 760);
    item->setParentItem(window.contentItem());
    window.show();
    QTest::qWait(300);
    auto *stack = findItem(item, "setupWizardSteps");
    auto *next = findItem(item, "wizardNextButton");
    auto *back = findItem(item, "wizardBackButton");
    ASSERT_NE(stack, nullptr);
    ASSERT_NE(next, nullptr);
    ASSERT_NE(back, nullptr);
    EXPECT_EQ(wizard->property("totalSteps").toInt(), 7);
    EXPECT_EQ(stack->property("count").toInt(), 7);
    EXPECT_FALSE(containsText(item, "Game Detection Setup"));
    EXPECT_FALSE(containsText(item, "Refresh"));
    const QStringList titles{"Let's Get Started", "Storage Settings", "Audio Configuration",
                             "Game Libraries",    "Your Hardware",    "Keyboard Shortcuts",
                             "You're All Set!"};
    for (int step = 0; step < titles.size(); ++step) {
        EXPECT_EQ(stack->property("currentIndex").toInt(), step);
        EXPECT_TRUE(visibleText(item, titles[step])) << titles[step].toStdString();
        if (step == 2) {
            auto *voice = findItem(item, "wizardVoiceAppPicker");
            ASSERT_NE(voice, nullptr);
            audio.apps = {QVariantMap{{"name", "Discord live"}, {"binary", "discord"}}};
            emit audio.changed();
            QCoreApplication::processEvents();
            EXPECT_EQ(voice->property("displayText").toString(), "Discord live");
            audio.apps.clear();
            emit audio.changed();
            QCoreApplication::processEvents();
            EXPECT_EQ(voice->property("displayText").toString(), "discord");
            EXPECT_EQ(settings.voiceChatApp(), "discord");
        }
        if (step == 3) {
            EXPECT_TRUE(next->isEnabled()); // Discovery must not block navigation.
            EXPECT_TRUE(visibleText(item, "Scanning local game libraries…"));
            auto *count = findItem(item, "wizardLibraryGameCount");
            ASSERT_NE(count, nullptr);
            EXPECT_EQ(count->property("text").toString(), QString::fromUtf8("…"));
            const auto font = count->property("font").value<QFont>();
            EXPECT_EQ(font.pixelSize(), 80);
            EXPECT_EQ(font.weight(), QFont::ExtraBold);
            detector.scanning = false;
            detector.ready = true;
            emit detector.changed();
            QCoreApplication::processEvents();
            EXPECT_EQ(count->property("text").toString(), "0");
            EXPECT_TRUE(visibleText(
                item, "No supported launcher games found. You can still add games manually."));
            const QVariantMap sharedGame{
                {"name", "Shared Game"},
                {"directory", "/games/shared"},
                {"installation", QStringList{"steam:123", "/games/shared", ""}}};
            auto heroicAlias = sharedGame;
            heroicAlias["name"] = "Different Heroic Title";
            heroicAlias["directory"] = "/games/symlink";
            detector.rows = {
                QVariantMap{{"id", "steam"},
                            {"name", "Steam"},
                            {"detected", true},
                            {"games",
                             QVariantList{sharedGame, QVariantMap{{"name", "Other Game"},
                                                                  {"directory", "/games/other"}}}}},
                QVariantMap{{"id", "heroic"},
                            {"name", "Heroic"},
                            {"detected", true},
                            {"games", QVariantList{heroicAlias}}},
                QVariantMap{{"id", "lutris"},
                            {"name", "Lutris"},
                            {"detected", true},
                            {"games", QVariantList{}}},
                QVariantMap{{"id", "itch"},
                            {"name", "itch.io"},
                            {"detected", true},
                            {"games", QVariantList{}}},
                QVariantMap{{"id", "nile"},
                            {"name", "Nile"},
                            {"detected", false},
                            {"games", QVariantList{}}}};
            emit detector.changed();
            QTest::qWait(50);
            EXPECT_EQ(count->property("text").toString(), "2");
            EXPECT_TRUE(visibleText(item, "Games found in your launcher libraries"));
            for (const auto *id : {"steam", "heroic", "lutris", "itch"}) {
                auto *icon = findItem(item, QString("wizardLauncherIcon_") + id);
                ASSERT_NE(icon, nullptr);
                EXPECT_TRUE(icon->isVisible());
                EXPECT_EQ(icon->property("status").toInt(), 1);
            }
            EXPECT_EQ(findItem(item, "wizardLauncherIcon_nile"), nullptr);
            QPointer<QQuickItem> steamIcon = findItem(item, "wizardLauncherIcon_steam");
            auto *summary = findItem(item, "wizardLibrarySummary");
            ASSERT_NE(summary, nullptr);
            const auto previousSummary = summary->property("text");
            for (int refresh = 0; refresh < 3; ++refresh) {
                detector.scanning = true;
                emit detector.changed();
                QCoreApplication::processEvents();
                EXPECT_EQ(count->property("text").toString(), "2");
                EXPECT_EQ(summary->property("text"), previousSummary);
                ASSERT_FALSE(steamIcon.isNull());
                EXPECT_EQ(findItem(item, "wizardLauncherIcon_steam"), steamIcon.data());
                EXPECT_TRUE(steamIcon->isVisible());
                detector.scanning = false;
                emit detector.changed();
                QCoreApplication::processEvents();
                EXPECT_EQ(findItem(item, "wizardLauncherIcon_steam"), steamIcon.data());
            }
            // Changed results update the visible count and icon set without another
            // navigation action. An unchanged icon set keeps its existing objects.
            auto steam = detector.rows[0].toMap();
            auto games = steam["games"].toList();
            games.append(QVariantMap{{"name", "New Game"}, {"directory", "/games/new"}});
            steam["games"] = games;
            detector.rows[0] = steam;
            emit detector.changed();
            QCoreApplication::processEvents();
            EXPECT_EQ(count->property("text").toString(), "3");
            EXPECT_EQ(findItem(item, "wizardLauncherIcon_steam"), steamIcon.data());
            auto nile = detector.rows[4].toMap();
            nile["detected"] = true;
            detector.rows[4] = nile;
            emit detector.changed();
            QTest::qWait(20);
            auto *nileIcon = findItem(item, "wizardLauncherIcon_nile");
            ASSERT_NE(nileIcon, nullptr);
            EXPECT_TRUE(nileIcon->isVisible());
            EXPECT_EQ(detector.rescans, 0);
            ASSERT_TRUE(QMetaObject::invokeMethod(back, "clicked"));
            QCoreApplication::processEvents();
            EXPECT_EQ(stack->property("currentIndex").toInt(), 2);
            ASSERT_TRUE(QMetaObject::invokeMethod(next, "clicked"));
            QCoreApplication::processEvents();
        }
        ASSERT_TRUE(QMetaObject::invokeMethod(next, "clicked"));
        QCoreApplication::processEvents();
    }
    EXPECT_TRUE(settings.setupCompleted());
    EXPECT_EQ(settings.wizardStep(), 0);
    EXPECT_EQ(shortcuts.requests, 0);
    EXPECT_EQ(audio.refreshes, 0);
    for (const auto &error : errors)
        EXPECT_FALSE(error.contains("ReferenceError") || error.contains("TypeError") ||
                     error.contains("Binding loop") || error.contains("recursive rearrange"))
            << error.toStdString();
}

TEST(GameLibrariesUiTest, ListsMissingLaunchersShowsGamesAndRequestsRefresh) {
    TrophyBackend::SettingsManager settings;
    settings.setVoiceChatApp("discord");
    LibraryUiApp app;
    SetupUiAudio audio;
    LibraryUiBackend backend;
    const QStringList ids{"steam", "heroic", "legendary", "nile", "lutris", "faugus", "itch"};
    for (const auto &id : ids)
        backend.rows.append(
            QVariantMap{{"id", id},
                        {"name", id},
                        {"automatic", true},
                        {"paths", QStringList{}},
                        {"locations", QVariantList{}},
                        {"detected", id == "steam"},
                        {"count", id == "steam" ? 2 : 0},
                        {"games", id == "steam" ? QVariantList{QVariantMap{{"name", "First Game"}},
                                                               QVariantMap{{"name", "Second Game"}}}
                                                : QVariantList{}}});
    auto steam = backend.rows[0].toMap();
    auto steamGames = steam.value("games").toList();
    for (int i = 3; i <= 52; ++i)
        steamGames.append(QVariantMap{{"name", QString("Game %1").arg(i)}});
    steam["games"] = steamGames;
    steam["count"] = 52;
    backend.rows[0] = steam;
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("settingsManager", &settings);
    engine.rootContext()->setContextProperty("gameDetector", &backend);
    engine.rootContext()->setContextProperty("app", &app);
    engine.rootContext()->setContextProperty("audioDeviceEnumerator", &audio);
    for (const auto *name : {"recordingManager", "replayManager", "storageManager",
                             "globalShortcuts", "hardwareInfo", "desktopIntegration"})
        engine.rootContext()->setContextProperty(name, static_cast<QObject *>(nullptr));
    QStringList errors;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine,
                     [&](const QList<QQmlError> &warnings) {
                         for (const auto &warning : warnings)
                             errors.append(warning.toString());
                     });
    QQmlComponent component(&engine, QUrl::fromLocalFile(SETTINGS_QML_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    std::unique_ptr<QObject> page(component.create());
    ASSERT_NE(page, nullptr) << component.errorString().toStdString();
    auto *item = qobject_cast<QQuickItem *>(page.get());
    ASSERT_NE(item, nullptr);
    QQuickWindow window;
    window.resize(1024, 720);
    item->setParentItem(window.contentItem());
    item->setSize(QSizeF(1024, 720));
    window.show();
    auto *card = page->findChild<QObject *>("gameDetectionCard");
    ASSERT_NE(card, nullptr);
    card->setProperty("expanded", true);
    ASSERT_TRUE(
        QMetaObject::invokeMethod(page.get(), "scrollToSection",
                                  Q_ARG(QVariant, QVariant(QStringLiteral("Game Libraries")))));
    QTest::qWait(500);
    EXPECT_FALSE(containsText(item, "Refresh"));
    auto *voice = findItem(item, "settingsVoiceAppPicker");
    EXPECT_TRUE(containsText(
        item, "If a game is not recognized or does not use a supported launcher, start the game, "
              "then use Add Game in the Games tab to add it manually.\n\nDetected means local "
              "metadata was found, not that the launcher is running. An empty game list can mean "
              "no supported launch tasks were found. Trophy does not launch games or modify these "
              "files, and listing a game here does not authorize recording."));
    ASSERT_NE(voice, nullptr);
    audio.apps = {QVariantMap{{"name", "Discord live"}, {"binary", "discord"}}};
    emit audio.changed();
    QCoreApplication::processEvents();
    EXPECT_EQ(voice->property("displayText").toString(), "Discord live");
    EXPECT_EQ(settings.voiceChatApp(), "discord");
    EXPECT_EQ(audio.refreshes, 0);
    QMap<QString, QQuickItem *> cards;
    for (auto *candidate : page->findChildren<QQuickItem *>()) {
        const auto title = candidate->property("sectionTitle").toString();
        if (!title.isEmpty())
            cards.insert(title, candidate);
    }
    const QStringList order{"Video Recording",       "Audio Recording",
                            "Background Clips",      "Game Detection & Libraries",
                            "Keyboard Shortcuts",    "Storage Management",
                            "System Tray",           "Notifications",
                            "Discord Rich Presence", "Customization"};
    for (int i = 1; i < order.size(); ++i) {
        ASSERT_TRUE(cards.contains(order[i - 1]));
        ASSERT_TRUE(cards.contains(order[i]));
        EXPECT_LT(cards[order[i - 1]]->y(), cards[order[i]]->y())
            << order[i - 1].toStdString() << " should precede " << order[i].toStdString();
    }
    EXPECT_FALSE(cards.contains("Game Libraries"));
    auto *libraries = findItem(item, "gameLibrariesSection");
    ASSERT_NE(libraries, nullptr);
    EXPECT_TRUE(containsText(libraries, "Game Libraries"));
    EXPECT_FALSE(libraries->property("expanded").isValid());
    auto *detection = qobject_cast<QQuickItem *>(card);
    ASSERT_NE(detection, nullptr);
    auto *ancestor = libraries->parentItem();
    while (ancestor && ancestor != detection)
        ancestor = ancestor->parentItem();
    EXPECT_EQ(ancestor, detection);
    EXPECT_LT(libraries->mapToItem(detection, QPointF()).y(), detection->height());
    EXPECT_TRUE(QMetaObject::invokeMethod(
        page.get(), "scrollToSection",
        Q_ARG(QVariant, QVariant(QStringLiteral("Game Detection & Libraries")))));
    QCoreApplication::processEvents();
    EXPECT_TRUE(card->property("expanded").toBool());
    auto *table = findItem(item, "gameLibrariesTable");
    ASSERT_NE(table, nullptr);
    EXPECT_LT(table->height(), 98 + 52 * ids.size());
    auto *refresh = page->findChild<QObject *>("rescanGameLibrariesButton");
    ASSERT_NE(refresh, nullptr);
    EXPECT_TRUE(refresh->property("enabled").toBool());
    // Real pointer clicks (rather than emitting clicked()) exercise the popup's
    // close policy, which is what made the opener toggle visibly fail. The
    // expanded card is taller than the viewport, so scroll the settings flickable
    // first to keep every clicked button on screen.
    auto ensureVisible = [](QQuickItem *target) {
        QQuickItem *scrollItem = target ? target->parentItem() : nullptr;
        while (scrollItem && !scrollItem->property("contentY").isValid())
            scrollItem = scrollItem->parentItem();
        if (!scrollItem)
            return;
        const qreal top = target->mapToItem(scrollItem, QPointF(0, 0)).y();
        const qreal bottom = top + target->height();
        if (top >= 4 && bottom <= scrollItem->height() - 4)
            return;
        const qreal contentY = scrollItem->property("contentY").toReal();
        const qreal maxY =
            qMax<qreal>(0, scrollItem->property("contentHeight").toReal() - scrollItem->height());
        scrollItem->setProperty("contentY", qBound<qreal>(0, contentY + top - 8, maxY));
        QTest::qWait(400);
    };
    auto clickItem = [&window, &ensureVisible](QQuickItem *target) {
        ASSERT_NE(target, nullptr);
        ensureVisible(target);
        const QPoint pos =
            target->mapToScene(QPointF(target->width() / 2, target->height() / 2)).toPoint();
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, pos);
        QTest::qWait(180);
    };
    for (const auto &id : ids) {
        auto *icon = findItem(item, id + "LibraryIcon");
        ASSERT_NE(icon, nullptr);
        EXPECT_EQ(icon->width(), 24);
        EXPECT_EQ(icon->height(), 24);
        EXPECT_EQ(icon->property("status").toInt(), 1); // Image.Ready
        EXPECT_TRUE(icon->property("source").toUrl().toString().startsWith("qrc:/icons/"));
        auto *dropdown = findItem(item, id + "DetectedGamesDropdown");
        ASSERT_NE(dropdown, nullptr) << id.toStdString() << "\n" << errors.join('\n').toStdString();
        auto *indicator = findItem(item, id + "LibraryStatusIndicator");
        ASSERT_NE(indicator, nullptr);
        auto *status = findItem(item, id + "LibraryStatus");
        ASSERT_NE(status, nullptr);
        EXPECT_EQ(indicator->size(), QSizeF(8, 8));
        EXPECT_NEAR(indicator->y() + indicator->height() / 2, status->y() + status->height() / 2,
                    1);
        EXPECT_EQ(indicator->property("color").value<QColor>().alpha(), id == "steam" ? 255 : 0);
        auto *popup = dropdown->findChild<QObject *>(id + "DetectedGamesPopup");
        ASSERT_NE(popup, nullptr);
        clickItem(dropdown);
        EXPECT_TRUE(popup->property("visible").toBool());
        auto *popupContent = popup->property("contentItem").value<QQuickItem *>();
        ASSERT_NE(popupContent, nullptr);
        auto *list = findItem(popupContent, id + "DetectedGamesList");
        ASSERT_NE(list, nullptr);
        EXPECT_EQ(list->property("count").toInt(), id == "steam" ? 52 : 0);
        EXPECT_TRUE(
            containsText(popupContent, id == "steam" ? "First Game" : "No usable games detected"));
        if (id == "steam") {
            EXPECT_TRUE(containsText(popupContent, "Second Game"));
            EXPECT_LE(list->height(), 260);
            ASSERT_TRUE(QMetaObject::invokeMethod(list, "positionViewAtEnd"));
            QTest::qWait(100);
            EXPECT_TRUE(containsText(popupContent, "Game 52"));
        }
        clickItem(dropdown);
        EXPECT_FALSE(popup->property("visible").toBool())
            << "a second click should close the popup";
        clickItem(dropdown);
        EXPECT_TRUE(popup->property("visible").toBool()) << "a third click should reopen the popup";
        QTest::keyClick(&window, Qt::Key_Escape);
        QTest::qWait(180);
        EXPECT_FALSE(popup->property("visible").toBool());
        auto *locations = findItem(item, id + "LibraryLocationsButton");
        ASSERT_NE(locations, nullptr);
        clickItem(locations);
        auto *locationPopup = locations->findChild<QObject *>(id + "LibraryLocationsPopup");
        ASSERT_NE(locationPopup, nullptr);
        EXPECT_TRUE(locationPopup->property("visible").toBool());
        clickItem(locations);
        EXPECT_FALSE(locationPopup->property("visible").toBool())
            << "clicking Manage again should close its popup instead of reopening it";
        clickItem(locations);
        EXPECT_TRUE(locationPopup->property("visible").toBool())
            << "clicking Manage should reopen the closed popup";
        auto *locationContent = locationPopup->property("contentItem").value<QQuickItem *>();
        ASSERT_NE(locationContent, nullptr);
        if (id == "steam") {
            auto *automatic = findItem(locationContent, id + "LibraryAutomaticSwitch");
            ASSERT_NE(automatic, nullptr);
            automatic->setProperty("checked", false);
            ASSERT_TRUE(QMetaObject::invokeMethod(automatic, "toggled"));
            QCoreApplication::processEvents();
            EXPECT_EQ(backend.automaticLauncher, "steam");
            EXPECT_FALSE(backend.automatic);
            EXPECT_TRUE(locationPopup->property("visible").toBool());
        }
        QMetaObject::invokeMethod(locationPopup, "close");
    }
    EXPECT_EQ(missingLaunchers(item), ids.size() - 1);
    ASSERT_TRUE(QMetaObject::invokeMethod(refresh, "clicked"));
    QCoreApplication::processEvents();
    EXPECT_EQ(backend.rescans, 1);
    EXPECT_FALSE(refresh->property("enabled").toBool());
    backend.scanning = false;
    auto heroic = backend.rows[1].toMap();
    heroic["detected"] = true;
    heroic["count"] = 1;
    heroic["games"] = QVariantList{QVariantMap{{"name", "Newly Installed Game"}}};
    backend.rows[1] = heroic;
    emit backend.changed();
    QCoreApplication::processEvents();
    auto *updated = findItem(item, "heroicDetectedGamesDropdown");
    ASSERT_NE(updated, nullptr);
    ASSERT_TRUE(QMetaObject::invokeMethod(updated, "clicked"));
    QTest::qWait(180);
    auto *updatedPopup = updated->findChild<QObject *>("heroicDetectedGamesPopup");
    ASSERT_NE(updatedPopup, nullptr);
    auto *updatedContent = updatedPopup->property("contentItem").value<QQuickItem *>();
    ASSERT_NE(updatedContent, nullptr);
    auto *updatedList = findItem(updatedContent, "heroicDetectedGamesList");
    ASSERT_NE(updatedList, nullptr);
    EXPECT_EQ(updatedList->property("count").toInt(), 1);
    EXPECT_TRUE(containsText(updatedContent, "Newly Installed Game"));
    EXPECT_TRUE(updatedPopup->property("visible").toBool());
    QMetaObject::invokeMethod(updatedPopup, "close");
    EXPECT_TRUE(refresh->property("enabled").toBool());
    auto faugus = backend.rows[5].toMap();
    faugus["detected"] = true;
    faugus["count"] = 0;
    faugus["locations"] = QVariantList{
        QVariantMap{{"path", "/config/faugus-launcher"}, {"status", "Detected"}, {"count", 0}}};
    backend.rows[5] = faugus;
    emit backend.changed();
    QCoreApplication::processEvents();
    auto *faugusStatus = findItem(item, "faugusLibraryStatus");
    auto *faugusIndicator = findItem(item, "faugusLibraryStatusIndicator");
    auto *faugusGames = findItem(item, "faugusDetectedGamesDropdown");
    ASSERT_NE(faugusStatus, nullptr);
    ASSERT_NE(faugusIndicator, nullptr);
    ASSERT_NE(faugusGames, nullptr);
    EXPECT_EQ(faugusStatus->property("text").toString(), "Detected");
    EXPECT_EQ(faugusIndicator->property("color").value<QColor>().alpha(), 255);
    EXPECT_TRUE(containsText(faugusGames, "0"));
    ASSERT_TRUE(QMetaObject::invokeMethod(faugusGames, "clicked"));
    QTest::qWait(180);
    auto *faugusPopup = faugusGames->findChild<QObject *>("faugusDetectedGamesPopup");
    ASSERT_NE(faugusPopup, nullptr);
    auto *faugusContent = faugusPopup->property("contentItem").value<QQuickItem *>();
    ASSERT_NE(faugusContent, nullptr);
    EXPECT_TRUE(containsText(faugusContent, "No usable games detected"));
    QMetaObject::invokeMethod(faugusPopup, "close");
    for (int i = 0; i < backend.rows.size(); ++i) {
        auto row = backend.rows[i].toMap();
        row["detected"] = true;
        row["count"] = 0;
        row["games"] = QVariantList{};
        row["locations"] = QVariantList{
            QVariantMap{{"path", "/config/launcher"}, {"status", "Detected"}, {"count", 0}}};
        backend.rows[i] = row;
    }
    emit backend.changed();
    QCoreApplication::processEvents();
    for (const auto &id : ids) {
        auto *status = findItem(item, id + "LibraryStatus");
        auto *games = findItem(item, id + "DetectedGamesDropdown");
        ASSERT_NE(status, nullptr);
        ASSERT_NE(games, nullptr);
        EXPECT_EQ(status->property("text").toString(), "Detected");
        EXPECT_TRUE(containsText(games, "0"));
    }
    item->setWidth(640);
    window.resize(640, 720);
    QTest::qWait(100);
    auto *statusHeader = findItem(table, "libraryStatusColumnHeader");
    ASSERT_NE(statusHeader, nullptr);
    for (const auto &id : ids) {
        auto *button = findItem(item, id + "LibraryLocationsButton");
        ASSERT_NE(button, nullptr);
        EXPECT_LE(button->mapToItem(table, QPointF(button->width(), 0)).x(), table->width());
        auto *indicator = findItem(table, id + "LibraryStatusIndicator");
        ASSERT_NE(indicator, nullptr);
        EXPECT_NEAR(indicator->mapToItem(table, QPointF()).x(),
                    statusHeader->mapToItem(table, QPointF()).x(), 1);
    }
    if (!qEnvironmentVariableIsEmpty("TROPHY_LIBRARY_UI_SCREENSHOT"))
        window.grabWindow().save(qEnvironmentVariable("TROPHY_LIBRARY_UI_SCREENSHOT"));
    for (const auto &error : errors)
        EXPECT_FALSE(error.contains("ReferenceError") || error.contains("TypeError") ||
                     error.contains("Binding loop") || error.contains("recursive rearrange"))
            << error.toStdString();
}

TEST(InformationUiTest, LoadsFeatureCardsAndCreditLinksWithoutDependingOnCopy) {
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("recordingManager", static_cast<QObject *>(nullptr));
    QStringList warnings;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&](const QList<QQmlError> &errors) {
        for (const auto &error : errors)
            warnings.append(error.toString());
    });
    QQmlComponent component(&engine, QUrl::fromLocalFile(INFO_QML_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    std::unique_ptr<QObject> page(component.create());
    ASSERT_NE(page, nullptr) << component.errorString().toStdString();
    const auto features = page->findChildren<QObject *>("infoFeature");
    const auto credits = page->findChildren<QObject *>("infoCredit");
    ASSERT_FALSE(features.isEmpty());
    ASSERT_FALSE(credits.isEmpty());
    const auto verifyStructure = [&] {
        for (auto *feature : features) {
            EXPECT_FALSE(feature->property("title").toString().trimmed().isEmpty());
            EXPECT_FALSE(feature->property("description").toString().trimmed().isEmpty());
            const auto icon = feature->property("iconSource").toUrl();
            EXPECT_TRUE(icon.isValid() && !icon.isEmpty());
        }
        int links = 0;
        for (auto *credit : credits) {
            QTextDocument document;
            document.setHtml(credit->property("text").toString());
            EXPECT_FALSE(document.toPlainText().trimmed().isEmpty());
            for (auto block = document.begin(); block.isValid(); block = block.next()) {
                for (auto it = block.begin(); !it.atEnd(); ++it) {
                    const auto format = it.fragment().charFormat();
                    if (!format.isAnchor())
                        continue;
                    const QUrl link(format.anchorHref());
                    EXPECT_TRUE(link.isValid() && !link.host().isEmpty());
                    EXPECT_TRUE(link.scheme() == "https" || link.scheme() == "http");
                    ++links;
                }
            }
        }
        EXPECT_GT(links, 0);
    };
    verifyStructure();

    // Editorial changes and translations must not be a CI contract. Exercise
    // different copy on the real components without changing their structure.
    for (auto *feature : features) {
        feature->setProperty("title", QStringLiteral("Reworded feature heading"));
        feature->setProperty("description", QStringLiteral("A revised feature description."));
    }
    for (auto *credit : credits)
        credit->setProperty(
            "text",
            QStringLiteral(
                "Reworded acknowledgment: <a href=\"https://example.org/project\">Project</a>"));
    verifyStructure();
    EXPECT_TRUE(warnings.isEmpty()) << warnings.join('\n').toStdString();
}

TEST(InformationUiTest, ShowsArchPackageInstallMethod) {
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("recordingManager", static_cast<QObject *>(nullptr));
    engine.rootContext()->setContextProperty(
        "installKind", static_cast<int>(TrophyBackend::InstallKind::ArchPackage));
    QQmlComponent component(&engine, QUrl::fromLocalFile(INFO_QML_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    std::unique_ptr<QObject> page(component.create());
    auto *item = qobject_cast<QQuickItem *>(page.get());
    ASSERT_NE(item, nullptr) << component.errorString().toStdString();
    EXPECT_TRUE(containsText(item, "Install method: Arch package"));
}

TEST(InformationUiTest, ArchUpdateCommandsRequireChoosingTheGitHubPackage) {
    if (QSysInfo::buildCpuArchitecture() != QStringLiteral("x86_64"))
        GTEST_SKIP() << "The published Arch package targets x86_64";
    for (const auto &owner : {QString("trophy-recorder"), QString("trophy-recorder-bin")}) {
        TrophyBackend::UpdateChecker updates;
        updates.setInstallKind(TrophyBackend::InstallKind::ArchPackage);
        updates.setArchPackageName(owner);
        updates.setForceFakeUpdate(true);
        TrophyBackend::UpdateInstaller installer;
        LibraryUiApp app;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty("app", &app);
        engine.rootContext()->setContextProperty("updateChecker", &updates);
        engine.rootContext()->setContextProperty("updateInstaller", &installer);
        engine.rootContext()->setContextProperty("recordingManager",
                                                 static_cast<QObject *>(nullptr));
        engine.rootContext()->setContextProperty(
            "installKind", static_cast<int>(TrophyBackend::InstallKind::ArchPackage));
        QQmlComponent component(&engine, QUrl::fromLocalFile(INFO_QML_FILE));
        ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
        QQuickWindow window;
        std::unique_ptr<QObject> page(component.create());
        auto *item = qobject_cast<QQuickItem *>(page.get());
        ASSERT_NE(item, nullptr) << component.errorString().toStdString();
        item->setParentItem(window.contentItem());
        window.show();
        updates.checkNow();
        auto *action = findItem(item, "updateAction");
        auto *dialog = page->findChild<QObject *>("updateConfirmation");
        ASSERT_NE(action, nullptr);
        ASSERT_NE(dialog, nullptr);
        EXPECT_FALSE(page->property("showUpdateDialog").toBool());
        const bool offersRelease = owner == "trophy-recorder";
        EXPECT_EQ(action->isVisible(), offersRelease);
        if (!offersRelease) {
            EXPECT_TRUE(visibleText(item, "Update trophy-recorder-bin with your usual AUR helper "
                                          "or rebuild it from an updated AUR checkout."));
            EXPECT_FALSE(dialog->property("confirmEnabled").toBool());
            continue;
        }
        EXPECT_TRUE(visibleText(item,
                                "If you installed Trophy from the AUR, update it with your "
                                "usual AUR helper or rebuild it from an updated AUR checkout."));
        EXPECT_EQ(action->property("text").toString(), "Use GitHub package…");
        ASSERT_TRUE(QMetaObject::invokeMethod(action, "clicked"));
        EXPECT_TRUE(page->property("showUpdateDialog").toBool());
        EXPECT_TRUE(dialog->property("warningMessage")
                        .toString()
                        .contains("sudo pacman -U ./Trophy-99.0.0-x86_64.pkg.tar.zst"));
        EXPECT_TRUE(dialog->property("confirmEnabled").toBool());
        ASSERT_TRUE(QMetaObject::invokeMethod(dialog, "accept"));
        EXPECT_EQ(app.archUpdateRequests, 1);

        // A later release can be missing the native asset. Clear the
        // confirmation and hide the action rather than retaining the old file.
        ASSERT_TRUE(QMetaObject::invokeMethod(action, "clicked"));
        emit updates.checkFinished(true, "v100.0.0", "https://example.com/release");
        emit updates.detailsReady({}, {}, {});
        EXPECT_FALSE(page->property("showUpdateDialog").toBool());
        EXPECT_FALSE(action->isVisible());
        EXPECT_TRUE(
            visibleText(item, "This release has no compatible package for your installation."));
    }
}

TEST(SettingsPageUiTest, AutoCleanupConfirmationIsSingleShotAndBackendSynchronised) {
    TrophyBackend::SettingsManager settings;
    settings.setAutoDeleteOldest(false);
    SettingsStorageFake storage;
    LibraryUiApp app;
    SetupUiAudio audio;
    LibraryUiBackend backend;
    QObject::connect(&settings, &TrophyBackend::SettingsManager::autoDeleteOldestChanged, &storage,
                     [&] { storage.autoDelete = settings.autoDeleteOldest(); });
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("settingsManager", &settings);
    engine.rootContext()->setContextProperty("storageManager", &storage);
    engine.rootContext()->setContextProperty("gameDetector", &backend);
    engine.rootContext()->setContextProperty("app", &app);
    engine.rootContext()->setContextProperty("audioDeviceEnumerator", &audio);
    for (const auto *name : {"recordingManager", "replayManager", "globalShortcuts", "hardwareInfo",
                             "desktopIntegration"})
        engine.rootContext()->setContextProperty(name, static_cast<QObject *>(nullptr));
    QStringList errors;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine,
                     [&](const QList<QQmlError> &warnings) {
                         for (const auto &warning : warnings)
                             errors.append(warning.toString());
                     });
    QQmlComponent component(&engine, QUrl::fromLocalFile(SETTINGS_QML_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    std::unique_ptr<QObject> page(component.create());
    ASSERT_NE(page, nullptr) << component.errorString().toStdString();
    auto *item = qobject_cast<QQuickItem *>(page.get());
    ASSERT_NE(item, nullptr);
    QQuickWindow window;
    window.resize(1024, 720);
    item->setParentItem(window.contentItem());
    item->setSize(QSizeF(1024, 720));
    window.show();
    QTest::qWait(50);

    auto *toggle = findItem(item, "storageAutoCleanupSwitch");
    auto *dialog = page->findChild<QObject *>("storageLimitConfirmDialog");
    ASSERT_NE(toggle, nullptr);
    ASSERT_NE(dialog, nullptr);
    EXPECT_FALSE(settings.autoDeleteOldest());
    EXPECT_FALSE(toggle->property("checked").toBool());
    EXPECT_FALSE(dialog->property("visible").toBool());

    QQuickItem *storageCard = nullptr;
    for (auto *candidate : item->findChildren<QQuickItem *>()) {
        if (candidate->property("sectionTitle").toString() == "Storage Management") {
            storageCard = candidate;
            break;
        }
    }
    ASSERT_NE(storageCard, nullptr);
    storageCard->setProperty("expanded", true);
    const auto enable = [&] {
        ASSERT_TRUE(QMetaObject::invokeMethod(
            page.get(), "scrollToSection",
            Q_ARG(QVariant, QVariant(QStringLiteral("Storage Management")))));
        QTest::qWait(500);
        const QPoint pos =
            toggle->mapToScene(QPointF(toggle->width() / 2, toggle->height() / 2)).toPoint();
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, pos);
        QTest::qWait(30);
    };
    enable();
    EXPECT_TRUE(dialog->property("visible").toBool());
    EXPECT_TRUE(page->property("autoCleanupConfirmPending").toBool());
    EXPECT_FALSE(settings.autoDeleteOldest());
    EXPECT_EQ(storage.cleanupCalls, 0);

    ASSERT_TRUE(QMetaObject::invokeMethod(dialog, "reject"));
    QTest::qWait(150);
    EXPECT_FALSE(dialog->property("visible").toBool());
    EXPECT_FALSE(page->property("autoCleanupConfirmPending").toBool());
    EXPECT_FALSE(settings.autoDeleteOldest());
    EXPECT_FALSE(toggle->property("checked").toBool());
    EXPECT_EQ(storage.cleanupCalls, 0);

    enable();
    EXPECT_TRUE(dialog->property("visible").toBool());
    EXPECT_TRUE(page->property("autoCleanupConfirmPending").toBool());
    ASSERT_TRUE(QMetaObject::invokeMethod(dialog, "accept"));
    QTest::qWait(150);
    EXPECT_FALSE(dialog->property("visible").toBool());
    EXPECT_FALSE(page->property("autoCleanupConfirmPending").toBool());
    EXPECT_TRUE(settings.autoDeleteOldest());
    EXPECT_TRUE(toggle->property("checked").toBool());
    EXPECT_EQ(storage.cleanupCalls, 1);
    EXPECT_TRUE(errors.isEmpty()) << errors.join('\n').toStdString();

    // Backend changes and programmatic switch updates are display state only;
    // neither may reopen confirmation or invoke another cleanup.
    settings.setAutoDeleteOldest(false);
    QTest::qWait(20);
    EXPECT_FALSE(toggle->property("checked").toBool());
    settings.setAutoDeleteOldest(true);
    QTest::qWait(20);
    EXPECT_TRUE(toggle->property("checked").toBool());
    toggle->setProperty("checked", false);
    toggle->setProperty("checked", true);
    QTest::qWait(20);
    EXPECT_FALSE(dialog->property("visible").toBool());
    EXPECT_FALSE(page->property("autoCleanupConfirmPending").toBool());
    EXPECT_EQ(storage.cleanupCalls, 1);
    EXPECT_TRUE(errors.isEmpty()) << errors.join('\n').toStdString();
}

TEST(SettingsPageUiTest, DmaBufSwitchHonorsAvailabilityWithoutChangingPreference) {
    TrophyBackend::SettingsManager settings;
    settings.setUseDmaBuf(true);
    SettingsCaptureCapabilities capture;
    LibraryUiApp app;
    SetupUiAudio audio;
    LibraryUiBackend backend;
    QQmlEngine engine;
    auto *context = engine.rootContext();
    context->setContextProperty("settingsManager", &settings);
    context->setContextProperty("gameDetector", &backend);
    context->setContextProperty("app", &app);
    context->setContextProperty("audioDeviceEnumerator", &audio);
    context->setContextProperty("hardwareInfo", &capture);
    context->setContextProperty("recordingManager", &capture);
    for (const auto *name :
         {"replayManager", "storageManager", "globalShortcuts", "desktopIntegration"})
        context->setContextProperty(name, static_cast<QObject *>(nullptr));

    QQmlComponent component(&engine, QUrl::fromLocalFile(SETTINGS_QML_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    std::unique_ptr<QObject> page(component.create());
    auto *item = qobject_cast<QQuickItem *>(page.get());
    ASSERT_NE(item, nullptr) << component.errorString().toStdString();
    QQuickWindow window;
    window.resize(1200, 1000);
    item->setParentItem(window.contentItem());
    item->setSize(QSizeF(window.size()));
    window.show();

    auto *row = findItem(item, "settingsDmaBufOption");
    auto *toggle = findItem(item, "settingsDmaBufSwitch");
    ASSERT_NE(row, nullptr);
    ASSERT_NE(toggle, nullptr);
    ASSERT_TRUE(QMetaObject::invokeMethod(
        item, "scrollToSection", Q_ARG(QVariant, QVariant(QStringLiteral("Video Recording")))));
    QTest::qWait(500);
    ASSERT_TRUE(toggle->isVisible());
    QSignalSpy writes(&settings, &TrophyBackend::SettingsManager::useDmaBufChanged);
    const auto checked = [&] { return toggle->property("checked").toBool(); };
    const auto clickToggle = [&] {
        const auto point =
            toggle->mapToScene(QPointF(toggle->width() / 2, toggle->height() / 2)).toPoint();
        ASSERT_TRUE(QRect(QPoint(), window.size()).contains(point));
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, point);
    };

    EXPECT_FALSE(row->isEnabled());
    EXPECT_FALSE(toggle->isEnabled());
    EXPECT_TRUE(checked());
    clickToggle();
    EXPECT_TRUE(settings.useDmaBuf());
    EXPECT_TRUE(writes.isEmpty());

    ASSERT_TRUE(capture.setProperty("dmaBufAvailable", true));
    EXPECT_TRUE(toggle->isEnabled());
    EXPECT_TRUE(checked());
    EXPECT_TRUE(writes.isEmpty());
    clickToggle();
    EXPECT_FALSE(settings.useDmaBuf());
    EXPECT_FALSE(checked());
    EXPECT_EQ(writes.size(), 1);

    ASSERT_TRUE(capture.setProperty("dmaBufAvailable", false));
    EXPECT_FALSE(toggle->isEnabled());
    EXPECT_FALSE(checked());
    EXPECT_EQ(writes.size(), 1);
    settings.setUseDmaBuf(true);
    EXPECT_TRUE(checked());
    EXPECT_EQ(writes.size(), 2);
    ASSERT_TRUE(capture.setProperty("dmaBufAvailable", true));

    settings.setEncoder("x264");
    EXPECT_FALSE(toggle->isEnabled());
    settings.setEncoder("auto");
    ASSERT_TRUE(capture.setProperty("recommendedEncoderName", QStringLiteral("x264")));
    EXPECT_FALSE(toggle->isEnabled());
    ASSERT_TRUE(capture.setProperty("recommendedEncoderName", QStringLiteral("nvenc_h264")));
    EXPECT_TRUE(toggle->isEnabled());
    ASSERT_TRUE(capture.setProperty("isRecording", true));
    EXPECT_FALSE(toggle->isEnabled());
    ASSERT_TRUE(capture.setProperty("isRecording", false));
    EXPECT_TRUE(toggle->isEnabled());
    context->setContextProperty("hardwareInfo", static_cast<QObject *>(nullptr));
    EXPECT_FALSE(toggle->isEnabled());
    EXPECT_TRUE(checked());
    EXPECT_EQ(writes.size(), 2);
}

TEST(SettingsPageUiTest, WheelScrollStepsAndSectionJumpsAnimate) {
    TrophyBackend::SettingsManager settings;
    LibraryUiApp app;
    SetupUiAudio audio;
    LibraryUiBackend backend;
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("settingsManager", &settings);
    engine.rootContext()->setContextProperty("gameDetector", &backend);
    engine.rootContext()->setContextProperty("app", &app);
    engine.rootContext()->setContextProperty("audioDeviceEnumerator", &audio);
    for (const auto *name : {"recordingManager", "replayManager", "storageManager",
                             "globalShortcuts", "hardwareInfo", "desktopIntegration"})
        engine.rootContext()->setContextProperty(name, static_cast<QObject *>(nullptr));
    QStringList errors;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine,
                     [&](const QList<QQmlError> &warnings) {
                         for (const auto &warning : warnings)
                             errors.append(warning.toString());
                     });
    QQmlComponent component(&engine, QUrl::fromLocalFile(SETTINGS_QML_FILE));
    ASSERT_TRUE(component.isReady()) << component.errorString().toStdString();
    std::unique_ptr<QObject> page(component.create());
    ASSERT_NE(page, nullptr) << component.errorString().toStdString();
    auto *item = qobject_cast<QQuickItem *>(page.get());
    ASSERT_NE(item, nullptr);
    QQuickWindow window;
    window.resize(1024, 720);
    item->setParentItem(window.contentItem());
    item->setSize(QSizeF(1024, 720));
    window.show();
    QTest::qWait(50);
    auto *flick = findItem(item, "settingsFlick");
    ASSERT_NE(flick, nullptr);
    // Install the application-wide normalizer that main() also uses; without it
    // Qt animates these writes and the assertions below would see partial moves.
    TrophyBackend::WheelScrollNormalizer::install();
    // The empty gutter left of the settings cards is part of the Flickable.
    const QPointF gutter = flick->mapToScene(QPointF(4, flick->height() / 2));
    const qreal step = QGuiApplication::styleHints()->wheelScrollLines() * 24.0;
    // Each wheel event adds its rotation-derived distance and the normalizer
    // glides there (one 110 ms ease-out per step). A `Behavior on contentY`
    // would animate every event separately, which is exactly what throttles
    // high-resolution wheels.
    QTest::wheelEvent(&window, gutter, QPoint(0, -120));
    QTest::qWait(250);
    EXPECT_NEAR(flick->property("contentY").toReal(), step, 0.5);
    QTest::wheelEvent(&window, gutter, QPoint(0, -15));
    QTest::qWait(250);
    EXPECT_NEAR(flick->property("contentY").toReal(), step + step / 8.0, 0.5);
    // Section jumps keep their animation through the explicit animation.
    ASSERT_TRUE(QMetaObject::invokeMethod(
        page.get(), "scrollToSection", Q_ARG(QVariant, QVariant(QStringLiteral("Customization")))));
    QCoreApplication::processEvents();
    auto *animation = page->findChild<QObject *>("sectionScrollAnimation");
    ASSERT_NE(animation, nullptr);
    ASSERT_TRUE(animation->property("running").toBool());
    const qreal destination = animation->property("to").toReal();
    EXPECT_GT(destination, step);
    // Expanding the target section grows contentHeight, which re-targets the
    // animation once the expansion finishes, so wait for the settled final run.
    qreal lastContentY = -1.0;
    bool settled = false;
    for (int i = 0; i < 60 && !settled; ++i) {
        QTest::qWait(50);
        const qreal contentY = flick->property("contentY").toReal();
        settled = !animation->property("running").toBool() && qAbs(contentY - lastContentY) < 0.01;
        lastContentY = contentY;
    }
    EXPECT_TRUE(settled);
    EXPECT_NEAR(flick->property("contentY").toReal(), animation->property("to").toReal(), 1.0);
    EXPECT_TRUE(errors.isEmpty()) << errors.join('\n').toStdString();
}

int main(int argc, char **argv) {
    // These cases construct a real SettingsManager, which saves on destruction;
    // keep that write inside a throwaway XDG tree instead of ~/.config/trophy.
    TrophyTest::isolateConfigDirs();
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    QGuiApplication app(argc, argv);
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
#include "test_GameLibrariesUi.moc"
