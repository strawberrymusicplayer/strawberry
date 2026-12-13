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

#include <QObject>
#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include <QList>
#include <QString>
#include <QAction>
#include <QActionGroup>

#include "core/settings.h"
#include "collection/collectionmodel.h"
#include "collection/collectionfilterwidget.h"
#include "collection/savedgroupingmanager.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Regression test: the advanced grouping was the action without a first level, so a saved grouping with none as the first level opened the advanced grouping dialog instead of being used, and was never checked.
TEST(CollectionFilterWidgetTest, SavedGroupingWithoutFirstLevelIsUsed) {

  const QString settings_group = u"CollectionFilterWidgetTest"_s;
  const CollectionModel::Grouping grouping(CollectionModel::GroupBy::None, CollectionModel::GroupBy::Album);
  {
    Settings s;
    s.remove(settings_group);
    s.beginGroup(settings_group);
    QByteArray buffer;
    QDataStream datastream(&buffer, QIODevice::WriteOnly);
    datastream << grouping;
    SavedGroupingManager::SaveGrouping(s, u"Flat"_s, buffer);
    s.endGroup();
  }

  QObject parent;
  const QList<QAction*> actions = CollectionFilterWidget::CreateGroupByActions(settings_group, &parent)->actions();
  ASSERT_FALSE(actions.isEmpty());

  QAction *saved_action = nullptr;
  for (QAction *action : actions) {
    if (action->text() == u"Flat"_s) saved_action = action;
  }
  ASSERT_NE(nullptr, saved_action);
  ASSERT_FALSE(saved_action->property("group_by").isNull());
  EXPECT_EQ(grouping, saved_action->property("group_by").value<CollectionModel::Grouping>());

  // The advanced grouping is the last action, it has no grouping.
  EXPECT_TRUE(actions.last()->property("group_by").isNull());

  Settings().remove(settings_group);

}

}  // namespace
