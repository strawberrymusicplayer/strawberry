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

#include <gtest/gtest.h>

#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QSettings>
#include <QStringList>
#include <QTemporaryDir>

#include "collection/savedgroupingmanager.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Regression test: a grouping called "version" was saved with the key of the version, which replaced it, and then all the saved groupings were removed as an old format.
TEST(SavedGroupingManagerTest, GroupingCalledVersionDoesNotReplaceVersion) {

  // The keys of the settings are only case-insensitive on Windows.
#ifdef Q_OS_WIN
  constexpr Qt::CaseSensitivity case_sensitivity = Qt::CaseInsensitive;
#else
  constexpr Qt::CaseSensitivity case_sensitivity = Qt::CaseSensitive;
#endif
  for (const QString &name : {u"version"_s, u"Version"_s, u"VERSION"_s}) {
    const QString key = SavedGroupingManager::SettingsKey(name);
    EXPECT_NE(0, key.compare(QLatin1String(SavedGroupingManager::kVersion), case_sensitivity)) << key.toStdString();
    EXPECT_EQ(name, QUrl::fromPercentEncoding(key.toUtf8()));
  }

}

// Regression test: "Version" was also saved with its first character percent-encoded on Linux and macOS, where it was saved as "Version" before, so saving it again made two groupings called "Version".
TEST(SavedGroupingManagerTest, GroupingSavedWithOtherKeyIsReplaced) {

#ifndef Q_OS_WIN
  EXPECT_EQ(u"Version"_s, SavedGroupingManager::SettingsKey(u"Version"_s));
#endif

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  QSettings s(temp_dir.filePath(u"settings.ini"_s), QSettings::IniFormat);
  s.setValue(QLatin1String(SavedGroupingManager::kVersion), u"1"_s);
  s.setValue(u"%56ersion"_s, QByteArray("old"));
  s.setValue(u"Other"_s, QByteArray("other"));

  SavedGroupingManager::SaveGrouping(s, u"Version"_s, QByteArray("new"));

  QStringList keys = s.childKeys();
  keys.sort();
  QStringList expected_keys = QStringList() << SavedGroupingManager::SettingsKey(u"Version"_s) << u"Other"_s << QLatin1String(SavedGroupingManager::kVersion);
  expected_keys.sort();
  EXPECT_EQ(expected_keys, keys);
  EXPECT_EQ(QByteArray("new"), s.value(SavedGroupingManager::SettingsKey(u"Version"_s)).toByteArray());
  EXPECT_EQ(QByteArray("other"), s.value(u"Other"_s).toByteArray());
  EXPECT_EQ(u"1"_s, s.value(QLatin1String(SavedGroupingManager::kVersion)).toString());

}

// The keys of the other groupings are the same as before, so the groupings which were saved before are still found.
TEST(SavedGroupingManagerTest, OtherGroupingsKeepTheirKeys) {

  for (const QString &name : {u"Artist/Album"_s, u"My grouping"_s, u"versions"_s, u"Æøå"_s}) {
    EXPECT_EQ(QString::fromLatin1(QUrl::toPercentEncoding(name)), SavedGroupingManager::SettingsKey(name));
  }

}

}  // namespace
