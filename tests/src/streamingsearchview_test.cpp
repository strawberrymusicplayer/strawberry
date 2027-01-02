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
#include <QStringList>
#include <QUrl>
#include <QApplication>
#include <QWidget>
#include <QAction>
#include <QComboBox>
#include <QMimeData>
#include <QTreeView>
#include <QAbstractItemView>
#include <QItemSelectionModel>
#include <QModelIndex>
#include <QStyledItemDelegate>
#include <QStyleOptionViewItem>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "collection/collectionmodel.h"
#include "collection/groupbydialog.h"
#include "constants/playlistsettings.h"
#include "covermanager/albumcoverloader.h"
#include "tagger/taggerclient.h"
#include "streaming/streamingservice.h"
#include "streaming/streamingcollectionview.h"
#include "streaming/streamingsearchview.h"
#include "streaming/streamingsearchmodel.h"
#include "streaming/streamingsearchsortmodel.h"
#include "streaming/streamsongmimedata.h"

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

// The search results and the favorites have the explicit icon when it's enabled.
TEST(StreamingSearchViewTest, ExplicitIconIsShown) {

  StreamingSearchModel search_model(make_shared<FakeStreamingService>());
  search_model.SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::None, CollectionModel::GroupBy::None, CollectionModel::GroupBy::None), false);
  StreamingSearchModel::Result result;
  result.metadata_.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  StreamingSearchModel::Result result_explicit(result);
  result_explicit.metadata_.set_explicit(true);
  search_model.AddResults(StreamingSearchModel::ResultList() << result << result_explicit);
  ASSERT_EQ(2, search_model.rowCount());
  const QModelIndex index = search_model.index(0, 0);
  const QModelIndex index_explicit = search_model.index(1, 0);

  StreamingSearchView search_view;
  search_view.Init(make_shared<FakeStreamingService>(), make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()));
  QTreeView *results = search_view.findChild<QTreeView*>(u"results"_s);
  ASSERT_NE(nullptr, results);
  StreamingCollectionView collection_view;

  const auto width = [](const QAbstractItemView *view, const QModelIndex &idx) {
    QStyleOptionViewItem option;
    option.font = view->font();
    return view->itemDelegate()->sizeHint(option, idx).width();
  };

  for (const bool enabled : { true, false }) {
    {
      Settings s;
      s.beginGroup(PlaylistSettings::kSettingsGroup);
      s.setValue(PlaylistSettings::kShowExplicit, enabled);
    }
    search_view.ReloadSettings();
    collection_view.ReloadSettings();
    const QList<const QAbstractItemView*> views = QList<const QAbstractItemView*>() << results << &collection_view;
    for (const QAbstractItemView *view : views) {
      EXPECT_EQ(enabled, width(view, index_explicit) > width(view, index));
    }
  }

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  s.remove(PlaylistSettings::kShowExplicit);

}

// Regression test: the songs were in the order of the selection, where the items below an expanded artist are before the other artists, so they were added to the playlist in another order than shown.
TEST(StreamingSearchSortModelTest, SelectedSongsAreInTreeOrder) {

  StreamingSearchModel model(make_shared<FakeStreamingService>());
  model.SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::Artist, CollectionModel::GroupBy::Album), false);
  StreamingSearchSortModel sort_model;
  sort_model.setSourceModel(&model);
  sort_model.setDynamicSortFilter(true);
  sort_model.sort(0);

  StreamingSearchModel::ResultList results;
  const QStringList artists = QStringList() << u"Aa"_s << u"Ab"_s << u"Ac"_s;
  for (const QString &artist : artists) {
    for (int i = 1; i <= 2; ++i) {
      StreamingSearchModel::Result result;
      result.metadata_.Init(u"Title"_s, artist, artist + u" album "_s + QString::number(i), 123);
      result.metadata_.set_url(QUrl(u"tidal:"_s + artist + QString::number(i)));
      results << result;
    }
  }
  model.AddResults(results);
  ASSERT_EQ(3, sort_model.rowCount());

  QTreeView view;
  view.setSelectionMode(QAbstractItemView::ExtendedSelection);
  view.setModel(&sort_model);

  const auto selected_albums = [&view, &sort_model]() {
    QStringList albums;
    const StreamingSearchModel::ResultList selected_results = sort_model.GetChildResults(view.selectionModel()->selectedRows());
    for (const StreamingSearchModel::Result &result : selected_results) albums << result.metadata_.album();
    return albums;
  };
  const auto mime_data_albums = [&view, &sort_model]() {
    QStringList albums;
    const ScopedPtr<QMimeData> mimedata(sort_model.mimeData(view.selectionModel()->selectedIndexes()));
    if (const StreamSongMimeData *song_mimedata = qobject_cast<const StreamSongMimeData*>(&*mimedata)) {
      for (const Song &song : song_mimedata->songs) albums << song.album();
    }
    return albums;
  };

  // An artist and one of its albums are expanded.
  const QModelIndex expanded_artist = sort_model.index(1, 0);
  view.expand(expanded_artist);
  view.expand(sort_model.index(1, 0, expanded_artist));
  view.selectAll();
  const QStringList all_albums = QStringList() << u"Aa album 1"_s << u"Aa album 2"_s << u"Ab album 1"_s << u"Ab album 2"_s << u"Ac album 1"_s << u"Ac album 2"_s;
  EXPECT_EQ(all_albums, selected_albums());
  EXPECT_EQ(all_albums, mime_data_albums());

  // Items selected one by one, an album and other artists.
  view.clearSelection();
  view.selectionModel()->select(sort_model.index(2, 0), QItemSelectionModel::Select);
  view.selectionModel()->select(sort_model.index(1, 0, expanded_artist), QItemSelectionModel::Select);
  view.selectionModel()->select(sort_model.index(0, 0), QItemSelectionModel::Select);
  const QStringList some_albums = QStringList() << u"Aa album 1"_s << u"Aa album 2"_s << u"Ab album 2"_s << u"Ac album 1"_s << u"Ac album 2"_s;
  EXPECT_EQ(some_albums, selected_albums());
  EXPECT_EQ(some_albums, mime_data_albums());

}

}  // namespace
