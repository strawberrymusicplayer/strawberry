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

#include "config.h"

#include <memory>

#include "gtest_include.h"

#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QAction>
#include <QList>
#include <QLocale>
#include <QMimeData>
#include <QModelIndex>
#include <QScopedPointer>
#include <QString>
#include <QStringList>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/memorydatabase.h"
#include "settings/settings.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "smartplaylists/smartplaylistsmodel.h"
#include "smartplaylists/smartplaylistsearch.h"
#include "smartplaylists/playlistquerygenerator.h"
#include "smartplaylists/smartplaylistsview.h"
#include "smartplaylists/smartplaylistsviewcontainer.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {

constexpr char kModelSettingsGroup[] = "SerializedSmartPlaylists";
constexpr char kContainerSettingsGroup[] = "SmartPlaylists";

class SmartPlaylistsModelTest : public ::testing::Test {
 protected:
  void SetUp() override {

    // Every test starts with the default smart playlists.
    Settings s;
    s.remove(QLatin1String(kModelSettingsGroup));
    s.remove(QLatin1String(kContainerSettingsGroup));

    database_ = make_shared<MemoryDatabase>(nullptr);
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));

  }

  static QStringList Names(const QAbstractItemModel *model) {
    QStringList names;
    for (int row = 0; row < model->rowCount(QModelIndex()); ++row) {
      names << model->index(row, 0, QModelIndex()).data().toString();
    }
    return names;
  }

  // Returns the names of the smart playlists read again from the settings.
  QStringList SavedNames() const {
    SmartPlaylistsModel model(backend_);
    model.Init();
    return Names(&model);
  }

  static QStringList DefaultNames() {
    return QStringList() << u"Newest tracks"_s << u"50 random tracks"_s << u"Ever played"_s << u"Never played"_s << u"Last played"_s << u"Most played"_s << u"Favourite tracks"_s << u"Least favourite tracks"_s << u"All tracks"_s << u"Dynamic random mix"_s;
  }

  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> backend_;
};

TEST_F(SmartPlaylistsModelTest, MoveDownIsSaved) {

  SmartPlaylistsModel model(backend_);
  model.Init();
  ASSERT_EQ(DefaultNames(), Names(&model));

  // The destination is the row before the move, so moving the first smart playlist before the fourth puts it third.
  EXPECT_TRUE(model.MoveGenerator(0, 3));

  QStringList expected = DefaultNames();
  expected.move(0, 2);
  EXPECT_EQ(expected, Names(&model));
  EXPECT_EQ(expected, SavedNames());

}

TEST_F(SmartPlaylistsModelTest, MoveUpAndToEndIsSaved) {

  SmartPlaylistsModel model(backend_);
  model.Init();

  EXPECT_TRUE(model.MoveGenerator(9, 0));
  EXPECT_TRUE(model.MoveGenerator(1, model.rowCount(QModelIndex())));

  QStringList expected = DefaultNames();
  expected.move(9, 0);
  expected.move(1, 9);
  EXPECT_EQ(expected, Names(&model));
  EXPECT_EQ(expected, SavedNames());

}

TEST_F(SmartPlaylistsModelTest, MoveToSamePlaceOrOutOfRangeDoesNothing) {

  SmartPlaylistsModel model(backend_);
  model.Init();

  EXPECT_TRUE(model.MoveGenerator(2, 2));
  EXPECT_TRUE(model.MoveGenerator(2, 3));
  EXPECT_FALSE(model.MoveGenerator(-1, 0));
  EXPECT_FALSE(model.MoveGenerator(10, 0));
  EXPECT_FALSE(model.MoveGenerator(0, 11));
  EXPECT_EQ(DefaultNames(), Names(&model));

}

