/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <QHash>
#include <QSet>
#include <QString>

// Test-only permission-store model for one isolated application. In the real
// portal the frontend consumes the capability at SelectSources, before the
// backend attempts restoration. Only an accepted Start with persistence data
// can save a reusable grant again, sometimes under the same identifier.
// Existing fault-injection fixtures opt in so unrelated legacy scenarios keep
// their manually controlled responses.
class PortalRestoreTokens {
public:
    void enable() {
        m_enabled = true;
    }
    bool enabled() const {
        return m_enabled;
    }
    void seed(const QString &token) {
        m_permissions.insert(token);
    }
    bool available(const QString &token) const {
        return m_permissions.contains(token);
    }
    quint64 select(const QString &session, const QString &token, uint persistMode) {
        if (!m_enabled)
            return 0;
        Attempt attempt;
        attempt.epoch = ++m_epoch;
        attempt.persistMode = persistMode;
        attempt.restored = !token.isEmpty() && m_permissions.remove(token);
        m_attempts.insert(session, attempt);
        return attempt.epoch;
    }
    quint64 epoch(const QString &session) const {
        return m_attempts.value(session).epoch;
    }
    bool needsSelection(const QString &session) const {
        const auto it = m_attempts.constFind(session);
        return m_enabled && (it == m_attempts.cend() || !it->restored);
    }
    bool finish(const QString &session, quint64 epoch, uint response, const QString &token) {
        if (!m_enabled)
            return true;
        auto it = m_attempts.find(session);
        if (it == m_attempts.end() || it->epoch != epoch || it->finished)
            return false; // Closed, superseded or already rejected: no late renewal.
        it->finished = true;
        if (response || !it->persistMode || token.isEmpty())
            return false;
        m_permissions.insert(token);
        return true;
    }
    void close(const QString &session) {
        m_attempts.remove(session);
    }

private:
    struct Attempt {
        quint64 epoch = 0;
        uint persistMode = 0;
        bool restored = false, finished = false;
    };
    bool m_enabled = false;
    quint64 m_epoch = 0;
    QSet<QString> m_permissions;
    QHash<QString, Attempt> m_attempts;
};
