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

#include <QList>
#include <QString>
#include <QApplication>
#include <QWidget>
#include <QAction>
#include <QComboBox>

#include "includes/shared_ptr.h"
#include "core/settings.h"
#include "collection/collectionmodel.h"
#include "collection/groupbydialog.h"
#include "covermanager/albumcoverloader.h"
#include "tagger/taggerclient.h"
#include "streaming/streamingservice.h"
#include "streaming/streamingsearchview.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kSettingsGroup[] = "StreamingSearchViewTest";

class FakeStreamingService : public StreamingService {
 public:
  FakeStreamingService() : StreamingService(Song::Source::Tidal, u"Fake"_s, u"fake"_s, QLatin1String(kSettingsGroup)) {}

  void Exit() override {}
};

// The dialog has no parent, so it's not a child of the view.
GroupByDialog *FindGroupByDialog() {

  const QList<QWidget*> widgets = QApplication::topLevelWidgets();
  for (QWidget *widget : widgets) {
    if (GroupByDialog *dialog = qobject_cast<GroupByDialog*>(widget)) return dialog;
  }

  return nullptr;

}

// Regression test: the advanced grouping dialog was opened with the defaults instead of the current grouping, and it stayed checked in the menu when it was cancelled.
TEST(StreamingSearchViewTest, AdvancedGroupingDialogShowsCurrentGrouping) {

  Settings().remove(QLatin1String(kSettingsGroup));

  StreamingSearchView view;
  view.Init(make_shared<FakeStreamingService>(), make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()));

  const CollectionModel::Grouping grouping_artist_album(CollectionModel::GroupBy::Artist, CollectionModel::GroupBy::Album);
  const CollectionModel::Grouping grouping_genre_artist_album(CollectionModel::GroupBy::Genre, CollectionModel::GroupBy::Artist, CollectionModel::GroupBy::Album);
  QAction *action_artist_album = nullptr;
  QAction *action_genre_artist_album = nullptr;
  QAction *action_advanced = nullptr;
  const QList<QAction*> actions = view.findChildren<QAction*>();
  for (QAction *action : actions) {
    if (action->text() == u"Advanced grouping..."_s) {
      action_advanced = action;
    }
    else if (!action->property("group_by").isNull()) {
      const CollectionModel::Grouping grouping = action->property("group_by").value<CollectionModel::Grouping>();
      if (grouping == grouping_artist_album) action_artist_album = action;
      if (grouping == grouping_genre_artist_album) action_genre_artist_album = action;
    }
  }
  ASSERT_NE(nullptr, action_artist_album);
  ASSERT_NE(nullptr, action_genre_artist_album);
  ASSERT_NE(nullptr, action_advanced);

  // The first time it's opened.
  action_genre_artist_album->trigger();
  action_advanced->trigger();
  GroupByDialog *dialog = FindGroupByDialog();
  ASSERT_NE(nullptr, dialog);
  EXPECT_TRUE(dialog->isVisible());
  QComboBox *combobox_first = dialog->findChild<QComboBox*>(u"combobox_first"_s);
  QComboBox *combobox_second = dialog->findChild<QComboBox*>(u"combobox_second"_s);
  QComboBox *combobox_third = dialog->findChild<QComboBox*>(u"combobox_third"_s);
  ASSERT_NE(nullptr, combobox_first);
  ASSERT_NE(nullptr, combobox_second);
  ASSERT_NE(nullptr, combobox_third);
  EXPECT_EQ(u"Genre"_s, combobox_first->currentText());
  EXPECT_EQ(u"Artist"_s, combobox_second->currentText());
  EXPECT_EQ(u"Album"_s, combobox_third->currentText());
  dialog->reject();
  EXPECT_TRUE(action_genre_artist_album->isChecked());
  EXPECT_FALSE(action_advanced->isChecked());

  // After the grouping was changed in the menu.
  action_artist_album->trigger();
  action_advanced->trigger();
  EXPECT_EQ(u"Artist"_s, combobox_first->currentText());
  EXPECT_EQ(u"Album"_s, combobox_second->currentText());
  EXPECT_EQ(u"None"_s, combobox_third->currentText());

  // Clicking it again while the dialog is open keeps the choices.
  const int last_index = combobox_third->count() - 1;
  combobox_third->setCurrentIndex(last_index);
  action_advanced->trigger();
  EXPECT_EQ(last_index, combobox_third->currentIndex());

  // The accepted grouping is used, and shown the next time.
  dialog->accept();
  EXPECT_FALSE(action_artist_album->isChecked());
  EXPECT_TRUE(action_advanced->isChecked());
  action_advanced->trigger();
  EXPECT_EQ(u"Artist"_s, combobox_first->currentText());
  EXPECT_EQ(u"Album"_s, combobox_second->currentText());
  EXPECT_EQ(last_index, combobox_third->currentIndex());
  dialog->reject();

  Settings().remove(QLatin1String(kSettingsGroup));

}

}  // namespace
