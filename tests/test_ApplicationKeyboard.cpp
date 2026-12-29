/*
 * Trophy - Game recording and clipping
 * Copyright (C) 2026
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "core/Application.h"
#include "detection/GameDetectionService.h"
#include "library/RecordingLibrary.h"

#include <QAccessible>
#include <QDir>
#include <QFile>
#include <QJSValue>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <gtest/gtest.h>

namespace {

QString recordingsPath;
bool hasMediaFixtures = false;

bool prepareMedia() {
    const auto ffmpeg = QStandardPaths::findExecutable("ffmpeg");
    if (ffmpeg.isEmpty())
        return true;

    QProcess encoder;
    const auto firstPath = recordingsPath + "/Fixture_2026-12-29_10-00-01.mkv";
    encoder.start(ffmpeg, {"-nostdin", "-loglevel", "error", "-f", "lavfi", "-i",
                           "color=c=steelblue:s=320x180:r=15:d=35", "-c:v", "mpeg4", firstPath});
    if (!encoder.waitForFinished(30000) || encoder.exitCode() != 0) {
        qWarning() << encoder.errorString() << encoder.readAllStandardError();
        return false;
    }

    for (int second = 2; second <= 20; ++second) {
        const auto path =
            recordingsPath +
            QString("/Fixture_2026-12-29_10-00-%1.mkv").arg(second, 2, 10, QLatin1Char('0'));
        if (!QFile::copy(firstPath, path))
            return false;
    }
    hasMediaFixtures = true;
    return true;
}

bool prepareSettings(const QString &home) {
    recordingsPath = home + "/recordings";
    if (!QDir().mkpath(recordingsPath) || !QDir().mkpath(home + "/config/trophy"))
        return false;

    const QJsonObject settings = {
        {"detection", QJsonObject{{"setupCompleted", true}, {"autoDetect", false}}},
        {"general", QJsonObject{{"globalShortcuts", false},
                                {"instantReplay", false},
                                {"minimizeToTray", false},
                                {"updateCheck", false}}},
        {"storage", QJsonObject{{"recordingsPath", recordingsPath}, {"autoDelete", false}}},
    };
    QFile file(home + "/config/trophy/settings.json");
    const auto data = QJsonDocument(settings).toJson();
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

class ApplicationKeyboardTest : public ::testing::Test {
protected:
    void SetUp() override {
        for (auto *candidate : QGuiApplication::topLevelWindows()) {
            if (candidate->property("currentPage").isValid()) {
                window = qobject_cast<QQuickWindow *>(candidate);
                break;
            }
        }
        ASSERT_NE(window, nullptr);
        window->resize(1240, 750);
        window->show();
        window->requestActivate();
        ASSERT_TRUE(QTest::qWaitFor([&] { return window->isActive(); }));
        player = qmlContext(window)->objectForName("playerPage");
        settings = qmlContext(window)->objectForName("settingsPage");
        ASSERT_NE(player, nullptr);
        ASSERT_NE(settings, nullptr);
    }

    QQuickItem *findItem(const char *name) const {
        return window->findChild<QQuickItem *>(name);
    }

    void press(Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) const {
        QTest::keyClick(window, key, modifiers);
        QCoreApplication::processEvents();
    }

    void click(QQuickItem *item, Qt::KeyboardModifiers modifiers = Qt::NoModifier) const {
        QTest::mouseClick(
            window, Qt::LeftButton, modifiers,
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
        QCoreApplication::processEvents();
    }

    bool playerVisible() const {
        return player->property("visible").toBool();
    }

    double position() const {
        return player->property("playPosition").toDouble();
    }

    bool playing() const {
        return player->property("playRunning").toBool();
    }

    QQuickItem *recordingsView() const {
        auto *loader = findItem("libraryView");
        return loader ? loader->property("item").value<QQuickItem *>() : nullptr;
    }

    static bool descendsFrom(QQuickItem *item, QQuickItem *ancestor) {
        for (; item; item = item->parentItem()) {
            if (item == ancestor)
                return true;
        }
        return false;
    }

    QQuickWindow *window = nullptr;
    QObject *player = nullptr;
    QObject *settings = nullptr;
};

TEST_F(ApplicationKeyboardTest, PlayerShortcutsFollowTheOverlayAndRespectControlFocus) {
    if (!hasMediaFixtures)
        GTEST_SKIP() << "ffmpeg is needed to create the playback fixture";

    auto *filter = findItem("libraryFilterButton");
    auto *video = findItem("playerVideo");
    auto *timeline = findItem("playerTimelinePosition");
    auto *seekButton = findItem("playerSeekForwardButton");
    ASSERT_TRUE(filter && video && timeline && seekButton);
    filter->forceActiveFocus(Qt::TabFocusReason);
    ASSERT_TRUE(QMetaObject::invokeMethod(
        window, "openPlayer",
        Q_ARG(QVariant, recordingsPath + "/Fixture_2026-12-29_10-00-01.mkv")));
    ASSERT_TRUE(QTest::qWaitFor([&] { return timeline->isEnabled() && playing(); }));
    EXPECT_EQ(window->activeFocusItem(), video);
    EXPECT_FALSE(filter->isEnabled());

    press(Qt::Key_Space);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !playing(); }));
    const double beforeSeek = position();
    press(Qt::Key_Right);
    EXPECT_NEAR(position(), beforeSeek + 10000, 100);

    timeline->forceActiveFocus(Qt::TabFocusReason);
    const double beforeTimelineSeek = position();
    press(Qt::Key_Left);
    EXPECT_NEAR(position(), beforeTimelineSeek - 1000, 100);
    press(Qt::Key_Space);
    ASSERT_TRUE(QTest::qWaitFor([&] { return playing(); }));
    press(Qt::Key_Space);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !playing(); }));
    const double beforePointerSeek = position();
    click(timeline);
    EXPECT_GT(qAbs(position() - beforePointerSeek), 1000);

    ASSERT_TRUE(QMetaObject::invokeMethod(player, "toggleClipMode"));
    auto *clipStart = findItem("playerTimelineClipStart");
    auto *clipEnd = findItem("playerTimelineClipEnd");
    ASSERT_TRUE(clipStart && clipEnd && clipStart->isEnabled() && clipEnd->isEnabled());
    clipStart->forceActiveFocus(Qt::TabFocusReason);
    press(Qt::Key_Right);
    EXPECT_EQ(player->property("clipStartMs").toDouble(), 100);
    const auto handlePoint =
        clipStart->mapToScene(QPointF(clipStart->width() / 2, clipStart->height() / 2)).toPoint();
    const auto movedPoint = handlePoint + QPoint(35, 0);
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, handlePoint);
    QTest::mouseMove(window, movedPoint);
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, movedPoint);
    EXPECT_GT(player->property("clipStartMs").toDouble(), 100);
    press(Qt::Key_Space);
    ASSERT_TRUE(QTest::qWaitFor([&] { return playing(); }));
    press(Qt::Key_Space);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !playing(); }));
    press(Qt::Key_Tab);
    EXPECT_EQ(window->activeFocusItem(), clipEnd);
    press(Qt::Key_Home);
    EXPECT_GE(player->property("clipEndMs").toDouble(),
              player->property("clipStartMs").toDouble() + 500);
    press(Qt::Key_End);

    seekButton->forceActiveFocus(Qt::TabFocusReason);
    const double beforeButton = position();
    press(Qt::Key_Space);
    EXPECT_NEAR(position(), beforeButton + 10000, 100);
    EXPECT_FALSE(playing());

    click(video);
    ASSERT_TRUE(QTest::qWaitFor([&] { return playing(); }));
    EXPECT_EQ(window->activeFocusItem(), video);
    player->setProperty("playerFullscreen", true);
    press(Qt::Key_Escape);
    EXPECT_FALSE(player->property("playerFullscreen").toBool());
    EXPECT_TRUE(playerVisible());
    press(Qt::Key_Escape);
    EXPECT_FALSE(playerVisible());
    EXPECT_EQ(window->activeFocusItem(), filter);
}

TEST_F(ApplicationKeyboardTest, RecordingsUseOneTabStopAndNavigateBothLayouts) {
    if (!hasMediaFixtures)
        GTEST_SKIP() << "ffmpeg is needed to create recording fixtures";

    auto *filter = findItem("libraryFilterButton");
    auto *listButton = findItem("libraryListButton");
    auto *gridButton = findItem("libraryGridButton");
    ASSERT_TRUE(filter && listButton && gridButton);
    ASSERT_TRUE(QTest::qWaitFor([&] {
        auto *view = recordingsView();
        return view && view->property("count").toInt() == 20;
    }));

    auto *startupView = recordingsView();
    window->contentItem()->forceActiveFocus(Qt::TabFocusReason);
    press(Qt::Key_Tab); // Search already draws a focus border.
    int outlinedStops = 0;
    for (int step = 0; step < 16; ++step) {
        press(Qt::Key_Tab);
        auto *focused = window->activeFocusItem();
        ASSERT_NE(focused, nullptr);
        if (descendsFrom(focused, startupView))
            break;
        auto *outline = focused->findChild<QQuickItem *>("shellKeyboardFocusOutline");
        ASSERT_NE(outline, nullptr) << focused->metaObject()->className();
        EXPECT_TRUE(outline->isVisible());
        EXPECT_EQ(QQmlProperty::read(outline, "border.width").toInt(), 2);
        ++outlinedStops;
    }
    EXPECT_TRUE(descendsFrom(window->activeFocusItem(), startupView));
    EXPECT_EQ(outlinedStops, 11);

    int selectedIndex = 0;
    for (bool listLayout : {true, false}) {
        click(listLayout ? listButton : gridButton);
        auto *view = recordingsView();
        ASSERT_NE(view, nullptr);
        press(Qt::Key_F6);
        ASSERT_TRUE(descendsFrom(window->activeFocusItem(), view));
        filter->forceActiveFocus(Qt::TabFocusReason);
        press(Qt::Key_Tab);
        ASSERT_TRUE(descendsFrom(window->activeFocusItem(), view));
        EXPECT_EQ(view->property("currentIndex").toInt(), selectedIndex);
        const auto currentOutline = [view] {
            auto *current = view->property("currentItem").value<QQuickItem *>();
            return current ? current->findChild<QQuickItem *>("recordingKeyboardOutline") : nullptr;
        };
        auto *entryOutline = currentOutline();
        ASSERT_NE(entryOutline, nullptr);
        ASSERT_TRUE(entryOutline->isVisible());
        EXPECT_EQ(QQmlProperty::read(entryOutline, "border.width").toInt(), 3);
        const auto frame = window->grabWindow();
        const auto edge = entryOutline->mapToScene(QPointF(entryOutline->width() / 2, 1));
        const auto pixel = (edge * frame.devicePixelRatio()).toPoint();
        ASSERT_TRUE(frame.rect().contains(pixel));
        EXPECT_EQ(frame.pixelColor(pixel),
                  QQmlProperty::read(entryOutline, "border.color").value<QColor>());
        auto *fade = findItem("libraryBottomFade");
        ASSERT_NE(fade, nullptr);
        EXPECT_FALSE(fade->isVisible());
        if (!listLayout) {
            const int columns = qRound(view->width() / view->property("cellWidth").toDouble());
            if (columns > 1) {
                const bool right = selectedIndex % columns < columns - 1;
                press(right ? Qt::Key_Right : Qt::Key_Left);
                EXPECT_EQ(view->property("currentIndex").toInt(), selectedIndex + (right ? 1 : -1));
            }
        }
        press(Qt::Key_Down);
        EXPECT_GT(view->property("currentIndex").toInt(), selectedIndex);
        for (int down = 0; down < 6; ++down)
            press(Qt::Key_Down);
        EXPECT_TRUE(QTest::qWaitFor([&] { return view->property("contentY").toDouble() > 50; }));
        selectedIndex = view->property("currentIndex").toInt();
        auto *outline = currentOutline();
        ASSERT_NE(outline, nullptr);
        EXPECT_TRUE(outline->isVisible());
        EXPECT_FALSE(fade->isVisible());

        press(Qt::Key_Tab);
        EXPECT_FALSE(descendsFrom(window->activeFocusItem(), view));
        EXPECT_FALSE(outline->isVisible());
        press(Qt::Key_Backtab, Qt::ShiftModifier);
        EXPECT_TRUE(descendsFrom(window->activeFocusItem(), view));
        press(Qt::Key_Return);
        EXPECT_TRUE(playerVisible());
        press(Qt::Key_Escape);
        EXPECT_FALSE(playerVisible());
        EXPECT_TRUE(descendsFrom(window->activeFocusItem(), view));
        while (view->property("currentIndex").toInt() > (listLayout ? 1 : 0)) {
            const int before = view->property("currentIndex").toInt();
            press(Qt::Key_Up);
            if (view->property("currentIndex").toInt() == before)
                break;
        }
        selectedIndex = view->property("currentIndex").toInt();
    }

    auto *view = recordingsView();
    ASSERT_TRUE(QTest::qWaitFor([&] { return view->property("contentY").toDouble() < 5; }));
    auto *current = view->property("currentItem").value<QQuickItem *>();
    ASSERT_NE(current, nullptr);
    click(current);
    EXPECT_TRUE(playerVisible());
    press(Qt::Key_Escape);
    EXPECT_FALSE(playerVisible());
    auto *selection = current->findChild<QQuickItem *>("gridSelection");
    ASSERT_NE(selection, nullptr);
    const auto center =
        selection->mapToScene(QPointF(selection->width() / 2, selection->height() / 2));
    QTest::mouseMove(window, center.toPoint());
    ASSERT_TRUE(QTest::qWaitFor([&] { return selection->isVisible(); }));
    click(selection);
    EXPECT_EQ(window->property("selectedRecordings").value<QJSValue>().toVariant().toList().size(),
              1);
    EXPECT_FALSE(playerVisible());

    filter->forceActiveFocus(Qt::TabFocusReason);
    for (int action = 0; action < 3; ++action) {
        press(Qt::Key_Tab);
        auto *focused = window->activeFocusItem();
        ASSERT_NE(focused, nullptr);
        auto *outline = focused->findChild<QQuickItem *>("shellKeyboardFocusOutline");
        ASSERT_NE(outline, nullptr);
        EXPECT_TRUE(outline->isVisible());
    }
    press(Qt::Key_Tab);
    ASSERT_TRUE(descendsFrom(window->activeFocusItem(), view));

    auto *library = window->property("recordingLibrary").value<TrophyBackend::RecordingLibrary *>();
    ASSERT_NE(library, nullptr);
    library->setSearchQuery("NO_MATCHING_FIXTURE");
    ASSERT_TRUE(QTest::qWaitFor([&] { return view->property("count").toInt() == 0; }));
    press(Qt::Key_Return);
    EXPECT_FALSE(playerVisible());
    press(Qt::Key_Tab);
    EXPECT_FALSE(descendsFrom(window->activeFocusItem(), view));
    EXPECT_FALSE(view->activeFocusOnTab());
    library->setSearchQuery({});
    ASSERT_TRUE(QTest::qWaitFor([&] { return view->property("count").toInt() == 20; }));
    library->setSortOrder(TrophyBackend::RecordingLibrary::OldestFirst);
    library->removeRecording(recordingsPath + "/Fixture_2026-12-29_10-00-01.mkv");
    ASSERT_TRUE(QTest::qWaitFor([&] { return view->property("count").toInt() == 19; }));
    EXPECT_TRUE(view->activeFocusOnTab());
    filter->forceActiveFocus(Qt::TabFocusReason);
    for (int step = 0; step < 8 && !descendsFrom(window->activeFocusItem(), view); ++step)
        press(Qt::Key_Tab);
    ASSERT_TRUE(descendsFrom(window->activeFocusItem(), view));
    EXPECT_GE(view->property("currentIndex").toInt(), 0);
    EXPECT_LT(view->property("currentIndex").toInt(), 19);
    press(Qt::Key_Return);
    EXPECT_TRUE(playerVisible());
    EXPECT_NE(player->property("filePath").toString(),
              recordingsPath + "/Fixture_2026-12-29_10-00-01.mkv");
    press(Qt::Key_Escape);

    auto *edit = findItem("editRecordingSettingsButton");
    ASSERT_NE(edit, nullptr);
    edit->forceActiveFocus(Qt::TabFocusReason);
    auto *editOutline = edit->findChild<QQuickItem *>("shellKeyboardFocusOutline");
    ASSERT_NE(editOutline, nullptr);
    EXPECT_TRUE(editOutline->isVisible());
    auto *primary = findItem("primaryAudioMeter");
    ASSERT_NE(primary, nullptr);
    press(Qt::Key_Tab);
    ASSERT_TRUE(descendsFrom(window->activeFocusItem(), primary));
    for (int meter = 0; meter < 3; ++meter) {
        auto *focused = window->activeFocusItem();
        ASSERT_NE(focused, nullptr);
        auto *outline = focused->findChild<QQuickItem *>("shellKeyboardFocusOutline");
        ASSERT_NE(outline, nullptr);
        EXPECT_TRUE(outline->isVisible());
        EXPECT_EQ(QQmlProperty::read(outline, "border.width").toInt(), 2);
        if (meter == 0) {
            const bool wasMuted = primary->property("muted").toBool();
            press(Qt::Key_Space);
            EXPECT_NE(primary->property("muted").toBool(), wasMuted);
        }
        press(Qt::Key_Tab);
    }
}

TEST_F(ApplicationKeyboardTest, SettingsTraversalFollowsVisualSectionsAndReverses) {
    window->setProperty("currentPage", 2);
    auto *flick = findItem("settingsFlick");
    ASSERT_NE(flick, nullptr);
    auto *content = flick->property("contentItem").value<QQuickItem *>();
    ASSERT_NE(content, nullptr);
    const auto name = [](QQuickItem *item) {
        auto *accessible = QAccessible::queryAccessibleInterface(item);
        return accessible ? accessible->text(QAccessible::Name) : QString();
    };
    const QStringList expected = {
        "Video Recording",       "Audio Recording",
        "Background Clips",      "Game Detection & Libraries",
        "Keyboard Shortcuts",    "Storage Management",
        "System Tray",           "Notifications",
        "Discord Rich Presence", "Customization",
        "Troubleshooters",
    };
    QQuickItem *first = nullptr;
    for (auto *header : flick->findChildren<QQuickItem *>("settingsSectionHeader")) {
        if (name(header) == expected.first()) {
            first = header;
            break;
        }
    }
    ASSERT_NE(first, nullptr);
    first->forceActiveFocus(Qt::TabFocusReason);
    press(Qt::Key_Space);
    EXPECT_EQ(window->activeFocusItem(), first);
    ASSERT_TRUE(QTest::qWaitFor([&] {
        auto *fps = findItem("recordingFrameRate");
        return fps && fps->isVisible();
    }));
    QTest::qWait(400);

    QStringList headers;
    QList<QQuickItem *> chain;
    bool visitedFps = false;
    for (int i = 0; i < 80 && descendsFrom(window->activeFocusItem(), content); ++i) {
        auto *focused = window->activeFocusItem();
        chain.append(focused);
        if (focused->objectName() == "settingsSectionHeader")
            headers.append(name(focused));
        visitedFps |= focused->objectName() == "recordingFps60";
        EXPECT_NE(focused->objectName(), "settingsDmaBufSwitch");
        EXPECT_NE(focused->objectName(), "audioCaptureMode");
        EXPECT_TRUE(focused->isVisible() && focused->isEnabled());
        EXPECT_TRUE(QTest::qWaitFor([&] {
            const double y = focused->mapToItem(flick, QPointF{}).y();
            return y >= -1 && y + focused->height() <= flick->height() + 1;
        }));
        press(Qt::Key_Tab);
    }
    EXPECT_TRUE(visitedFps);
    EXPECT_EQ(headers, expected);
    EXPECT_GT(flick->property("contentY").toDouble(), 0);
    for (auto item = chain.crbegin(); item != chain.crend(); ++item) {
        press(Qt::Key_Backtab, Qt::ShiftModifier);
        ASSERT_EQ(window->activeFocusItem(), *item);
    }
    EXPECT_NEAR(flick->property("contentY").toDouble(), 0, 1);

    press(Qt::Key_Space);
    EXPECT_EQ(window->activeFocusItem(), first);
    press(Qt::Key_Tab);
    EXPECT_EQ(name(window->activeFocusItem()), "Audio Recording");
    press(Qt::Key_Backtab, Qt::ShiftModifier);
    EXPECT_EQ(window->activeFocusItem(), first);
    click(first);
    EXPECT_TRUE(QTest::qWaitFor([&] { return findItem("recordingFrameRate")->isVisible(); }));
}

TEST_F(ApplicationKeyboardTest, GamesRowsAndProcessPickerHaveKeyboardNavigation) {
    auto *detector =
        window->property("gameDetector").value<TrophyBackend::GameDetectionService *>();
    ASSERT_NE(detector, nullptr);
    for (int i = 0; i < 18; ++i) {
        ASSERT_TRUE(detector->addCustomGame(QString("keyboard-fixture-%1").arg(i),
                                            QString("Keyboard fixture %1").arg(i), false));
    }
    detector->setGameFilterText("Keyboard fixture");
    window->setProperty("currentPage", 1);
    auto *games = findItem("gamesList");
    ASSERT_NE(games, nullptr);
    ASSERT_TRUE(QTest::qWaitFor([&] { return games->property("count").toInt() == 18; }));

    press(Qt::Key_F6);
    ASSERT_TRUE(descendsFrom(window->activeFocusItem(), games));
    const int initialIndex = games->property("currentIndex").toInt();
    for (int i = 0; i < 12; ++i)
        press(Qt::Key_Down);
    EXPECT_EQ(games->property("currentIndex").toInt(), initialIndex + 12);
    EXPECT_TRUE(QTest::qWaitFor([&] { return games->property("contentY").toDouble() > 0; }));
    auto *selected = games->property("currentItem").value<QQuickItem *>();
    ASSERT_NE(selected, nullptr);
    auto *outline = selected->findChild<QQuickItem *>("gameRowFocusOutline");
    ASSERT_NE(outline, nullptr);
    EXPECT_TRUE(outline->isVisible());

    press(Qt::Key_Return);
    ASSERT_NE(window->activeFocusItem(), nullptr);
    EXPECT_EQ(window->activeFocusItem()->objectName(), "promptPole");
    press(Qt::Key_Tab);
    ASSERT_NE(window->activeFocusItem(), nullptr);
    EXPECT_EQ(window->activeFocusItem()->objectName(), "blockPole");
    press(Qt::Key_Backtab, Qt::ShiftModifier);
    ASSERT_NE(window->activeFocusItem(), nullptr);
    EXPECT_EQ(window->activeFocusItem()->objectName(), "promptPole");
    press(Qt::Key_Tab);
    press(Qt::Key_Tab);
    ASSERT_NE(window->activeFocusItem(), nullptr);
    EXPECT_EQ(window->activeFocusItem()->objectName(), "forgetGameButton");
    for (int i = 0; i < 5 && descendsFrom(window->activeFocusItem(), games); ++i)
        press(Qt::Key_Tab);
    EXPECT_FALSE(descendsFrom(window->activeFocusItem(), games));

    press(Qt::Key_F6);
    ASSERT_TRUE(descendsFrom(window->activeFocusItem(), games));
    press(Qt::Key_Left);
    ASSERT_TRUE(QTest::qWaitFor([&] { return games->property("count").toInt() == 1; }));
    press(Qt::Key_Right);
    ASSERT_TRUE(QTest::qWaitFor([&] { return games->property("count").toInt() == 18; }));

    auto *dialog = window->findChild<QObject *>("addGameDialog");
    ASSERT_NE(dialog, nullptr);
    ASSERT_TRUE(QMetaObject::invokeMethod(dialog, "open"));
    ASSERT_TRUE(QTest::qWaitFor([&] { return dialog->property("opened").toBool(); }));
    dialog->setProperty(
        "allProcesses",
        QVariantList{
            QVariantMap{{"title", "Fixture first"}, {"pid", 100}, {"likelyApplication", true}},
            QVariantMap{{"title", "Fixture second"}, {"pid", 200}, {"likelyApplication", true}}});
    auto *processes = findItem("gameProcessList");
    auto *showAll = findItem("showAllProcessesSwitch");
    ASSERT_TRUE(processes && showAll);
    ASSERT_TRUE(QTest::qWaitFor([&] { return processes->property("count").toInt() == 2; }));
    showAll->forceActiveFocus(Qt::TabFocusReason);
    press(Qt::Key_Tab);
    ASSERT_TRUE(descendsFrom(window->activeFocusItem(), processes));
    press(Qt::Key_Down);
    press(Qt::Key_Return);
    const auto picked = dialog->property("pickedProcess");
    const auto value =
        picked.canConvert<QJSValue>() ? picked.value<QJSValue>().toVariant() : picked;
    EXPECT_EQ(value.toMap().value("title").toString(), "Fixture second");
    press(Qt::Key_Escape);
    EXPECT_TRUE(QTest::qWaitFor([&] { return !dialog->property("opened").toBool(); }));
}

TEST_F(ApplicationKeyboardTest, InfoPageActionsAreReachableAndScrolledIntoView) {
    window->setProperty("currentPage", 3);
    auto *updates = findItem("checkForUpdatesLink");
    ASSERT_NE(updates, nullptr);
    ASSERT_TRUE(updates->isVisible() && updates->isEnabled());
    updates->forceActiveFocus(Qt::TabFocusReason);
    press(Qt::Key_Tab);
    auto *link = window->activeFocusItem();
    ASSERT_NE(link, nullptr);
    EXPECT_EQ(link->objectName(), "infoFooterLink");
    auto *outline = link->findChild<QQuickItem *>("shellKeyboardFocusOutline");
    ASSERT_NE(outline, nullptr);
    EXPECT_EQ(QQmlProperty::read(outline, "border.width").toInt(), 2);
    const auto y = link->mapToScene(QPointF{}).y();
    EXPECT_GE(y, 0);
    EXPECT_LE(y + link->height(), window->height());
    press(Qt::Key_Backtab, Qt::ShiftModifier);
    EXPECT_EQ(window->activeFocusItem(), updates);
}

TEST_F(ApplicationKeyboardTest, ArrowKeysMoveKeyboardFocusBetweenButtons) {
    auto *grid = findItem("libraryGridButton");
    auto *list = findItem("libraryListButton");
    auto *filter = findItem("libraryFilterButton");
    ASSERT_TRUE(grid && list && filter);

    grid->forceActiveFocus(Qt::TabFocusReason);
    press(Qt::Key_Right);
    EXPECT_EQ(window->activeFocusItem(), list);
    press(Qt::Key_Right);
    EXPECT_EQ(window->activeFocusItem(), filter);
    press(Qt::Key_Left);
    EXPECT_EQ(window->activeFocusItem(), list);
    press(Qt::Key_Backtab, Qt::ShiftModifier);
    EXPECT_EQ(window->activeFocusItem(), grid);

    window->setProperty("currentPage", 2);
    window->grabWindow();
    auto *flick = findItem("settingsFlick");
    ASSERT_NE(flick, nullptr);
    const auto headerName = [](QQuickItem *item) {
        auto *accessible = QAccessible::queryAccessibleInterface(item);
        return accessible ? accessible->text(QAccessible::Name) : QString{};
    };
    QQuickItem *video = nullptr;
    for (auto *header : flick->findChildren<QQuickItem *>("settingsSectionHeader")) {
        if (headerName(header) == "Video Recording") {
            video = header;
            break;
        }
    }
    ASSERT_NE(video, nullptr);
    video->forceActiveFocus(Qt::TabFocusReason);
    press(Qt::Key_Down);
    EXPECT_EQ(headerName(window->activeFocusItem()), "Audio Recording");
    press(Qt::Key_Up);
    EXPECT_EQ(window->activeFocusItem(), video);
}

TEST_F(ApplicationKeyboardTest, SetupWizardKeepsKeyboardFocusAboveTheDashboard) {
    auto *preferences = window->property("settingsManager").value<QObject *>();
    auto *wizard = findItem("setupWizard");
    auto *filter = findItem("libraryFilterButton");
    ASSERT_TRUE(preferences && wizard && filter);
    filter->forceActiveFocus(Qt::TabFocusReason);
    ASSERT_TRUE(preferences->setProperty("setupCompleted", false));
    ASSERT_TRUE(QTest::qWaitFor([&] { return wizard->isVisible(); }));
    ASSERT_TRUE(QTest::qWaitFor([&] { return descendsFrom(window->activeFocusItem(), wizard); }));
    EXPECT_FALSE(filter->isEnabled());
    for (int step = 0; step < 5; ++step) {
        press(Qt::Key_Tab);
        EXPECT_TRUE(descendsFrom(window->activeFocusItem(), wizard));
        press(Qt::Key_Backtab, Qt::ShiftModifier);
        EXPECT_TRUE(descendsFrom(window->activeFocusItem(), wizard));
    }
    ASSERT_TRUE(preferences->setProperty("setupCompleted", true));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !wizard->isVisible() && filter->isEnabled(); }));
}

} // namespace

int main(int argc, char **argv) {
    QTemporaryDir home;
    if (!home.isValid() || !prepareSettings(home.path()))
        return 2;

    qputenv("HOME", home.path().toUtf8());
    for (const auto *kind : {"CONFIG", "CACHE", "DATA", "STATE", "RUNTIME"}) {
        const QString path = home.filePath(QString::fromLatin1(kind).toLower());
        if (!QDir().mkpath(path) ||
            !QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
            return 2;
        const QByteArray variable =
            QByteArray(kind) == "RUNTIME" ? "XDG_RUNTIME_DIR" : QByteArray("XDG_") + kind + "_HOME";
        qputenv(variable, path.toUtf8());
    }
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    qputenv("QT_QUICK_CONTROLS_STYLE", "Fusion");
    qputenv("XDG_SESSION_TYPE", "wayland");
    qputenv("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=" + home.filePath("no-system-bus").toUtf8());
    qputenv("PIPEWIRE_REMOTE", "trophy-keyboard-test-no-audio");
    qunsetenv("PIPEWIRE_RUNTIME_DIR");

    TrophyBackend::Application app(argc, argv);
    testing::InitGoogleTest(&argc, argv);
    if (!prepareMedia() || !app.initialize())
        return 2;
    return RUN_ALL_TESTS();
}