TEST_F(SmartPlaylistsModelTest, SmartPlaylistsCanBeDragged) {

  SmartPlaylistsModel model(backend_);
  model.Init();

  // Smart playlists are dragged to the playlist, and between the smart playlists, but not dropped on them.
  const Qt::ItemFlags flags = model.flags(model.index(0, 0, QModelIndex()));
  EXPECT_TRUE(flags & Qt::ItemIsDragEnabled);
  EXPECT_FALSE(flags & Qt::ItemIsDropEnabled);
  EXPECT_TRUE(model.flags(QModelIndex()) & Qt::ItemIsDropEnabled);

}

TEST_F(SmartPlaylistsModelTest, DroppedSmartPlaylistIsMoved) {

  SmartPlaylistsModel model(backend_);
  model.Init();

  QScopedPointer<QMimeData> mimedata(model.mimeData(QModelIndexList() << model.index(1, 0, QModelIndex())));
  ASSERT_TRUE(mimedata);
  ASSERT_TRUE(model.canDropMimeData(mimedata.get(), Qt::CopyAction, 5, 0, QModelIndex()));
  EXPECT_TRUE(model.dropMimeData(mimedata.get(), Qt::CopyAction, 5, 0, QModelIndex()));

  QStringList expected = DefaultNames();
  expected.move(1, 4);
  EXPECT_EQ(expected, Names(&model));
  EXPECT_EQ(expected, SavedNames());

}

TEST_F(SmartPlaylistsModelTest, DroppedBelowLastSmartPlaylistIsMovedToEnd) {

  SmartPlaylistsModel model(backend_);
  model.Init();

  QScopedPointer<QMimeData> mimedata(model.mimeData(QModelIndexList() << model.index(0, 0, QModelIndex())));
  ASSERT_TRUE(mimedata);
  EXPECT_TRUE(model.dropMimeData(mimedata.get(), Qt::CopyAction, -1, -1, QModelIndex()));

  QStringList expected = DefaultNames();
  expected.move(0, 9);
  EXPECT_EQ(expected, Names(&model));

}

TEST_F(SmartPlaylistsModelTest, DropFromElsewhereIsRejected) {

  SmartPlaylistsModel model(backend_);
  model.Init();

  // Data with the format but not dragged from a model in this instance, like from another instance, has the row of a different smart playlist.
  QMimeData mimedata;
  mimedata.setData(u"application/x-strawberry-smart-playlist-generator"_s, QByteArray("0"));
  EXPECT_FALSE(model.canDropMimeData(&mimedata, Qt::CopyAction, 5, 0, QModelIndex()));
  EXPECT_FALSE(model.dropMimeData(&mimedata, Qt::CopyAction, 5, 0, QModelIndex()));

  // Songs aren't smart playlists.
  QMimeData songs_mimedata;
  songs_mimedata.setUrls(QList<QUrl>() << QUrl(u"file:///tmp/song.flac"_s));
  EXPECT_FALSE(model.canDropMimeData(&songs_mimedata, Qt::CopyAction, 5, 0, QModelIndex()));

  EXPECT_EQ(DefaultNames(), Names(&model));

}

class SmartPlaylistsViewContainerTest : public SmartPlaylistsModelTest {
 protected:
  std::unique_ptr<SmartPlaylistsViewContainer> CreateContainer() const {
    return std::make_unique<SmartPlaylistsViewContainer>(SharedPtr<Player>(),
                                                         SharedPtr<PlaylistManager>(),
                                                         backend_,
#ifdef HAVE_MOODBAR
                                                         SharedPtr<MoodbarLoader>(),
#endif
                                                         SharedPtr<CurrentAlbumCoverLoader>());
  }

  static QAction *SortAction(const SmartPlaylistsViewContainer *container) {
    const QList<QAction*> actions = container->findChildren<QAction*>();
    for (QAction *action : actions) {
      if (action->text() == "Sort alphabetically"_L1) return action;
    }
    return nullptr;
  }
};

