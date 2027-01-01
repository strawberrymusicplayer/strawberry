/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <filesystem>
#include <system_error>

#include <QByteArray>
#include <QString>
#include <QSettings>
#include <QFile>
#include <QFileInfo>

#include "settings/settings.h"
#include "credentialsbackendsettings.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kSettingsGroup[] = "Credentials";

// Returns whether the user settings file can't be read, a missing file is not an error.
bool SettingsFileUnreadable(const QSettings &s) {

#ifdef Q_OS_WIN
  // The native format is the registry, Qt doesn't report registry keys which can't be read, and the user's own registry keys are readable.
  if (s.format() == QSettings::NativeFormat) return false;
#endif

  // QFileInfo::exists() also returns false when a directory in the path can't be searched, this only returns not_found when the file is missing, and follows symbolic links.
  std::error_code error_code;
  if (std::filesystem::status(QFileInfo(s.fileName()).filesystemFilePath(), error_code).type() == std::filesystem::file_type::not_found) return false;

  // Opening the file also fails when it's a directory.
  QFile file(s.fileName());
  return !file.open(QIODevice::ReadOnly);

}

}  // namespace

QString CredentialsBackendSettings::name() const {
  return u"Settings"_s;
}

CredentialsResult CredentialsBackendSettings::ReadPassword(const QString &service) {

  // Passwords are only saved in the user settings, a password in the system or organization settings would still be read after it was deleted, and moved back to a secure backend.
  Settings s;
  s.setFallbacksEnabled(false);
  s.beginGroup(kSettingsGroup);
  const QByteArray password = s.value(service).toByteArray();
  s.endGroup();

  // A settings file which can't be parsed returns no password, which is not handled like a missing password.
  if (s.status() == QSettings::FormatError) {
    return CredentialsResult::Error(u"Failed to parse settings file."_s);
  }

  // The access error of the settings is not checked, since it's also set when a system settings file can't be read, so the user settings file is checked instead.
  // Otherwise a password in it would look deleted, and be moved to a secure backend again when it can be read later.
  if (SettingsFileUnreadable(s)) {
    return CredentialsResult::Error(u"Failed to read settings file."_s);
  }

  if (password.isEmpty()) return CredentialsResult::NotFound();

  return CredentialsResult::Success(QString::fromUtf8(QByteArray::fromBase64(password)));

}

CredentialsResult CredentialsBackendSettings::SavePassword(const QString &service, const QString &password) {

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(service, QString::fromLatin1(password.toUtf8().toBase64()));
  s.endGroup();
  s.sync();

  if (s.status() != QSettings::NoError) {
    return CredentialsResult::Error(u"Failed to write settings file."_s);
  }

  return CredentialsResult::Success();

}

CredentialsResult CredentialsBackendSettings::DeletePassword(const QString &service) {

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.remove(service);
  s.endGroup();
  s.sync();

  if (s.status() != QSettings::NoError) {
    return CredentialsResult::Error(u"Failed to write settings file."_s);
  }

  return CredentialsResult::Success();

}
