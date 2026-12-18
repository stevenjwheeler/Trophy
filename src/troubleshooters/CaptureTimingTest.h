/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QFutureWatcher>
#include <QObject>
#include <QUrl>
#include <QVariantMap>
#include <atomic>

namespace TrophyBackend {

class CaptureTimingTest final : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool busy READ busy NOTIFY changed)
  Q_PROPERTY(QVariantMap result READ result NOTIFY changed)
public:
  explicit CaptureTimingTest(QObject *parent = nullptr);
  ~CaptureTimingTest() override;
  bool busy() const { return m_busy; }
  QVariantMap result() const { return m_result; }
  Q_INVOKABLE void analyze(const QUrl &file);
  Q_INVOKABLE void cancel();

  static QVariantMap inspect(const QString &path, const std::atomic_bool &cancelled);
signals:
  void changed();
private:
  QFutureWatcher<QVariantMap> m_worker;
  std::atomic_bool m_cancelled = false;
  bool m_busy = false;
  QVariantMap m_result;
};

} // namespace TrophyBackend
