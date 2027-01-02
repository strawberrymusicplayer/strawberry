/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMetaObject>
#include <QModelIndex>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "core/memorydatabase.h"
#include "core/song.h"
#include "collection/collectionbackend.h"
#include "collection/collectionfilter.h"
#include "collection/collectionfilterwidget.h"
#include "collection/collectionmanager.h"
#include "collection/collectionmodel.h"
#include "collection/collectiontreeview.h"
#include "collection/collectionview.h"
#include "widgets/searchfield.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {

Song MakeSong(const QString &artist, const QString &album, const QString &filename) {

  Song song;
  song.Init(u"Title"_s, artist, album, 123);
  song.set_url(QUrl::fromLocalFile(filename));
  return song;

}

class TestCollectionTreeView : public CollectionTreeView {
 public:
  explicit TestCollectionTreeView(CollectionModel *collection_model) {
    setModel(collection_model->filter());
    SetCollectionModel(collection_model);
  }

 protected:
  QString EmptyTitleText() const override { return QString(); }
  QString EmptyText() const override { return QString(); }
  void EmptyClicked() override {}
};

// Returns the index of the song with the filename, or an invalid index if it's not shown.
QModelIndex FindSong(const CollectionModel *model, const QString &filename, const QModelIndex &parent = QModelIndex()) {

  const CollectionFilter *filter = model->filter();
  for (int row = 0; row < filter->rowCount(parent); ++row) {
    const QModelIndex idx = filter->index(row, 0, parent);
    const CollectionItem *item = model->IndexToItem(filter->mapToSource(idx));
    if (item->type == CollectionItem::Type::Song && item->metadata.basefilename() == filename) return idx;
    const QModelIndex idx_child = FindSong(model, filename, idx);
    if (idx_child.isValid()) return idx_child;
  }

  return QModelIndex();

}

// Regression test: "Search for this" on a song without a title searched for an empty title, which is ignored, so the whole collection was shown.
TEST(CollectionViewTest, SearchForSongWithoutTitle) {

  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> backend = make_shared<CollectionBackend>();
  backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  CollectionModel model(backend, nullptr);
  TestCollectionTreeView view(&model);
  CollectionFilterWidget filter_widget;
  filter_widget.Init(&model, model.filter());
  view.SetFilterWidget(&filter_widget);
  SearchField *search_field = filter_widget.findChild<SearchField*>();
  ASSERT_NE(nullptr, search_field);

  SongList songs;
  const QStringList filenames = QStringList() << u"track01.flac"_s << u"track02.flac"_s << u"track03.flac"_s;
  for (const QString &filename : filenames) {
    Song song = MakeSong(u"Queen"_s, u"Album"_s, u"/tmp/"_s + filename);
    song.set_title(filename == "track03.flac"_L1 ? u"Title"_s : QString());
    song.set_basefilename(filename);
    song.set_directory_id(1);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    songs << song;
  }
  backend->AddDirectory(u"/tmp"_s);
  backend->AddOrUpdateSongs(songs);

  QElapsedTimer timer;
  timer.start();
  while (!FindSong(&model, u"track03.flac"_s).isValid() && timer.elapsed() < 10000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }

  const QModelIndex idx_without_title = FindSong(&model, u"track01.flac"_s);
  ASSERT_TRUE(idx_without_title.isValid());
  view.setCurrentIndex(idx_without_title);
  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "SearchForThis", Qt::DirectConnection));
  EXPECT_EQ(u"title:\"track01.flac\""_s, search_field->text());

  // Only the song is shown with the search.
  model.filter()->SetFilterString(search_field->text());
  EXPECT_TRUE(FindSong(&model, u"track01.flac"_s).isValid());
  EXPECT_FALSE(FindSong(&model, u"track02.flac"_s).isValid());
  EXPECT_FALSE(FindSong(&model, u"track03.flac"_s).isValid());

  // A song with a title is still searched for by the title.
  model.filter()->SetFilterString(QString());
  const QModelIndex idx_with_title = FindSong(&model, u"track03.flac"_s);
  ASSERT_TRUE(idx_with_title.isValid());
  view.setCurrentIndex(idx_with_title);
  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "SearchForThis", Qt::DirectConnection));
  EXPECT_EQ(u"title:\"Title\""_s, search_field->text());

  view.SetFilterWidget(nullptr);

}

// Regression test: the other artists of an album were found by the album name, so "Show in various artists" offered to move the songs of another album with the same name, like "Greatest Hits" of another artist.
TEST(CollectionViewTest, OtherArtistsOfAlbumAreFromTheSameDirectory) {

  const SongList selected_songs = SongList() << MakeSong(u"Queen"_s, u"Greatest Hits"_s, u"/music/Greatest Hits/01.flac"_s);
  const SongList album_songs = SongList() << selected_songs
                                          << MakeSong(u"David Bowie"_s, u"Greatest Hits"_s, u"/music/Greatest Hits/02.flac"_s)
                                          << MakeSong(u"David Bowie"_s, u"Greatest Hits"_s, u"/music/Greatest Hits/03.flac"_s)
                                          << MakeSong(u"ABBA"_s, u"Greatest Hits"_s, u"/music/ABBA/Greatest Hits/01.flac"_s);

  EXPECT_EQ(QStringList() << u"David Bowie"_s, CollectionView::OtherArtistsOfAlbum(selected_songs, album_songs));

}

TEST(CollectionViewTest, OtherArtistsOfAlbumAreNotSelectedArtists) {

  const SongList selected_songs = SongList() << MakeSong(u"Queen"_s, u"Album"_s, u"/music/Album/01.flac"_s)
                                             << MakeSong(u"David Bowie"_s, u"Album"_s, u"/music/Album/02.flac"_s);
  const SongList album_songs = SongList() << selected_songs
                                          << MakeSong(u"Queen"_s, u"Album"_s, u"/music/Album/03.flac"_s)
                                          << MakeSong(u"ABBA"_s, u"Album"_s, u"/music/Album/04.flac"_s);

  EXPECT_EQ(QStringList() << u"ABBA"_s, CollectionView::OtherArtistsOfAlbum(selected_songs, album_songs));

}

}  // namespace