TEST_F(SmartPlaylistsViewContainerTest, NotSortedByDefaultAndCanBeReordered) {

  std::unique_ptr<SmartPlaylistsViewContainer> container = CreateContainer();
  QAction *sort_action = SortAction(container.get());
  ASSERT_TRUE(sort_action);

  EXPECT_FALSE(sort_action->isChecked());
  EXPECT_EQ(DefaultNames(), Names(container->view()->model()));
  EXPECT_EQ(QAbstractItemView::DragDrop, container->view()->dragDropMode());

}

TEST_F(SmartPlaylistsViewContainerTest, SortAlphabetically) {

  std::unique_ptr<SmartPlaylistsViewContainer> container = CreateContainer();
  QAction *sort_action = SortAction(container.get());
  ASSERT_TRUE(sort_action);

  sort_action->setChecked(true);

  QStringList sorted = DefaultNames();
  sorted.sort(Qt::CaseInsensitive);
  EXPECT_EQ(sorted, Names(container->view()->model()));
  // The order can't be changed by dragging while it's sorted.
  EXPECT_EQ(QAbstractItemView::DragOnly, container->view()->dragDropMode());
  // The saved order is not changed by sorting.
  EXPECT_EQ(DefaultNames(), SavedNames());

  // The setting is used again.
  container.reset();
  container = CreateContainer();
  sort_action = SortAction(container.get());
  ASSERT_TRUE(sort_action);
  EXPECT_TRUE(sort_action->isChecked());
  EXPECT_EQ(sorted, Names(container->view()->model()));

  // Without sorting the saved order is shown again.
  sort_action->setChecked(false);
  EXPECT_EQ(DefaultNames(), Names(container->view()->model()));
  EXPECT_EQ(QAbstractItemView::DragDrop, container->view()->dragDropMode());

}

// Regression test: in older Qt versions, sorting locale aware ignored the sort case sensitivity, with the C locale a smart playlist starting with a lowercase letter was sorted after all the ones starting with an uppercase letter.
TEST_F(SmartPlaylistsViewContainerTest, SortAlphabeticallyIgnoresCase) {

  {
    SmartPlaylistsModel model(backend_);
    model.Init();
    model.AddGenerator(PlaylistGeneratorPtr(new PlaylistQueryGenerator(u"ever after"_s, SmartPlaylistSearch())));
  }

  const QLocale default_locale;
  QLocale::setDefault(QLocale::c());

  Settings s;
  s.beginGroup(QLatin1String(kContainerSettingsGroup));
  s.setValue(u"sort_alphabetically"_s, true);
  s.endGroup();

  std::unique_ptr<SmartPlaylistsViewContainer> container = CreateContainer();
  const QStringList names = Names(container->view()->model());

  QLocale::setDefault(default_locale);

  QStringList expected = DefaultNames() << u"ever after"_s;
  expected.sort(Qt::CaseInsensitive);
  EXPECT_EQ(expected, names);
  EXPECT_LT(names.indexOf(u"ever after"_s), names.indexOf(u"Ever played"_s));

}

// The view shows the proxy, a smart playlist dropped there is moved in the model.
TEST_F(SmartPlaylistsViewContainerTest, DropThroughViewModelMovesSmartPlaylist) {

  std::unique_ptr<SmartPlaylistsViewContainer> container = CreateContainer();
  QAbstractItemModel *view_model = container->view()->model();

  QScopedPointer<QMimeData> mimedata(view_model->mimeData(QModelIndexList() << view_model->index(0, 0, QModelIndex())));
  ASSERT_TRUE(mimedata);
  EXPECT_TRUE(view_model->dropMimeData(mimedata.get(), Qt::CopyAction, view_model->rowCount(QModelIndex()), 0, QModelIndex()));

  QStringList expected = DefaultNames();
  expected.move(0, 9);
  EXPECT_EQ(expected, Names(view_model));
  EXPECT_EQ(expected, SavedNames());

}

}  // namespace
