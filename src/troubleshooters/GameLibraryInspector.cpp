/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "troubleshooters/GameLibraryInspector.h"

#include "detection/GameDetectionService.h"

#include <QFileInfo>
#include <QMap>
#include <QSet>

#include <algorithm>

namespace TrophyBackend {
namespace {

// Same identity rule the detection service uses to merge aliases: the worker's
// canonical installation list when present, then the Steam app id, then the
// entry itself so a missing identity can never collapse unrelated games.
QStringList identityOf(const QVariantMap &game) {
    const auto installation = game.value(QStringLiteral("installation")).toStringList();
    if (!installation.isEmpty())
        return installation;
    const auto steamId = game.value(QStringLiteral("steamId")).toUInt();
    if (steamId)
        return {QStringLiteral("steam"), QString::number(steamId)};
    return {game.value(QStringLiteral("name")).toString(),
            game.value(QStringLiteral("directory")).toString(),
            game.value(QStringLiteral("winePrefix")).toString()};
}

void appendUnique(QStringList &values, const QString &value) {
    if (!value.isEmpty() && !values.contains(value))
        values.append(value);
}

QString titleOf(const QStringList &names, const QStringList &executables,
                const QStringList &directories) {
    for (const auto &name : names)
        if (!name.isEmpty())
            return name;
    for (const auto &executable : executables)
        if (!executable.isEmpty())
            return QFileInfo(executable).fileName();
    for (const auto &directory : directories)
        if (!directory.isEmpty())
            return QFileInfo(directory).fileName();
    return {};
}

struct Group {
    QStringList names, sources, directories, executables, prefixes, productIds;
    QList<uint> steamIds;
    QStringList installation;
    bool bootstrap = false, runtimeTool = false;
    int entries = 0;
};

} // namespace

GameLibraryInspector::GameLibraryInspector(QObject *parent) : QObject(parent) {}

void GameLibraryInspector::setDetectionService(GameDetectionService *service) {
    if (m_service == service)
        return;
    if (m_service)
        m_service->disconnect(this);
    m_service = service;
    if (m_service) {
        connect(m_service, &GameDetectionService::gameCatalogueChanged, this,
                &GameLibraryInspector::refreshFromService);
        connect(m_service, &GameDetectionService::gameLibrariesChanged, this,
                &GameLibraryInspector::refreshFromService);
        connect(m_service, &GameDetectionService::librariesScanningChanged, this,
                &GameLibraryInspector::refreshFromService);
    }
    refreshFromService();
}

void GameLibraryInspector::refreshFromService() {
    if (!m_service)
        return;
    m_catalogue = m_service->gameCatalogue();
    m_scanning = m_service->librariesScanning();
    m_ready = m_service->gameLibrariesReady();
    emit changed();
}

void GameLibraryInspector::setCatalogue(const QVariantList &catalogue) {
    m_catalogue = catalogue;
    emit changed();
}

void GameLibraryInspector::setScanning(bool scanning) {
    m_scanning = scanning;
    emit changed();
}

void GameLibraryInspector::setReady(bool ready) {
    m_ready = ready;
    emit changed();
}

QVariantMap GameLibraryInspector::summary() const {
    QSet<QByteArray> games;
    for (const auto &value : m_catalogue) {
        QString key;
        for (const auto &part : identityOf(value.toMap()))
            key += part + QChar(0x1f);
        games.insert(key.toUtf8());
    }
    return {{QStringLiteral("entries"), int(m_catalogue.size())},
            {QStringLiteral("games"), games.size()}};
}

QString GameLibraryInspector::summaryText() const {
    if (!m_ready) {
        return m_scanning ? tr("Scanning launcher metadata…")
                          : tr("Waiting for the first library scan…");
    }
    const auto counts = summary();
    const int games = counts.value(QStringLiteral("games")).toInt();
    const int entries = counts.value(QStringLiteral("entries")).toInt();
    QString text;
    if (games == 0) {
        text = tr("No games in the internal library catalogue");
    } else if (games == entries) {
        text = games == 1 ? tr("1 game in the internal library catalogue")
                          : tr("%1 games in the internal library catalogue").arg(games);
    } else {
        text = tr("%1 games in the internal library catalogue (%2 metadata entries merged)")
                   .arg(games)
                   .arg(entries);
    }
    return m_scanning ? tr("%1 · rescanning").arg(text) : text;
}

QVariantList GameLibraryInspector::rows() const {
    QMap<QStringList, Group> groups;
    for (const auto &value : m_catalogue) {
        const auto game = value.toMap();
        auto &group = groups[identityOf(game)];
        ++group.entries;
        appendUnique(group.names, game.value(QStringLiteral("name")).toString());
        appendUnique(group.directories, game.value(QStringLiteral("directory")).toString());
        appendUnique(group.executables, game.value(QStringLiteral("executable")).toString());
        appendUnique(group.prefixes, game.value(QStringLiteral("winePrefix")).toString());
        appendUnique(group.productIds, game.value(QStringLiteral("productId")).toString());
        for (const auto &source : game.value(QStringLiteral("sources")).toStringList())
            appendUnique(group.sources, source);
        const auto steamId = game.value(QStringLiteral("steamId")).toUInt();
        if (steamId && !group.steamIds.contains(steamId))
            group.steamIds.append(steamId);
        group.bootstrap = group.bootstrap || game.value(QStringLiteral("bootstrap")).toBool();
        group.runtimeTool = group.runtimeTool || game.value(QStringLiteral("runtimeTool")).toBool();
        if (group.installation.isEmpty())
            group.installation = identityOf(game);
    }

    QList<QPair<QString, QVariantMap>> entries;
    entries.reserve(groups.size());
    for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
        const auto &group = it.value();
        const auto title = titleOf(group.names, group.executables, group.directories);
        QVariantList fields;
        const auto add = [&fields](const QString &label, const QString &value) {
            if (!value.isEmpty())
                fields.append(QVariantMap{{QStringLiteral("label"), label},
                                          {QStringLiteral("value"), value}});
        };
        add(tr("Source"), group.sources.join(QStringLiteral(", ")));
        QStringList steamIds;
        for (const auto steamId : group.steamIds)
            steamIds.append(QString::number(steamId));
        add(tr("Steam App ID"), steamIds.join(QStringLiteral(", ")));
        add(tr("Product ID"), group.productIds.join(QStringLiteral(", ")));
        auto identity = group.installation;
        identity.removeAll(QString());
        add(tr("Installation identity"), identity.join(QStringLiteral(" · ")));
        add(tr("Directory"), group.directories.join(QChar('\n')));
        add(tr("Executable"), group.executables.join(QChar('\n')));
        add(tr("Wine prefix"), group.prefixes.join(QChar('\n')));
        if (group.names.size() > 1)
            add(tr("Other names"), group.names.mid(1).join(QStringLiteral(", ")));
        if (group.entries > 1)
            add(tr("Metadata entries"), QString::number(group.entries));
        if (group.bootstrap)
            add(tr("Bootstrap"), tr("yes"));
        if (group.runtimeTool)
            add(tr("Runtime tool"), tr("yes"));

        entries.append(
            {title.isEmpty() ? tr("Unnamed entry") : title,
             QVariantMap{{QStringLiteral("kind"), QStringLiteral("entry")},
                         {QStringLiteral("title"), title},
                         {QStringLiteral("source"), group.sources.join(QStringLiteral(", "))},
                         {QStringLiteral("fields"), fields}}});
    }
    std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
        return QString::localeAwareCompare(a.first, b.first) < 0;
    });

    QVariantList result;
    result.reserve(entries.size() + 1);
    if (entries.isEmpty()) {
        result.append(QVariantMap{
            {QStringLiteral("kind"), QStringLiteral("empty")},
            {QStringLiteral("text"),
             m_ready ? tr("The catalogue is empty: no supported launcher metadata was found.")
                     : tr("No library entries have been scanned yet.")}});
        return result;
    }
    for (const auto &entry : entries)
        result.append(entry.second);
    return result;
}
} // namespace TrophyBackend
