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

#include <memory>

#include <gtest/gtest.h>

#include <QObject>
#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include <QList>
#include <QString>
#include <QAction>
#include <QActionGroup>
#include <QMenu>

#include "includes/shared_ptr.h"
#include "core/settings.h"
#include "core/memorydatabase.h"
#include "collection/collectionmanager.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmodel.h"
#include "collection/collectionfilter.h"
#include "collection/collectionfilterwidget.h"
#include "collection/savedgroupingmanager.h"
#include "widgets/searchfield.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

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

// Enter in the search field while the filter is delayed applies the filter first, so the songs matching the text are added, not the first songs of the unfiltered collection.
TEST(CollectionFilterWidgetTest, ReturnPressedAppliesDelayedFilter) {

  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> backend = make_shared<CollectionBackend>();
  backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  CollectionModel model(backend, nullptr);

  CollectionFilterWidget filter_widget;
  filter_widget.SetDelayBehaviour(CollectionFilterWidget::DelayBehaviour::AlwaysDelayed);
  filter_widget.Init(&model, model.filter());
  // The search field is used instead of its line edit, on macOS it's a native search field without a line edit.
  SearchField *search_field = filter_widget.findChild<SearchField*>();
  ASSERT_NE(nullptr, search_field);

  search_field->setText(u"abba"_s);
  ASSERT_TRUE(model.filter()->filter_string().isEmpty());

  int return_pressed = 0;
  QString filter_string;
  QObject::connect(&filter_widget, &CollectionFilterWidget::ReturnPressed, &filter_widget, [&return_pressed, &filter_string, &model]() {
    ++return_pressed;
    filter_string = model.filter()->filter_string();
  });
  Q_EMIT search_field->returnPressed();
  EXPECT_EQ(1, return_pressed);
  EXPECT_EQ(u"abba"_s, filter_string);

}

TEST(CollectionFilterWidgetTest, FileTypeMenuIsShownWhenThereAreMidiSongs) {

  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> backend = make_shared<CollectionBackend>();
  backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  CollectionModel model(backend, nullptr);

  CollectionFilterWidget filter_widget;
  filter_widget.Init(&model, model.filter());

  QMenu *file_type_menu = nullptr;
  const QList<QAction*> menu_actions = filter_widget.menu()->actions();
  for (QAction *action : menu_actions) {
    if (action->menu() && action->text() == u"Filter by file type"_s) file_type_menu = action->menu();
  }
  ASSERT_NE(nullptr, file_type_menu);
  EXPECT_FALSE(file_type_menu->menuAction()->isVisible());

  Q_EMIT model.MidiSongsAvailableChanged(true);
  EXPECT_TRUE(file_type_menu->menuAction()->isVisible());

  const QList<QAction*> file_type_actions = file_type_menu->actions();
  ASSERT_EQ(3, file_type_actions.count());
  EXPECT_TRUE(file_type_actions.at(0)->isChecked());
  file_type_actions.at(2)->trigger();
  EXPECT_EQ(CollectionFilterOptions::FileTypeFilter::MIDI, model.filter()->file_type_filter());

  // With the menu hidden the filter can't be changed, so it goes back to all files.
  Q_EMIT model.MidiSongsAvailableChanged(false);
  EXPECT_FALSE(file_type_menu->menuAction()->isVisible());
  EXPECT_TRUE(file_type_actions.at(0)->isChecked());
  EXPECT_EQ(CollectionFilterOptions::FileTypeFilter::All, model.filter()->file_type_filter());

}

}  // namespace
