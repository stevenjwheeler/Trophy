/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <QFileInfo>
#include <QString>

namespace TrophyBackend::detail {
inline qint64 audioProcessId(const QString &value) {
  if (value.isEmpty())
    return 0;
  bool valid = false;
  const auto pid = value.toLongLong(&valid);
  return valid && pid > 0 ? pid : -1; // Present but invalid is a veto.
}

// Voice selections are saved process binaries, not fuzzy game-name hints.
inline bool matchesAudioBinary(const QString &binary, const QString &expected) {
  return !expected.isEmpty() &&
         binary.compare(expected, Qt::CaseInsensitive) == 0;
}

struct ApplicationAudioIdentity {
  QString client, app, serial, binary, pid;
  bool playback = false;
  bool current = false;
  bool verifiedVoiceOwner = false;
};

// Some native clients publish their binary only on the client. Do not trust
// a broker's advertised process: require the protocol peer and its executable
// to agree. Missing peer credentials or an unreadable executable fail closed.
inline bool verifiedVoiceClient(const QString &expected, const QString &binary,
                                const QString &pid, const QString &peerPid) {
  if (!matchesAudioBinary(binary, expected) || pid != peerPid)
    return false;
  const auto process = audioProcessId(peerPid);
  if (process <= 0)
    return false;
  const auto exe = QFileInfo(QStringLiteral("/proc/%1/exe").arg(process)).symLinkTarget();
  return matchesAudioBinary(QFileInfo(exe).fileName(), expected);
}

inline bool verifiedAudioTarget(const ApplicationAudioIdentity &target,
                                const QString &serial,
                                const QString &expectedBinary) {
  return target.current && target.playback && !serial.isEmpty() &&
         target.serial == serial &&
         (expectedBinary.isEmpty() ||
          matchesAudioBinary(target.binary, expectedBinary));
}

inline bool verifiedAudioSibling(const ApplicationAudioIdentity &target,
                                 const ApplicationAudioIdentity &sibling,
                                 const QString &expectedBinary) {
  return sibling.current && sibling.playback && !target.client.isEmpty() &&
         !target.app.isEmpty() && sibling.client == target.client &&
         sibling.app == target.app &&
         (target.binary.isEmpty() || sibling.binary.isEmpty() ||
          target.binary.compare(sibling.binary, Qt::CaseInsensitive) == 0) &&
         (target.pid.isEmpty() || sibling.pid.isEmpty() || target.pid == sibling.pid) &&
         (expectedBinary.isEmpty() ||
          matchesAudioBinary(sibling.binary, expectedBinary));
}
} // namespace TrophyBackend::detail
