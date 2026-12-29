/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "settings/SettingsManager.h"

#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <gtest/gtest.h>

#include <memory>

class PresenceUiApp : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool vulkanLayerRegistered READ no CONSTANT)
    Q_PROPERTY(bool glShimAvailable READ no CONSTANT)
    Q_PROPERTY(bool trayAvailable READ no CONSTANT)
public:
    bool no() const {
        return false;
    }
    Q_INVOKABLE bool isEncoderAvailable(const QString &) const {
        return true;
    }
};

TEST(DiscordPresenceUiTest, DefaultsEnablementUserIntentAndReset) {
    QTemporaryDir config;
    ASSERT_TRUE(config.isValid());
    const auto oldConfig = qgetenv("XDG_CONFIG_HOME");
    qputenv("XDG_CONFIG_HOME", config.path().toUtf8());
    {
        TrophyBackend::SettingsManager settings;
        PresenceUiApp app;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty("settingsManager", &settings);
        engine.rootContext()->setContextProperty("app", &app);
        for (const auto *name : {"recordingManager", "replayManager", "storageManager",
                                 "audioDeviceEnumerator", "globalShortcuts", "hardwareInfo"})
            engine.rootContext()->setContextProperty(name, static_cast<QObject *>(nullptr));
        QStringList errors;
        QObject::connect(&engine, &QQmlEngine::warnings, &engine,
                         [&](const QList<QQmlError> &warnings) {
                             for (const auto &warning : warnings)
                                 errors << warning.toString();
                         });
        QQmlComponent component(&engine, QUrl::fromLocalFile(SETTINGS_QML_FILE));
        std::unique_ptr<QObject> page(component.create());
        ASSERT_NE(page, nullptr) << component.errorString().toStdString();
        auto *pageItem = qobject_cast<QQuickItem *>(page.get());
        ASSERT_NE(pageItem, nullptr);
        QQuickWindow window;
        window.resize(1024, 900);
        pageItem->setParentItem(window.contentItem());
        pageItem->setSize(QSizeF(window.size()));
        window.show();
        auto *master = page->findChild<QObject *>("discordPresenceSwitch");
        auto *names = page->findChild<QQuickItem *>("discordGameNamesSwitch");
        auto *idle = page->findChild<QQuickItem *>("discordIdleSwitch");
        ASSERT_NE(master, nullptr);
        ASSERT_NE(names, nullptr);
        ASSERT_NE(idle, nullptr);
        auto *namesRow = page->findChild<QObject *>("discordGameNamesRow");
        auto *idleRow = page->findChild<QObject *>("discordIdleRow");
        ASSERT_NE(namesRow, nullptr);
        ASSERT_NE(idleRow, nullptr);
        const auto effectiveOpacity = [](const QQuickItem *item) {
            qreal opacity = 1.0;
            for (; item; item = item->parentItem())
                opacity *= item->opacity();
            return opacity;
        };
        const auto checkHelp = [&](QObject *row) {
            const auto text = row->property("help").toString();
            ASSERT_FALSE(text.isEmpty());
            QQuickItem *help = nullptr;
            for (auto *item : row->findChildren<QQuickItem *>()) {
                if (item->property("text").toString() == text) {
                    help = item;
                    break;
                }
            }
            ASSERT_NE(help, nullptr);
            EXPECT_TRUE(help->isVisible());
            EXPECT_DOUBLE_EQ(effectiveOpacity(help), 1.0);
        };
        const auto center = [](const QQuickItem *toggle) {
            return toggle->mapToScene(QPointF(toggle->width() / 2, toggle->height() / 2)).toPoint();
        };
        const QRect viewport(QPoint(0, 0), window.size());
        const auto click = [&](QQuickItem *toggle) {
            ASSERT_TRUE(viewport.contains(center(toggle)));
            QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, center(toggle));
        };
        QSignalSpy nameWrites(&settings,
                              &TrophyBackend::SettingsManager::discordShowGameNamesChanged);
        QSignalSpy idleWrites(&settings,
                              &TrophyBackend::SettingsManager::discordShowWhenIdleChanged);
        const auto expectDisabled = [&](bool gameNames, bool whenIdle) {
            EXPECT_FALSE(names->isEnabled());
            EXPECT_FALSE(idle->isEnabled());
            EXPECT_DOUBLE_EQ(effectiveOpacity(names), 0.5);
            EXPECT_DOUBLE_EQ(effectiveOpacity(idle), 0.5);
            checkHelp(namesRow);
            checkHelp(idleRow);
            nameWrites.clear();
            idleWrites.clear();
            click(names);
            click(idle);
            EXPECT_TRUE(nameWrites.isEmpty());
            EXPECT_TRUE(idleWrites.isEmpty());
            EXPECT_EQ(settings.discordShowGameNames(), gameNames);
            EXPECT_EQ(settings.discordShowWhenIdle(), whenIdle);
            EXPECT_EQ(names->property("checked").toBool(), gameNames);
            EXPECT_EQ(idle->property("checked").toBool(), whenIdle);
        };
        EXPECT_FALSE(master->property("checked").toBool());
        ASSERT_TRUE(QMetaObject::invokeMethod(page.get(), "scrollToSection",
                                              Q_ARG(QVariant, QVariant("Discord Rich Presence"))));
        QTest::qWait(500);
        expectDisabled(true, false);
        // Explicit activation writes preferences; normal binding refreshes do not.
        master->setProperty("checked", true);
        ASSERT_TRUE(QMetaObject::invokeMethod(master, "toggled"));
        EXPECT_TRUE(settings.discordPresenceEnabled());
        EXPECT_DOUBLE_EQ(effectiveOpacity(names), 1.0);
        EXPECT_DOUBLE_EQ(effectiveOpacity(idle), 1.0);
        EXPECT_TRUE(names->isEnabled());
        EXPECT_TRUE(idle->isEnabled());
        click(names);
        click(idle);
        EXPECT_EQ(nameWrites.size(), 1);
        EXPECT_EQ(idleWrites.size(), 1);
        EXPECT_FALSE(settings.discordShowGameNames());
        EXPECT_TRUE(settings.discordShowWhenIdle());
        settings.setDiscordPresenceEnabled(false);
        EXPECT_FALSE(master->property("checked").toBool());
        expectDisabled(false, true);
        settings.resetToDefaults();
        EXPECT_FALSE(master->property("checked").toBool());
        EXPECT_TRUE(names->property("checked").toBool());
        EXPECT_FALSE(idle->property("checked").toBool());
        for (const auto &error : errors)
            EXPECT_FALSE(error.contains("ReferenceError") || error.contains("TypeError") ||
                         error.contains("discord", Qt::CaseInsensitive))
                << error.toStdString();
    }
    if (oldConfig.isNull())
        qunsetenv("XDG_CONFIG_HOME");
    else
        qputenv("XDG_CONFIG_HOME", oldConfig);
}

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    QGuiApplication app(argc, argv);
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

#include "test_DiscordPresenceUi.moc"
