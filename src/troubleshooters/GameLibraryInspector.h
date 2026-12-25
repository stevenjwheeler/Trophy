/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QObject>
#include <QVariantList>
#include <QVariantMap>

namespace TrophyBackend {

class GameDetectionService;

// Read-only dump of the internal launcher library Trophy builds from local
// metadata. It merges the raw catalogue entries the way the detection service
// does (installation identity) and exposes every recorded field per game in one
// flat list, so a reader can trace what Trophy actually stored rather than a
// per-launcher summary. It never scans, launches, edits or authorizes anything.
class GameLibraryInspector : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool scanning READ scanning NOTIFY changed)
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    Q_PROPERTY(QVariantMap summary READ summary NOTIFY changed)
    Q_PROPERTY(QString summaryText READ summaryText NOTIFY changed)
    Q_PROPERTY(QVariantList rows READ rows NOTIFY changed)
public:
    explicit GameLibraryInspector(QObject *parent = nullptr);

    bool scanning() const {
        return m_scanning;
    }
    bool ready() const {
        return m_ready;
    }
    // {entries, games}: raw catalogue entries versus merged distinct games.
    QVariantMap summary() const;
    QString summaryText() const;
    // One flat row per merged catalogue entry, in name order: the game title plus
    // every non-empty field the library reader recorded for it.
    QVariantList rows() const;

    // Application wires the live detection service; tests may drive the setters
    // directly with the same data the service publishes.
    void setDetectionService(GameDetectionService *service);
    void setCatalogue(const QVariantList &catalogue);
    void setScanning(bool scanning);
    void setReady(bool ready);

signals:
    void changed();

private:
    void refreshFromService();

    GameDetectionService *m_service = nullptr;
    QVariantList m_catalogue;
    bool m_scanning = false;
    bool m_ready = false;
};
} // namespace TrophyBackend
