/*
 * Strawberry Music Player
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
 *
 * Strawberry is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Strawberry is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Strawberry.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include <cstdlib>

#include <QtGlobal>
#include <QByteArray>
#include <QString>
#include <QIODevice>
#include <QFile>
#include <QSysInfo>
#include <QSettings>

#include "envutils.h"

using namespace Qt::Literals::StringLiterals;

namespace Utilities {

QString GetEnv(const QString &key) {

#ifdef Q_OS_WIN32
  // Read the environment with the wide character API, so characters outside the ANSI code page are kept.
  return qEnvironmentVariable(key.toLocal8Bit().constData());
#else
  // qEnvironmentVariable() normalizes the value on macOS, so it would not return the value as it was set.
  const QByteArray key_data = key.toLocal8Bit();
  return QString::fromLocal8Bit(qgetenv(key_data.constData()));
#endif

}

void SetEnv(const char *key, const QString &value) {

#ifdef Q_OS_WIN32
  // Set the environment with the wide character API, since the ANSI code page can't represent all characters, for example in user names in paths.
  // GLib and GStreamer read the environment with the wide character API.
  const QString env = QStringLiteral("%1=%2").arg(QLatin1String(key), value);
  _wputenv(reinterpret_cast<const wchar_t*>(env.utf16()));
#else
  // qputenv() and qunsetenv() lock the mutex Qt uses for reading the environment.
  if (value.isEmpty()) {
    qunsetenv(key);
  }
  else {
    qputenv(key, value.toLocal8Bit());
  }
#endif

}

QString OSName() {

#if defined(Q_OS_MACOS)
  return u"macOS"_s;
#elif defined(Q_OS_WIN)
  return u"Windows"_s;
#elif defined(Q_OS_FREEBSD)
  return u"FreeBSD"_s;
#elif defined(Q_OS_OPENBSD)
  return u"OpenBSD"_s;
#elif defined(Q_OS_NETBSD)
  return u"NetBSD"_s;
#elif defined(Q_OS_LINUX)
  return u"Linux"_s;
#else
  return QSysInfo::kernelType();
#endif

}

QString DesktopEnvironment() {

  const QString de = GetEnv(u"XDG_CURRENT_DESKTOP"_s);
  if (!de.isEmpty()) return de;

  if (!qEnvironmentVariableIsEmpty("KDE_FULL_SESSION"))         return u"KDE"_s;
  if (!qEnvironmentVariableIsEmpty("GNOME_DESKTOP_SESSION_ID")) return u"Gnome"_s;

  QString session = GetEnv(u"DESKTOP_SESSION"_s);
  qint64 slash = session.lastIndexOf(u'/');
  if (slash != -1) {
    QSettings desktop_file(QStringLiteral("%1.desktop").arg(session), QSettings::IniFormat);
    desktop_file.beginGroup(u"Desktop Entry"_s);
    QString name = desktop_file.value(u"DesktopNames"_s).toString();
    desktop_file.endGroup();
    if (!name.isEmpty()) return name;
    session = session.mid(slash + 1);
  }

  if (session == "kde"_L1)           return u"KDE"_s;
  else if (session == "gnome"_L1)    return u"Gnome"_s;
  else if (session == "xfce"_L1)     return u"XFCE"_s;

  return u"Unknown"_s;

}

bool IsWSL() {

#ifdef Q_OS_LINUX
  // The Windows Subsystem for Linux exposes the Windows kernel version, which contains "microsoft" / "WSL".
  QFile osrelease(u"/proc/sys/kernel/osrelease"_s);
  if (osrelease.open(QIODevice::ReadOnly | QIODevice::Text)) {
    const QString contents = QString::fromLatin1(osrelease.readAll());
    osrelease.close();
    if (contents.contains("microsoft"_L1, Qt::CaseInsensitive) || contents.contains("wsl"_L1, Qt::CaseInsensitive)) {
      return true;
    }
  }

  if (!qEnvironmentVariableIsEmpty("WSL_DISTRO_NAME") || !qEnvironmentVariableIsEmpty("WSL_INTEROP")) {
    return true;
  }
#endif

  return false;

}

}  // namespace Utilities
