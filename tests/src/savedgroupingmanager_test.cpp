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

#include "collection/savedgroupingmanager.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Regression test: a grouping called "version" was saved with the key of the version, which replaced it, and then all the saved groupings were removed as an old format.
TEST(SavedGroupingManagerTest, GroupingCalledVersionDoesNotReplaceVersion) {

  for (const QString &name : {u"version"_s, u"Version"_s, u"VERSION"_s}) {
    const QString key = SavedGroupingManager::SettingsKey(name);
    EXPECT_NE(0, key.compare(QLatin1String(SavedGroupingManager::kVersion), Qt::CaseInsensitive)) << key.toStdString();
    EXPECT_EQ(name, QUrl::fromPercentEncoding(key.toUtf8()));
  }

}

// The keys of the other groupings are the same as before, so the groupings which were saved before are still found.
TEST(SavedGroupingManagerTest, OtherGroupingsKeepTheirKeys) {

  for (const QString &name : {u"Artist/Album"_s, u"My grouping"_s, u"versions"_s, u"Æøå"_s}) {
    EXPECT_EQ(QString::fromLatin1(QUrl::toPercentEncoding(name)), SavedGroupingManager::SettingsKey(name));
  }

}

}  // namespace
