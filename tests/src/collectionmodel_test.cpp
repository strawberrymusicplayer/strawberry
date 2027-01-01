/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>
#include <memory>

#include "gtest_include.h"

#include <QMap>
#include <QString>
#include <QDateTime>
#include <QStringList>
#include <QUrl>
#include <QThread>
#include <QSignalSpy>
#include <QColor>
#include <QGuiApplication>
#include <QImage>
#include <QPixmap>
#include <QPixmapCache>
#include <QNetworkDiskCache>
#include <QNetworkCacheMetaData>
#include <QScopeGuard>
#include <QHash>
#include <QSet>
#include <QTimer>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QCoreApplication>
#include <QPersistentModelIndex>
#include <QItemSelectionModel>
#include <QMimeData>
#include <QScrollBar>
#include <QTranslator>
#include <QTreeView>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QRecursiveMutex>
#include <QtDebug>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/database.h"
#include "core/memorydatabase.h"
#include "core/songmimedata.h"
#include "collection/collectionmanager.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmodel.h"
#include "collection/collectionfilter.h"
#include "settings/settings.h"
#include "constants/collectionsettings.h"
#include "constants/coverssettings.h"
#include "covermanager/albumcoverloader.h"
#include "tagger/taggerclient.h"
#include "collection/collectiontreeview.h"

using namespace Qt::Literals::StringLiterals;
using std::make_unique;
using std::make_shared;

// clazy:excludeall=non-pod-global-static,returning-void-expression

namespace {

// Makes the collection model of the view settable, it's set by the subclasses of the view.
class TestCollectionTreeView : public CollectionTreeView {
 public:
  explicit TestCollectionTreeView(CollectionModel *collection_model) {
    SetCollectionModel(collection_model);
    setModel(collection_model->filter());
  }

 protected:
  QString EmptyTitleText() const override { return QString(); }
  QString EmptyText() const override { return QString(); }
  void EmptyClicked() override {}
};

class CollectionModelTest : public ::testing::Test {
 public:
  CollectionModelTest() : collection_filter_(nullptr), added_dir_(false), song_number_(0) {}

 protected:
  void SetUp() override {
    database_ = make_shared<MemoryDatabase>(nullptr);
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    model_ = make_unique<CollectionModel>(backend_, nullptr);
    collection_filter_ = model_->filter();

    added_dir_ = false;

  }

  void TearDown() override {

    // Database doesn't close its connection when deleted, unlike MemoryDatabase, so close it, also after a failed assertion, otherwise the database file stays open.
    model_.reset();
    backend_.reset();
    if (database_) {
      database_->Close();
      database_.reset();
    }

  }

  // Waits until the model was reset the given number of times, since the update timer is not active while the songs are loaded, so Drain() can return before they are added.
  // Each reload resets the model twice, when it starts and when the songs are loaded.
  static bool WaitForResets(QSignalSpy *spy, const int count, const int timeout_ms = 60000) {
    QElapsedTimer timer;
    timer.start();
    while (spy->count() < count) {
      if (timer.elapsed() > timeout_ms) return false;
      spy->wait(100);
    }
    return true;
  }

  // Uses a database file instead of the memory database, since the songs are loaded in another thread, which has its own connection, and a memory database is not shared between connections.
  void UseDatabaseFile() {
    ASSERT_TRUE(temp_dir_.isValid());
    // Delete the memory database before creating the new one, since deleting a database logs all connections which are still open, also the ones of the new database.
    model_.reset();
    backend_.reset();
    database_.reset();
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    model_ = make_unique<CollectionModel>(backend_, nullptr);
    collection_filter_ = model_->filter();
    added_dir_ = false;
  }

  Song AddSong(Song &song) {
    song.set_directory_id(1);
    if (song.mtime() == 0) song.set_mtime(1);
    if (song.ctime() == 0) song.set_ctime(1);
    if (song.url().isEmpty()) song.set_url(QUrl(QStringLiteral("file:///tmp/foo%1").arg(++song_number_)));
    if (song.filesize() == -1) song.set_filesize(1);

    if (!added_dir_) {
      backend_->AddDirectory(u"/tmp"_s);
      added_dir_ = true;
    }

    QEventLoop loop;
    QObject::connect(&*model_, &CollectionModel::rowsInserted, &loop, &QEventLoop::quit);
    backend_->AddOrUpdateSongs(SongList() << song);
    loop.exec();

    return song;
  }

  Song AddSong(const QString &title, const QString &artist, const QString &album, const int length) {
    Song song;
    song.Init(title, artist, album, length);
    song.set_mtime(0);
    song.set_ctime(0);
    return AddSong(song);
  }

  // Build n distinct songs spread over a few artists/albums, all tagged so different batches don't collide.
  SongList MakeSongs(const int n, const QString &tag) {
    SongList songs;
    songs.reserve(n);
    for (int i = 0; i < n; ++i) {
      const QString num = QString::number(i);
      const QString artist = tag + u"_artist_"_s + QString::number(i % 50);
      Song song;
      song.Init(tag + u"_title_"_s + num, artist, tag + u"_album_"_s + QString::number(i % 200), 123);
      song.set_albumartist(artist);
      song.set_directory_id(1);
      song.set_mtime(1);
      song.set_ctime(1);
      song.set_url(QUrl(u"file:///tmp/"_s + tag + u'_' + num + u".flac"_s));
      song.set_filesize(1);
      songs << song;  // clazy:exclude=reserve-candidates
    }
    return songs;
  }

  static Song MakeSongWithId(const int id, const QString &artist, const QString &album) {
    Song song;
    song.Init(u"Title"_s, artist, album, 123);
    song.set_id(id);
    song.set_url(QUrl(u"file:///tmp/song"_s + QString::number(id)));
    return song;
  }

  static Song MakeSongForDirectory(const QString &title, const QString &artist, const QString &album, const QString &filename) {
    Song song;
    song.Init(title, artist, album, 1);
    song.set_directory_id(1);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_url(QUrl(u"file:///tmp/"_s + filename));
    song.set_filesize(1);
    return song;
  }

  // The songs shown by the filter.
  SongList VisibleSongs(const QModelIndex &parent = QModelIndex()) const {
    SongList songs;
    for (int row = 0; row < collection_filter_->rowCount(parent); ++row) {
      const QModelIndex idx = collection_filter_->index(row, 0, parent);
      const CollectionItem *item = model_->IndexToItem(collection_filter_->mapToSource(idx));
      if (item->type == CollectionItem::Type::Song) {
        songs << item->metadata;
      }
      else {
        songs << VisibleSongs(idx);
      }
    }
    return songs;
  }

  CollectionItem *ItemForSongId(const int id) {
    const QList<CollectionItem*> nodes = model_->song_nodes();
    for (CollectionItem *node : nodes) {
      if (node->metadata.id() == id) return node;
    }
    return nullptr;
  }

  // Pump the event loop until the model's update timer has been continuously idle for a stretch.
  // The idle window must outlast the gap a Reset's async SQL reload leaves before it re-arms the timer, or we'd stop mid-reload.
  void Drain(const int max_ms = 60000) {
    QTimer *timer = model_->findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
    QElapsedTimer total;
    total.start();
    QElapsedTimer idle;
    idle.start();
    while (total.elapsed() < max_ms) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
      if (timer && timer->isActive()) {
        idle.restart();
        continue;
      }
      if (idle.elapsed() >= 250) break;
    }
  }

  QTemporaryDir temp_dir_;
  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> backend_;
  ScopedPtr<CollectionModel> model_;
  CollectionFilter *collection_filter_;

  bool added_dir_;
  int song_number_;
};

TEST_F(CollectionModelTest, Initialization) {
  EXPECT_EQ(0, model_->rowCount(QModelIndex()));
}

TEST_F(CollectionModelTest, WithInitialArtists) {

  AddSong(u"Title"_s, u"Artist 1"_s, u"Album"_s, 123);
  AddSong(u"Title"_s, u"Artist 2"_s, u"Album"_s, 123);
  AddSong(u"Title"_s, u"Foo"_s, u"Album"_s, 123);

  ASSERT_EQ(5, collection_filter_->rowCount(QModelIndex()));
  EXPECT_EQ(u"A"_s, collection_filter_->index(0, 0, QModelIndex()).data().toString());
  EXPECT_EQ(u"Artist 1"_s, collection_filter_->index(1, 0, QModelIndex()).data().toString());
  EXPECT_EQ(u"Artist 2"_s, collection_filter_->index(2, 0, QModelIndex()).data().toString());
  EXPECT_EQ(u"F"_s, collection_filter_->index(3, 0, QModelIndex()).data().toString());
  EXPECT_EQ(u"Foo"_s, collection_filter_->index(4, 0, QModelIndex()).data().toString());

}

TEST_F(CollectionModelTest, CompilationAlbums) {

  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_compilation(true);
  song.set_mtime(0);
  song.set_ctime(0);

  AddSong(song);

  ASSERT_EQ(1, model_->rowCount(QModelIndex()));

  QModelIndex va_index = model_->index(0, 0, QModelIndex());
  EXPECT_EQ(u"Various artists"_s, va_index.data().toString());
  EXPECT_TRUE(model_->hasChildren(va_index));
  ASSERT_EQ(model_->rowCount(va_index), 1);

  QModelIndex album_index = model_->index(0, 0, va_index);
  EXPECT_EQ(model_->data(album_index).toString(), u"Album"_s);
  EXPECT_TRUE(model_->hasChildren(album_index));

}

// The text of the node with the compilations is translated, the key of the container isn't.
TEST_F(CollectionModelTest, VariousArtistsIsTranslated) {

  class VariousArtistsTranslator : public QTranslator {
   public:
    QString translate(const char *context, const char *source_text, const char *disambiguation, const int n) const override {
      Q_UNUSED(disambiguation)
      Q_UNUSED(n)
      if (qstrcmp(context, "CollectionModel") != 0 || qstrcmp(source_text, "Various artists") != 0) return QString();
      return u"Diverse artister"_s;
    }
    bool isEmpty() const override { return false; }
  };

  VariousArtistsTranslator translator;
  ASSERT_TRUE(QCoreApplication::installTranslator(&translator));

  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_compilation(true);
  song.set_mtime(0);
  song.set_ctime(0);
  AddSong(song);

  ASSERT_EQ(1, model_->rowCount(QModelIndex()));
  const QModelIndex various_artists_index = model_->index(0, 0, QModelIndex());
  EXPECT_EQ(u"Diverse artister"_s, various_artists_index.data().toString());
  EXPECT_EQ(u"\\Various artists"_s, model_->data(various_artists_index, CollectionModel::Role_ContainerKey).toString());

}

TEST_F(CollectionModelTest, NumericHeaders) {

  AddSong(u"Title"_s, u"1artist"_s, u"Album"_s, 123);
  AddSong(u"Title"_s, u"2artist"_s, u"Album"_s, 123);
  AddSong(u"Title"_s, u"0artist"_s, u"Album"_s, 123);
  AddSong(u"Title"_s, u"zartist"_s, u"Album"_s, 123);

  ASSERT_EQ(6, collection_filter_->rowCount(QModelIndex()));
  EXPECT_EQ(u"0-9"_s, collection_filter_->index(0, 0, QModelIndex()).data().toString());
  EXPECT_EQ(u"0artist"_s, collection_filter_->index(1, 0, QModelIndex()).data().toString());
  EXPECT_EQ(u"1artist"_s, collection_filter_->index(2, 0, QModelIndex()).data().toString());
  EXPECT_EQ(u"2artist"_s, collection_filter_->index(3, 0, QModelIndex()).data().toString());
  EXPECT_EQ(u"Z"_s, collection_filter_->index(4, 0, QModelIndex()).data().toString());
  EXPECT_EQ(u"zartist"_s, collection_filter_->index(5, 0, QModelIndex()).data().toString());

}

// Regression test: unknown years, sample rates, bit depths and bitrates are -1, their dividers showed "-001", "-1" or "0" instead of "Unknown".
TEST_F(CollectionModelTest, UnknownNumberHeaders) {

  // The songs are loaded again in another thread when the grouping is changed.
  UseDatabaseFile();

  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_year(-1);
  song.set_originalyear(-1);
  song.set_samplerate(-1);
  song.set_bitdepth(-1);
  song.set_bitrate(-1);
  AddSong(song);

  const QList<CollectionModel::GroupBy> group_bys = QList<CollectionModel::GroupBy>() << CollectionModel::GroupBy::YearAlbum << CollectionModel::GroupBy::OriginalYearAlbum << CollectionModel::GroupBy::Year << CollectionModel::GroupBy::Samplerate << CollectionModel::GroupBy::Bitdepth << CollectionModel::GroupBy::Bitrate;
  for (const CollectionModel::GroupBy group_by : group_bys) {
    QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
    model_->SetGroupBy(CollectionModel::Grouping(group_by));
    ASSERT_TRUE(WaitForResets(&spy_reset, 1));
    Drain();
    ASSERT_EQ(2, collection_filter_->rowCount(QModelIndex())) << static_cast<int>(group_by);
    const QModelIndex divider_index = collection_filter_->index(0, 0, QModelIndex());
    ASSERT_TRUE(divider_index.data(CollectionModel::Role_IsDivider).toBool()) << static_cast<int>(group_by);
    EXPECT_EQ(u"Unknown"_s, divider_index.data().toString()) << static_cast<int>(group_by) << ": " << divider_index.data().toString().toStdString();
  }

}

// Regression test: the sort texts of sample rates and bitrates were padded to fewer digits than they have, they're compared as text, so 192000 was sorted before 44100, and 1411 before 320.
TEST_F(CollectionModelTest, SamplerateAndBitrateHeadersAreSortedByNumber) {

  // The songs are loaded again in another thread when the grouping is changed.
  UseDatabaseFile();

  const QList<QPair<int, int>> samplerates_and_bitrates = QList<QPair<int, int>>() << qMakePair(192000, 1411) << qMakePair(8000, 320) << qMakePair(2822400, 5645) << qMakePair(44100, 96);
  for (const QPair<int, int> &samplerate_and_bitrate : samplerates_and_bitrates) {
    Song song;
    song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
    song.set_samplerate(samplerate_and_bitrate.first);
    song.set_bitrate(samplerate_and_bitrate.second);
    AddSong(song);
  }

  // Each divider is followed by the item with the same number.
  const auto top_level_texts = [this](const CollectionModel::GroupBy group_by) {
    QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
    model_->SetGroupBy(CollectionModel::Grouping(group_by));
    WaitForResets(&spy_reset, 1);
    Drain();
    QStringList texts;
    for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
      texts << collection_filter_->index(row, 0, QModelIndex()).data().toString();
    }
    return texts;
  };
  EXPECT_EQ(QStringList() << u"8000"_s << u"8000"_s << u"44100"_s << u"44100"_s << u"192000"_s << u"192000"_s << u"2822400"_s << u"2822400"_s, top_level_texts(CollectionModel::GroupBy::Samplerate));
  EXPECT_EQ(QStringList() << u"96"_s << u"96"_s << u"320"_s << u"320"_s << u"1411"_s << u"1411"_s << u"5645"_s << u"5645"_s, top_level_texts(CollectionModel::GroupBy::Bitrate));

}

// Regression test: formats were sorted by the text shown, so 192 kHz was sorted before 44.1 kHz, and 8 kHz after 48 kHz.
TEST_F(CollectionModelTest, FormatHeadersAreSortedByNumber) {

  // The songs are loaded again in another thread when the grouping is changed.
  UseDatabaseFile();

  const auto add_song = [this](const Song::FileType filetype, const int samplerate, const int bitdepth) {
    Song song;
    song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
    song.set_filetype(filetype);
    song.set_samplerate(samplerate);
    song.set_bitdepth(bitdepth);
    AddSong(song);
  };
  add_song(Song::FileType::WavPack, 8000, 16);
  add_song(Song::FileType::FLAC, 192000, 24);
  add_song(Song::FileType::FLAC, 48000, 24);
  add_song(Song::FileType::FLAC, 44100, 24);
  add_song(Song::FileType::FLAC, 44100, 8);
  add_song(Song::FileType::FLAC, 44100, 16);
  add_song(Song::FileType::FLAC, 44100, -1);
  add_song(Song::FileType::FLAC, 8000, 16);
  // The bitdepth isn't shown without a samplerate, so these are in the same container.
  add_song(Song::FileType::FLAC, -1, 24);
  add_song(Song::FileType::FLAC, -1, 16);

  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
  model_->SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::Format));
  WaitForResets(&spy_reset, 1);
  Drain();
  QStringList texts;
  for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
    texts << collection_filter_->index(row, 0, QModelIndex()).data().toString();
  }
  EXPECT_EQ(QStringList() << u"F"_s << u"FLAC"_s << u"FLAC (8/16)"_s << u"FLAC (44.1)"_s << u"FLAC (44.1/8)"_s << u"FLAC (44.1/16)"_s << u"FLAC (44.1/24)"_s << u"FLAC (48/24)"_s << u"FLAC (192/24)"_s << u"W"_s << u"WavPack (8/16)"_s, texts);

}

// Regression test: the sort text and the divider of a container were only set when it was created, an artist kept its place when the sort tag of its songs was changed.
TEST_F(CollectionModelTest, ContainerIsSortedAgainWhenSortTagChanges) {

  const QStringList albums = QStringList() << u"Hot Rats"_s << u"Apostrophe"_s;
  for (const QString &album : albums) {
    Song song;
    song.Init(u"Title"_s, u"Frank Zappa"_s, album, 123);
    song.set_albumartist(u"Frank Zappa"_s);
    AddSong(song);
  }
  Song song;
  song.Init(u"Title"_s, u"Cream"_s, u"Disraeli Gears"_s, 123);
  song.set_albumartist(u"Cream"_s);
  AddSong(song);

  const auto top_level_texts = [this]() {
    QStringList texts;
    for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
      texts << collection_filter_->index(row, 0, QModelIndex()).data().toString();
    }
    return texts;
  };
  ASSERT_EQ(QStringList() << u"C"_s << u"Cream"_s << u"F"_s << u"Frank Zappa"_s, top_level_texts());

  // The songs are changed one by one, like when they're in different directories.
  const QList<CollectionItem*> song_nodes = model_->song_nodes();
  for (const CollectionItem *node : song_nodes) {
    if (node->metadata.albumartist() != u"Frank Zappa"_s) continue;
    Song changed_song = node->metadata;
    changed_song.set_albumartistsort(u"Zappa, Frank"_s);
    model_->AddReAddOrUpdate(SongList() << changed_song);
    Drain();
  }

  EXPECT_EQ(QStringList() << u"C"_s << u"Cream"_s << u"Z"_s << u"Frank Zappa"_s, top_level_texts());

}

// Regression test: the songs outside album containers were sorted by the title also when they have a title sort tag, only the containers used the sort tags.
TEST_F(CollectionModelTest, SongsOutsideAlbumsAreSortedByTitleSortTag) {

  const QString use_sort_tags_key = QLatin1String(CollectionSettings::kSettingsGroup) + u'/' + QLatin1String(CollectionSettings::kUseSortTags);
  const auto remove_use_sort_tags = qScopeGuard([use_sort_tags_key]() { Settings().remove(use_sort_tags_key); });
  Settings().remove(use_sort_tags_key);

  // The songs are loaded again in another thread when the grouping or the settings are changed.
  UseDatabaseFile();

  const QStringList titles = QStringList() << u"The Alpha"_s << u"Beta"_s << u"Gamma"_s;
  for (const QString &title : titles) {
    Song song;
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_genre(u"Genre"_s);
    if (title == u"Gamma"_s) song.set_titlesort(u"Aardvark"_s);
    AddSong(song);
  }

  const auto song_titles = [this]() {
    QStringList texts;
    for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
      const QModelIndex container_index = collection_filter_->index(row, 0, QModelIndex());
      for (int child_row = 0; child_row < collection_filter_->rowCount(container_index); ++child_row) {
        texts << collection_filter_->index(child_row, 0, container_index).data().toString();
      }
    }
    return texts;
  };

  {
    QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
    model_->SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::Genre));
    ASSERT_TRUE(WaitForResets(&spy_reset, 2));
    Drain();
  }
  EXPECT_EQ(QStringList() << u"Gamma"_s << u"Beta"_s << u"The Alpha"_s, song_titles());

  // The song is moved when only its title sort tag is changed.
  const QList<CollectionItem*> song_nodes = model_->song_nodes();
  for (const CollectionItem *node : song_nodes) {
    if (node->metadata.title() != u"The Alpha"_s) continue;
    Song changed_song = node->metadata;
    changed_song.set_titlesort(u"Alpha, The"_s);
    backend_->AddOrUpdateSongs(SongList() << changed_song);
    break;
  }
  Drain();
  EXPECT_EQ(QStringList() << u"Gamma"_s << u"The Alpha"_s << u"Beta"_s, song_titles());

  // The titles are used when sort tags are turned off.
  Settings().setValue(use_sort_tags_key, false);
  {
    QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
    model_->ReloadSettings();
    ASSERT_TRUE(WaitForResets(&spy_reset, 2));
    Drain();
  }
  EXPECT_EQ(QStringList() << u"Beta"_s << u"Gamma"_s << u"The Alpha"_s, song_titles());

}

// Regression test: the tree is sorted locale-aware, but the child songs were sorted by the Unicode values, so the songs added to a playlist from a container were in another order than in the tree when a name started with an accented letter.
TEST_F(CollectionModelTest, ChildSongsAreInTreeOrder) {

  if (QString::localeAwareCompare(u"élan"_s, u"zoo"_s) >= 0) GTEST_SKIP() << "The locale doesn't sort accented letters with the letter.";

  Song zoo_song;
  zoo_song.Init(u"Title"_s, u"Artist"_s, u"Zoo"_s, 123);
  AddSong(zoo_song);
  Song elan_song;
  elan_song.Init(u"Title"_s, u"Artist"_s, u"Élan"_s, 123);
  AddSong(elan_song);

  // The top level also has the divider.
  QModelIndex artist_index;
  for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
    const QModelIndex idx = collection_filter_->index(row, 0, QModelIndex());
    if (idx.data(CollectionModel::Role_Type).value<CollectionItem::Type>() == CollectionItem::Type::Container) artist_index = idx;
  }
  ASSERT_TRUE(artist_index.isValid());
  QStringList tree_albums;
  for (int row = 0; row < collection_filter_->rowCount(artist_index); ++row) {
    tree_albums << collection_filter_->index(row, 0, artist_index).data().toString();
  }
  ASSERT_EQ(QStringList() << u"Élan"_s << u"Zoo"_s, tree_albums);

  const auto albums = [](const SongList &songs) {
    QStringList song_albums;
    for (const Song &song : songs) song_albums << song.album();
    return song_albums;
  };
  EXPECT_EQ(tree_albums, albums(model_->GetChildSongs(collection_filter_->mapToSource(artist_index))));
  EXPECT_EQ(tree_albums, albums(collection_filter_->GetChildSongs(QModelIndexList() << artist_index)));

}

// Regression test: the sort text of a container was set from each changed song, so a container whose songs have different sort texts, like when only some have a sort tag, was moved each time one of them was played.
TEST_F(CollectionModelTest, ContainerIsNotMovedWhenSongWithOtherSortTextIsPlayed) {

  Song tagged_song;
  tagged_song.Init(u"Title"_s, u"Frank Zappa"_s, u"Hot Rats"_s, 123);
  tagged_song.set_albumartist(u"Frank Zappa"_s);
  tagged_song.set_albumartistsort(u"Zappa, Frank"_s);
  AddSong(tagged_song);
  Song untagged_song;
  untagged_song.Init(u"Title"_s, u"Frank Zappa"_s, u"Apostrophe"_s, 123);
  untagged_song.set_albumartist(u"Frank Zappa"_s);
  AddSong(untagged_song);

  const auto top_level_texts = [this]() {
    QStringList texts;
    for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
      texts << collection_filter_->index(row, 0, QModelIndex()).data().toString();
    }
    return texts;
  };
  const QStringList texts = top_level_texts();
  ASSERT_EQ(2, texts.count());

  // Both songs are played, the statistics are changed one by one.
  for (int i = 0; i < 2; ++i) {
    const QList<CollectionItem*> song_nodes = model_->song_nodes();
    for (const CollectionItem *node : song_nodes) {
      Song played_song = node->metadata;
      played_song.set_playcount(played_song.playcount() + 1);
      model_->AddReAddOrUpdate(SongList() << played_song);
      Drain();
      EXPECT_EQ(texts, top_level_texts()) << played_song.album().toStdString();
    }
  }

}

TEST_F(CollectionModelTest, ContainerIsMovedWhenSongWithItsSortTextIsRemoved) {

  Song tagged_song;
  tagged_song.Init(u"Title"_s, u"Frank Zappa"_s, u"Hot Rats"_s, 123);
  tagged_song.set_albumartist(u"Frank Zappa"_s);
  tagged_song.set_albumartistsort(u"Zappa, Frank"_s);
  tagged_song = AddSong(tagged_song);
  tagged_song.set_id(1);
  Song untagged_song;
  untagged_song.Init(u"Title"_s, u"Frank Zappa"_s, u"Apostrophe"_s, 123);
  untagged_song.set_albumartist(u"Frank Zappa"_s);
  AddSong(untagged_song);
  AddSong(u"Title"_s, u"Gentle Giant"_s, u"Octopus"_s, 123);
  Drain();

  const auto top_level_texts = [this]() {
    QStringList texts;
    for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
      texts << collection_filter_->index(row, 0, QModelIndex()).data().toString();
    }
    return texts;
  };
  EXPECT_EQ(QStringList() << u"G"_s << u"Gentle Giant"_s << u"Z"_s << u"Frank Zappa"_s, top_level_texts());

  QEventLoop loop;
  QObject::connect(&*model_, &CollectionModel::rowsRemoved, &loop, &QEventLoop::quit);
  backend_->DeleteSongs(SongList() << tagged_song);
  loop.exec();
  Drain();

  EXPECT_EQ(QStringList() << u"F"_s << u"Frank Zappa"_s << u"G"_s << u"Gentle Giant"_s, top_level_texts());

}

// Regression test: a song with another container key below the top level, like when the album was renamed, is removed and added again, the top level container got its sort text from the other songs before the song was added again.
TEST_F(CollectionModelTest, ContainerIsNotMovedWhenSongWithItsSortTextIsMovedToOtherAlbum) {

  Song tagged_song;
  tagged_song.Init(u"Title"_s, u"Frank Zappa"_s, u"Hot Rats"_s, 123);
  tagged_song.set_albumartist(u"Frank Zappa"_s);
  tagged_song.set_albumartistsort(u"Zappa, Frank"_s);
  AddSong(tagged_song);
  Song untagged_song;
  untagged_song.Init(u"Title"_s, u"Frank Zappa"_s, u"Apostrophe"_s, 123);
  untagged_song.set_albumartist(u"Frank Zappa"_s);
  AddSong(untagged_song);
  AddSong(u"Title"_s, u"Gentle Giant"_s, u"Octopus"_s, 123);
  Drain();

  const auto top_level_texts = [this]() {
    QStringList texts;
    for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
      texts << collection_filter_->index(row, 0, QModelIndex()).data().toString();
    }
    return texts;
  };
  const QStringList expected_texts = QStringList() << u"G"_s << u"Gentle Giant"_s << u"Z"_s << u"Frank Zappa"_s;
  ASSERT_EQ(expected_texts, top_level_texts());

  Song renamed_song;
  const QList<CollectionItem*> song_nodes = model_->song_nodes();
  for (const CollectionItem *node : song_nodes) {
    if (node->metadata.album() == u"Hot Rats"_s) renamed_song = node->metadata;
  }
  ASSERT_TRUE(renamed_song.is_valid());
  renamed_song.set_album(u"Hot Rats (Remaster)"_s);
  model_->AddReAddOrUpdate(SongList() << renamed_song);
  Drain();

  EXPECT_EQ(expected_texts, top_level_texts());

}

// Regression test: when the only album of an artist was changed, the song was removed before it was added again, so the artist was removed and created again, it was collapsed and lost the selection.
TEST_F(CollectionModelTest, ContainerIsKeptInViewWhenItsOnlyAlbumChanges) {

  AddSong(u"Title 1"_s, u"Artist"_s, u"Album"_s, 123);
  Song compilation_song;
  compilation_song.Init(u"Title 2"_s, u"Other"_s, u"Compilation"_s, 123);
  compilation_song.set_compilation(true);
  AddSong(compilation_song);
  Drain();

  const auto top_level_index = [this](const QString &text) {
    for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
      const QModelIndex idx = collection_filter_->index(row, 0, QModelIndex());
      if (idx.data().toString() == text) return idx;
    }
    return QModelIndex();
  };

  // With a filter, the containers are only shown while one of their songs is.
  const QStringList filter_strings = QStringList() << QString() << u"title"_s;
  for (const QString &filter_string : filter_strings) {
    collection_filter_->SetFilterString(filter_string);
    const QStringList containers = QStringList() << u"Artist"_s << u"Various artists"_s;
    for (const QString &container : containers) {
      SCOPED_TRACE(QString(container + u" / "_s + filter_string).toStdString());
      QTreeView view;
      view.setModel(collection_filter_);
      const QPersistentModelIndex container_index = top_level_index(container);
      ASSERT_TRUE(container_index.isValid());
      view.expand(container_index);
      view.setCurrentIndex(container_index);
      ASSERT_TRUE(view.isExpanded(container_index));

      Song changed_song;
      const QList<CollectionItem*> song_nodes = model_->song_nodes();
      for (const CollectionItem *node : song_nodes) {
        if (node->metadata.is_compilation() == (container == u"Various artists"_s)) changed_song = node->metadata;
      }
      ASSERT_TRUE(changed_song.is_valid());
      const QString new_album = changed_song.album() + u" (Remaster)"_s;
      changed_song.set_album(new_album);
      model_->AddReAddOrUpdate(SongList() << changed_song);
      Drain();

      ASSERT_TRUE(container_index.isValid());
      EXPECT_TRUE(view.isExpanded(container_index));
      EXPECT_EQ(QModelIndex(container_index), view.currentIndex());
      EXPECT_TRUE(view.selectionModel()->isSelected(container_index));

      // The old album is removed.
      ASSERT_EQ(1, collection_filter_->rowCount(container_index));
      const QModelIndex album_index = collection_filter_->index(0, 0, container_index);
      EXPECT_EQ(new_album, album_index.data().toString());
      EXPECT_EQ(1, collection_filter_->rowCount(album_index));
      EXPECT_EQ(2, model_->song_nodes().count());
      EXPECT_EQ(2, model_->container_nodes(1).count());
    }
  }

}

// Regression test: the keys of the levels of a container were joined with a dash, so artist "A-B" with album "C" and artist "A" with album "B-C" were in the same album container, and so were the albums of an artist called "Various artists" and the compilations.
TEST_F(CollectionModelTest, ContainersWithDashesInNamesAreSeparate) {

  UseDatabaseFile();
  AddSong(u"Title 1"_s, u"A-B"_s, u"C"_s, 123);
  AddSong(u"Title 2"_s, u"A"_s, u"B-C"_s, 123);
  Song various_artists_song;
  various_artists_song.Init(u"Title 3"_s, u"Various artists"_s, u"Album"_s, 123);
  various_artists_song.set_mtime(0);
  various_artists_song.set_ctime(0);
  AddSong(various_artists_song);
  Song compilation_song;
  compilation_song.Init(u"Title 4"_s, u"Artist"_s, u"Album"_s, 123);
  compilation_song.set_compilation(true);
  compilation_song.set_mtime(0);
  compilation_song.set_ctime(0);
  AddSong(compilation_song);

  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
  model_->SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::Artist, CollectionModel::GroupBy::Album));
  // The model is reset when it starts loading the songs, and again when they're loaded.
  ASSERT_TRUE(WaitForResets(&spy_reset, 2));
  Drain();

  ASSERT_EQ(4, model_->song_nodes().count());
  EXPECT_EQ(4, model_->container_nodes(1).count());
  for (CollectionItem *album_item : model_->container_nodes(1)) {
    EXPECT_EQ(1, album_item->children.count()) << album_item->container_key.toStdString();
  }

}

// Regression test: the album artist, the album, the album ID and the grouping were joined with a dash in the key of an album container, so when grouping by album, "Best" by "Jay-Z" and "Z-Best" by "Jay" were shown as one album.
TEST_F(CollectionModelTest, AlbumsWithDashesInNamesAreSeparate) {

  UseDatabaseFile();

  const auto add_song = [this](const QString &artist, const QString &album, const QString &album_id, const QString &grouping) {
    Song song;
    song.Init(u"Title"_s, artist, album, 123);
    song.set_album_id(album_id);
    song.set_grouping(grouping);
    song.set_year(2000);
    song.set_disc(1);
    song.set_mtime(0);
    song.set_ctime(0);
    AddSong(song);
  };

  add_song(u"Jay-Z"_s, u"Best"_s, QString(), QString());
  add_song(u"Jay"_s, u"Z-Best"_s, QString(), QString());
  // The album artist has the year, for the groupings with the year between the album artist and the album.
  add_song(u"X-2000"_s, u"Y"_s, QString(), QString());
  add_song(u"X"_s, u"2000-Y"_s, QString(), QString());
  // The album ID and the grouping.
  add_song(u"Artist"_s, u"Album-1"_s, QString(), QString());
  add_song(u"Artist"_s, u"Album"_s, u"1"_s, QString());
  add_song(u"Artist"_s, u"Album"_s, QString(), u"1"_s);
  // Two songs of the same album are still in the same container.
  add_song(u"Same-Artist"_s, u"Same-Album"_s, u"1-2"_s, u"3-4"_s);
  add_song(u"Same-Artist"_s, u"Same-Album"_s, u"1-2"_s, u"3-4"_s);

  const QList<CollectionModel::GroupBy> group_bys = QList<CollectionModel::GroupBy>() << CollectionModel::GroupBy::Album
                                                                                      << CollectionModel::GroupBy::AlbumDisc
                                                                                      << CollectionModel::GroupBy::YearAlbum
                                                                                      << CollectionModel::GroupBy::YearAlbumDisc
                                                                                      << CollectionModel::GroupBy::OriginalYearAlbum
                                                                                      << CollectionModel::GroupBy::OriginalYearAlbumDisc;
  for (const CollectionModel::GroupBy group_by : group_bys) {
    QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
    model_->SetGroupBy(CollectionModel::Grouping(group_by), true);
    // The model is reset when it starts loading the songs, and again when they're loaded.
    ASSERT_TRUE(WaitForResets(&spy_reset, 2));
    Drain();
    ASSERT_EQ(9, model_->song_nodes().count());
    EXPECT_EQ(8, model_->container_nodes(0).count()) << static_cast<int>(group_by);
  }

}

// Regression test: the title of a song which became a compilation by being set or detected as one, not by its tag, was shown with the artist, but the view wasn't informed.
TEST_F(CollectionModelTest, SongTitleIsUpdatedWhenItBecomesCompilation) {

  // Grouped by genre only, the song stays in the same container when it becomes a compilation, the albums of other artists than compilations are separated by the album artist.
  UseDatabaseFile();
  AddSong(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
  model_->SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::Genre));
  // The model is reset when it starts loading the songs, and again when they're loaded.
  ASSERT_TRUE(WaitForResets(&spy_reset, 2));
  Drain();

  const QList<CollectionItem*> song_nodes = model_->song_nodes();
  ASSERT_EQ(1, song_nodes.count());
  const QModelIndex song_index = model_->ItemToIndex(song_nodes.first());
  ASSERT_EQ(u"Title"_s, song_index.data().toString());

  Song compilation_song = song_nodes.first()->metadata;
  compilation_song.set_compilation_on(true);
  QSignalSpy spy_data_changed(&*model_, &CollectionModel::dataChanged);
  model_->AddReAddOrUpdate(SongList() << compilation_song);
  Drain();

  EXPECT_EQ(u"Artist - Title"_s, song_index.data().toString());
  const bool song_changed = std::any_of(spy_data_changed.cbegin(), spy_data_changed.cend(), [&song_index](const QList<QVariant> &arguments) { return arguments.at(0).toModelIndex() == song_index; });
  EXPECT_TRUE(song_changed);

}

TEST_F(CollectionModelTest, MixedCaseHeaders) {

  AddSong(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  AddSong(u"Title"_s, u"artist"_s, u"Album"_s, 123);

  ASSERT_EQ(3, collection_filter_->rowCount(QModelIndex()));
  EXPECT_EQ(u"A"_s, collection_filter_->index(0, 0, QModelIndex()).data().toString());
  EXPECT_EQ(u"Artist"_s, collection_filter_->index(1, 0, QModelIndex()).data().toString());
  EXPECT_EQ(u"artist"_s, collection_filter_->index(2, 0, QModelIndex()).data().toString());

}

TEST_F(CollectionModelTest, UnknownArtists) {

  AddSong(u"Title"_s, ""_L1, u"Album"_s, 123);

  ASSERT_EQ(1, model_->rowCount(QModelIndex()));
  QModelIndex unknown_index = model_->index(0, 0, QModelIndex());
  EXPECT_EQ(u"Unknown"_s, unknown_index.data().toString());

  ASSERT_EQ(1, model_->rowCount(unknown_index));
  EXPECT_EQ(u"Album"_s, model_->index(0, 0, unknown_index).data().toString());

}

TEST_F(CollectionModelTest, UnknownAlbums) {

  AddSong(u"Title"_s, u"Artist"_s, ""_L1, 123);
  AddSong(u"Title"_s, u"Artist"_s, u"Album"_s, 123);

  QModelIndex artist_index = model_->index(1, 0, QModelIndex());
  EXPECT_EQ(artist_index.isValid(), true);
  ASSERT_EQ(2, model_->rowCount(artist_index));

  QModelIndex unknown_album_index = model_->index(0, 0, artist_index);
  QModelIndex real_album_index = model_->index(1, 0, artist_index);

  EXPECT_EQ(u"Unknown"_s, unknown_album_index.data().toString());
  EXPECT_EQ(u"Album"_s, real_album_index.data().toString());

}

TEST_F(CollectionModelTest, VariousArtistSongs) {

  SongList songs;
  for (int i = 0 ; i < 4 ; ++i) {
    QString n = QString::number(i + 1);
    Song song;
    song.Init(u"Title "_s + n, u"Artist "_s + n, u"Album"_s, 0);
    song.set_mtime(0);
    song.set_ctime(0);
    songs << song;  // clazy:exclude=reserve-candidates
  }

  // Different ways of putting songs in "Various Artist".  Make sure they all work
  songs[0].set_compilation_detected(true);
  songs[1].set_compilation(true);
  songs[2].set_compilation_on(true);
  songs[3].set_compilation_detected(true); songs[3].set_artist(u"Various Artists"_s);

  for (int i = 0 ; i < 4 ; ++i)
    AddSong(songs[i]);

  QModelIndex artist_index = model_->index(0, 0, QModelIndex());
  ASSERT_EQ(1, model_->rowCount(artist_index));

  QModelIndex album_index = model_->index(0, 0, artist_index);
  ASSERT_EQ(4, model_->rowCount(album_index));

  EXPECT_EQ(u"Artist 1 - Title 1"_s, model_->index(0, 0, album_index).data().toString());
  EXPECT_EQ(u"Artist 2 - Title 2"_s, model_->index(1, 0, album_index).data().toString());
  EXPECT_EQ(u"Artist 3 - Title 3"_s, model_->index(2, 0, album_index).data().toString());
  EXPECT_EQ(u"Title 4"_s, model_->index(3, 0, album_index).data().toString());

}

TEST_F(CollectionModelTest, RemoveSongs) {

  Song one = AddSong(u"Title 1"_s, u"Artist"_s, u"Album"_s, 123); one.set_id(1);
  Song two = AddSong(u"Title 2"_s, u"Artist"_s, u"Album"_s, 123); two.set_id(2);
  AddSong(u"Title 3"_s, u"Artist"_s, u"Album"_s, 123);

  QModelIndex artist_index = model_->index(1, 0, QModelIndex());
  ASSERT_EQ(1, model_->rowCount(artist_index));

  QModelIndex album_index = model_->index(0, 0, artist_index);
  ASSERT_EQ(3, model_->rowCount(album_index));

  // Remove the first two songs
  QSignalSpy spy_preremove(&*model_, &CollectionModel::rowsAboutToBeRemoved);
  QSignalSpy spy_remove(&*model_, &CollectionModel::rowsRemoved);
  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);

  QEventLoop loop;
  QObject::connect(&*model_, &CollectionModel::rowsRemoved, &loop, &QEventLoop::quit);
  backend_->DeleteSongs(SongList() << one << two);
  loop.exec();

  // Title 1 and Title 2 occupy contiguous rows 0 and 1, so RemoveSiblingNodes collapses them into a single beginRemoveRows/endRemoveRows pair.
  ASSERT_EQ(1, spy_preremove.count());
  ASSERT_EQ(1, spy_remove.count());
  ASSERT_EQ(0, spy_reset.count());

  artist_index = model_->index(1, 0, QModelIndex());
  ASSERT_EQ(1, model_->rowCount(artist_index));
  album_index = model_->index(0, 0, artist_index);
  ASSERT_EQ(1, model_->rowCount(album_index));
  EXPECT_EQ(u"Title 3"_s, model_->index(0, 0, album_index).data().toString());

}

TEST_F(CollectionModelTest, RemoveEmptyAlbums) {

  Song one = AddSong(u"Title 1"_s, u"Artist"_s, u"Album 1"_s, 123); one.set_id(1);
  Song two = AddSong(u"Title 2"_s, u"Artist"_s, u"Album 2"_s, 123); two.set_id(2);
  Song three = AddSong(u"Title 3"_s, u"Artist"_s, u"Album 2"_s, 123); three.set_id(3);

  QModelIndex artist_index = model_->index(1, 0, QModelIndex());
  ASSERT_EQ(2, model_->rowCount(artist_index));

  // Remove one song from each album
  QEventLoop loop;
  QObject::connect(&*model_, &CollectionModel::rowsRemoved, &loop, &QEventLoop::quit);
  backend_->DeleteSongs(SongList() << one << two);
  loop.exec();

  // Check the model
  artist_index = model_->index(1, 0, QModelIndex());
  ASSERT_EQ(1, model_->rowCount(artist_index));

  QModelIndex album_index = model_->index(0, 0, artist_index);
  EXPECT_EQ(u"Album 2"_s, album_index.data().toString());

  ASSERT_EQ(1, model_->rowCount(album_index));
  EXPECT_EQ(u"Title 3"_s, model_->index(0, 0, album_index).data().toString());

}

TEST_F(CollectionModelTest, RemoveEmptyArtists) {

  Song one = AddSong(u"Title"_s, u"Artist"_s, u"Album"_s, 123); one.set_id(1);

  QModelIndex artist_index = model_->index(1, 0, QModelIndex());
  ASSERT_EQ(1, model_->rowCount(artist_index));

  QModelIndex album_index = model_->index(0, 0, artist_index);
  ASSERT_EQ(1, model_->rowCount(album_index));

  // The artist header is there too right?
  ASSERT_EQ(2, model_->rowCount(QModelIndex()));

  // Remove the song
  QEventLoop loop;
  QObject::connect(&*model_, &CollectionModel::rowsRemoved, &loop, &QEventLoop::quit);
  backend_->DeleteSongs(SongList() << one);
  loop.exec();

  // Everything should be gone - even the artist header
  ASSERT_EQ(0, model_->rowCount(QModelIndex()));

}

// A batch at/above the bulk threshold collapses into a layout change and emits neither per-row insert signals nor a model reset, while still producing the correct tree.
TEST_F(CollectionModelTest, BulkUpdateSuppressesPerRowSignals) {

  AddSong(u"seed"_s, u"seed"_s, u"seed"_s, 1);  // drains the ctor reset, adds the dir

  const int n = 2000;  // >= kBulkUpdateSongThreshold
  const SongList songs = MakeSongs(n, u"bulk"_s);

  QSignalSpy spy_insert(&*model_, &CollectionModel::rowsInserted);
  QSignalSpy spy_layout(&*model_, &CollectionModel::layoutChanged);
  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);

  backend_->AddOrUpdateSongs(songs);
  Drain();

  EXPECT_EQ(0, spy_insert.count());
  EXPECT_GE(spy_layout.count(), 1);
  EXPECT_EQ(0, spy_reset.count());
  EXPECT_EQ(n + 1, static_cast<int>(model_->song_nodes().count()));

}

// Regression test: removing many scattered siblings under one parent in bulk mode must leave the remaining siblings at consecutive rows, addressable through the model.
TEST_F(CollectionModelTest, BulkRemoveScatteredSiblings) {

  AddSong(u"seed"_s, u"seed"_s, u"seed"_s, 1);

  // All songs in one album, so they are siblings under the same album node.
  const int n = 2400;
  SongList songs;
  songs.reserve(n);
  for (int i = 0; i < n; ++i) {
    Song song;
    song.Init(u"sibling_"_s + QString::number(i), u"sibling_artist"_s, u"sibling_album"_s, 123);
    song.set_albumartist(u"sibling_artist"_s);
    song.set_directory_id(1);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_url(QUrl(u"file:///tmp/sibling_"_s + QString::number(i) + u".flac"_s));
    song.set_filesize(1);
    songs << song;  // clazy:exclude=reserve-candidates
  }
  backend_->AddOrUpdateSongs(songs);
  Drain();

  QHash<int, CollectionItem*> nodes_by_number;
  const QList<CollectionItem*> song_nodes = model_->song_nodes();
  for (CollectionItem *node : song_nodes) {
    if (node->metadata.title().startsWith(u"sibling_"_s)) {
      nodes_by_number.insert(node->metadata.title().mid(8).toInt(), node);
    }
  }
  ASSERT_EQ(n, nodes_by_number.count());
  CollectionItem *album = nodes_by_number.value(0)->parent;
  ASSERT_TRUE(album);
  ASSERT_EQ(n, album->children.count());

  // Remove every other song, which is more than the bulk threshold, and scattered over the siblings.
  SongList songs_to_delete;
  for (int i = 0; i < n; i += 2) {
    songs_to_delete << nodes_by_number.value(i)->metadata;
  }

  // The remaining siblings must keep their order, so expect the current order without the removed songs.
  QStringList expected_titles;
  for (CollectionItem *child : std::as_const(album->children)) {
    if (child->metadata.title().mid(8).toInt() % 2 == 1) {
      expected_titles << child->metadata.title();
    }
  }

  // A persistent index of a remaining song must be moved to its new row.
  CollectionItem *kept_node = nodes_by_number.value(n - 1);
  const QPersistentModelIndex kept_index(model_->ItemToIndex(kept_node));
  ASSERT_TRUE(kept_index.isValid());

  QSignalSpy spy_layout(&*model_, &CollectionModel::layoutChanged);
  backend_->DeleteSongs(songs_to_delete);
  Drain();
  EXPECT_GE(spy_layout.count(), 1);

  // The remaining siblings are at consecutive rows, and each row is addressable through the model.
  ASSERT_EQ(n / 2, album->children.count());
  const QModelIndex album_index = model_->ItemToIndex(album);
  ASSERT_EQ(n / 2, model_->rowCount(album_index));
  QStringList titles;
  for (int row = 0; row < album->children.count(); ++row) {
    CollectionItem *child = album->children[row];
    EXPECT_EQ(row, child->row);
    const QModelIndex child_index = model_->index(row, 0, album_index);
    EXPECT_EQ(child, model_->IndexToItem(child_index));
    EXPECT_EQ(album_index, model_->parent(child_index));
    titles << child->metadata.title();
  }
  EXPECT_EQ(expected_titles, titles);

  ASSERT_TRUE(kept_index.isValid());
  EXPECT_EQ(kept_node, model_->IndexToItem(kept_index));
  EXPECT_EQ(kept_node->row, kept_index.row());

}

// A batch below the threshold keeps the lightweight per-row path (no layout change, no reset).
TEST_F(CollectionModelTest, SmallUpdateEmitsPerRowSignals) {

  AddSong(u"seed"_s, u"seed"_s, u"seed"_s, 1);

  const int n = 10;  // < kBulkUpdateSongThreshold
  const SongList songs = MakeSongs(n, u"small"_s);

  QSignalSpy spy_insert(&*model_, &CollectionModel::rowsInserted);
  QSignalSpy spy_layout(&*model_, &CollectionModel::layoutChanged);
  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);

  backend_->AddOrUpdateSongs(songs);
  Drain();

  EXPECT_GT(spy_insert.count(), 0);
  EXPECT_EQ(0, spy_layout.count());
  EXPECT_EQ(0, spy_reset.count());
  EXPECT_EQ(n + 1, static_cast<int>(model_->song_nodes().count()));

}

// Regression for the empty/double transaction: a bulk batch must apply its changes inside a single layout-change transaction, not re-queue them into a second one.
TEST_F(CollectionModelTest, LargeBatchProducesSingleLayoutChange) {

  AddSong(u"seed"_s, u"seed"_s, u"seed"_s, 1);

  const SongList songs = MakeSongs(2000, u"once"_s);

  QSignalSpy spy_layout(&*model_, &CollectionModel::layoutChanged);
  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);

  backend_->AddOrUpdateSongs(songs);
  Drain();

  EXPECT_EQ(1, spy_layout.count());
  EXPECT_EQ(0, spy_reset.count());
  EXPECT_EQ(2001, static_cast<int>(model_->song_nodes().count()));

}

// A Reset queued behind a bulk-sized batch must be handled outside the bulk transaction:
// folding it in would tear the model down mid-layout-change and leave the begin/end signals of either transaction unbalanced.
// NOTE: data preservation across the Reset cannot be checked here - the reload runs on a worker thread, which opens its own connection to the :memory: test DB and so sees it empty;
// against a real file DB that reload restores the full collection, which is why a dropped trailing update is not actually lost in production.
// The songs are loaded in a thread pool, the model can be deleted while they are loaded, the loading must not use the model.
TEST_F(CollectionModelTest, DeletedWhileLoading) {

  UseDatabaseFile();
  AddSong(u"Title 1"_s, u"Artist 1"_s, u"Album 1"_s, 1);
  Drain();

  // Hold the database lock, so the songs are still loaded when the model is deleted.
  QRecursiveMutex *mutex = backend_->db()->Mutex();
  mutex->lock();

  // The model is reset when the songs are loaded.
  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
  model_->SetGroupBy(model_->GetGroupBy());
  const bool loading = WaitForResets(&spy_reset, 1, 5000);

  model_.reset();
  mutex->unlock();
  ASSERT_TRUE(loading);

  // Wait for the loading to finish, it uses the backend, which is kept until then.
  QThreadPool::globalInstance()->waitForDone();
  QCoreApplication::processEvents();

}

TEST_F(CollectionModelTest, SongRemovedWhileLoadingIsNotAddedAgain) {

  UseDatabaseFile();
  AddSong(u"Title 1"_s, u"Artist 1"_s, u"Album 1"_s, 1);
  AddSong(u"Title 2"_s, u"Artist 2"_s, u"Album 2"_s, 1);
  Drain();
  ASSERT_EQ(2, model_->song_nodes().count());

  // The songs in the model have their IDs from the database.
  Song song1;
  Song song2;
  for (const CollectionItem *node : model_->song_nodes()) {
    if (node->metadata.title() == u"Title 1"_s) song1 = node->metadata;
    else song2 = node->metadata;
  }
  ASSERT_NE(-1, song1.id());
  ASSERT_NE(-1, song2.id());

  // Remove a song while the songs are loaded for the reset, the loaded songs still have it, so it should be removed after they are added.
  bool removed = false;
  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
  const QMetaObject::Connection connection = QObject::connect(&*model_, &CollectionModel::modelReset, &*model_, [this, &removed, song1]() {
    if (removed) return;
    removed = true;
    model_->RemoveSongs(SongList() << song1);
  });
  model_->SetGroupBy(model_->GetGroupBy());
  EXPECT_TRUE(WaitForResets(&spy_reset, 2));
  Drain();
  // The model is reset when it's deleted after the test, when the captured variables are gone.
  QObject::disconnect(connection);

  ASSERT_TRUE(removed);
  ASSERT_EQ(1, model_->song_nodes().count());
  EXPECT_EQ(song2.id(), model_->song_nodes().constFirst()->metadata.id());

}

TEST_F(CollectionModelTest, ResetMixedIntoBulkBatchDoesNotNestResets) {

  AddSong(u"seed"_s, u"seed"_s, u"seed"_s, 1);

  QSignalSpy spy_about(&*model_, &CollectionModel::modelAboutToBeReset);
  QSignalSpy spy_done(&*model_, &CollectionModel::modelReset);
  QSignalSpy spy_layout_about(&*model_, &CollectionModel::layoutAboutToBeChanged);
  QSignalSpy spy_layout_done(&*model_, &CollectionModel::layoutChanged);

  // Backend signals are emitted synchronously, so these stack up in the update queue as [AddReAddOrUpdate(a)..., Reset, AddReAddOrUpdate(b)] before the timer-driven ProcessUpdate ever runs.
  backend_->AddOrUpdateSongs(MakeSongs(1600, u"aaa"_s));
  model_->SetGroupBy(model_->GetGroupBy());  // enqueues a Reset behind the batch
  backend_->AddOrUpdateSongs(MakeSongs(50, u"bbb"_s));

  Drain();

  EXPECT_EQ(spy_about.count(), spy_done.count());
  EXPECT_GE(spy_done.count(), 1);
  EXPECT_EQ(spy_layout_about.count(), spy_layout_done.count());

}

// The bulk path must not discard view state: persistent indexes (what a view uses for selection, scroll position and expanded containers) survive the layout change.
// Remapping is identity-based, so a song that is removed and re-added under a new container - the streaming-metadata case - keeps its persistent index too;
// only genuinely removed items go invalid.
TEST_F(CollectionModelTest, BulkUpdatePreservesPersistentIndexes) {

  AddSong(u"seed"_s, u"seed"_s, u"seed"_s, 1);

  backend_->AddOrUpdateSongs(MakeSongs(2000, u"keep"_s));
  Drain();

  // Pull the stored songs (now carrying their database ids) back out of the model, in a stable order.
  SongList stored;
  const QList<CollectionItem*> nodes = model_->song_nodes();
  for (CollectionItem *node : nodes) {
    if (node->metadata.title().startsWith(u"keep_"_s)) stored << node->metadata;  // clazy:exclude=reserve-candidates
  }
  ASSERT_EQ(2000, stored.count());
  std::sort(stored.begin(), stored.end(), [](const Song &a, const Song &b) { return a.id() < b.id(); });

  const int updated_id = stored[10].id();  // metadata-only change, node mutated in place
  const int readded_id = stored[11].id();  // album change moves it to a new container
  const int removed_id = stored[12].id();  // deleted entirely

  CollectionItem *updated_item = ItemForSongId(updated_id);
  CollectionItem *readded_item = ItemForSongId(readded_id);
  CollectionItem *removed_item = ItemForSongId(removed_id);
  ASSERT_TRUE(updated_item && readded_item && removed_item);

  const QPersistentModelIndex p_updated(model_->ItemToIndex(updated_item));
  const QPersistentModelIndex p_readded(model_->ItemToIndex(readded_item));
  const QPersistentModelIndex p_removed(model_->ItemToIndex(removed_item));
  const QPersistentModelIndex p_container(model_->ItemToIndex(updated_item).parent());  // the album node
  ASSERT_TRUE(p_updated.isValid() && p_readded.isValid() && p_removed.isValid() && p_container.isValid());

  // Touch every song's title so the whole batch goes through the bulk path, and queue one removal behind it; both drain in the same transaction.
  SongList changed = stored;
  changed.removeAt(12);
  for (int i = 0; i < changed.count(); ++i) {
    changed[i].set_title(changed[i].title() + u"_v2"_s);
  }
  changed[11].set_album(u"keep_album_moved"_s);

  QSignalSpy spy_layout(&*model_, &CollectionModel::layoutChanged);
  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);

  backend_->AddOrUpdateSongs(changed);
  backend_->DeleteSongs(SongList() << stored[12]);
  Drain();

  EXPECT_GE(spy_layout.count(), 1);
  EXPECT_EQ(0, spy_reset.count());
  EXPECT_EQ(2000, static_cast<int>(model_->song_nodes().count()));  // 2000 keep + seed - 1 removed

  // Updated in place: still valid and pointing at the same song.
  CollectionItem *updated_item_after = ItemForSongId(updated_id);
  ASSERT_TRUE(updated_item_after);
  EXPECT_TRUE(p_updated.isValid());
  EXPECT_EQ(model_->ItemToIndex(updated_item_after), QModelIndex(p_updated));
  EXPECT_EQ(stored[10].title() + u"_v2"_s, updated_item_after->metadata.title());

  // Removed and re-added under a new container: the remap follows the new node.
  CollectionItem *readded_item_after = ItemForSongId(readded_id);
  ASSERT_TRUE(readded_item_after);
  EXPECT_TRUE(p_readded.isValid());
  EXPECT_EQ(model_->ItemToIndex(readded_item_after), QModelIndex(p_readded));
  EXPECT_EQ(u"keep_album_moved"_s, p_readded.parent().data().toString());

  // Genuinely removed: invalidated instead of left dangling.
  EXPECT_FALSE(p_removed.isValid());

  // The surviving album container keeps its persistent index too.
  EXPECT_TRUE(p_container.isValid());
  EXPECT_EQ(p_container, p_updated.parent());

}

// End-to-end check of what the bulk path actually promises:
// a real QTreeView attached through the CollectionFilter proxy keeps its expanded containers, its selection and its scroll position across a bulk update -
// including a selected song that is removed and re-added under a new container. With the old model-reset transaction all three were discarded.
TEST_F(CollectionModelTest, BulkUpdatePreservesViewState) {

  AddSong(u"seed"_s, u"seed"_s, u"seed"_s, 1);
  backend_->AddOrUpdateSongs(MakeSongs(2000, u"keep"_s));
  Drain();

  QTreeView view;
  view.setSelectionMode(QAbstractItemView::ExtendedSelection);
  view.setModel(collection_filter_);
  view.resize(400, 300);
  view.show();
  QCoreApplication::processEvents();

  SongList stored;
  const QList<CollectionItem*> nodes = model_->song_nodes();
  for (CollectionItem *node : nodes) {
    if (node->metadata.title().startsWith(u"keep_"_s)) stored << node->metadata;  // clazy:exclude=reserve-candidates
  }
  ASSERT_EQ(2000, stored.count());
  std::sort(stored.begin(), stored.end(), [](const Song &a, const Song &b) { return a.id() < b.id(); });

  const int updated_id = stored[10].id();  // metadata-only change
  const int readded_id = stored[11].id();  // album change moves it to a new container

  const auto proxy_index_for_id = [this](const int id) {
    CollectionItem *item = ItemForSongId(id);
    return item ? collection_filter_->mapFromSource(model_->ItemToIndex(item)) : QModelIndex();
  };

  const QModelIndex updated_proxy = proxy_index_for_id(updated_id);
  const QModelIndex readded_proxy = proxy_index_for_id(readded_id);
  ASSERT_TRUE(updated_proxy.isValid());
  ASSERT_TRUE(readded_proxy.isValid());

  // Expand the artist and album above the updated song, select both songs, and scroll away from the top.
  view.expand(updated_proxy.parent().parent());
  view.expand(updated_proxy.parent());
  ASSERT_TRUE(view.isExpanded(updated_proxy.parent()));
  view.selectionModel()->select(updated_proxy, QItemSelectionModel::Select);
  view.selectionModel()->select(readded_proxy, QItemSelectionModel::Select);
  ASSERT_EQ(2, view.selectionModel()->selectedIndexes().count());
  view.scrollToBottom();
  QCoreApplication::processEvents();
  ASSERT_GT(view.verticalScrollBar()->value(), 0);

  // Bulk update: every title changes (in place), one selected song moves to a new album (remove + re-add).
  SongList changed = stored;
  for (int i = 0; i < changed.count(); ++i) {
    changed[i].set_title(changed[i].title() + u"_v2"_s);
  }
  changed[11].set_album(u"keep_album_moved"_s);

  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);

  backend_->AddOrUpdateSongs(changed);
  Drain();

  ASSERT_EQ(0, spy_reset.count());  // went through the bulk layout-change path

  // Expansion survived.
  CollectionItem *updated_item = ItemForSongId(updated_id);
  ASSERT_TRUE(updated_item);
  const QModelIndex album_proxy = collection_filter_->mapFromSource(model_->ItemToIndex(updated_item->parent));
  const QModelIndex artist_proxy = album_proxy.parent();
  ASSERT_TRUE(album_proxy.isValid());
  EXPECT_TRUE(view.isExpanded(album_proxy));
  EXPECT_TRUE(view.isExpanded(artist_proxy));

  // Selection survived and still points at the right songs, including the one that now lives under a different album.
  const QModelIndexList selected = view.selectionModel()->selectedIndexes();
  ASSERT_EQ(2, selected.count());
  QSet<int> selected_ids;
  for (const QModelIndex &idx : selected) {
    selected_ids << model_->IndexToItem(collection_filter_->mapToSource(idx))->metadata.id();
  }
  EXPECT_TRUE(selected_ids.contains(updated_id));
  EXPECT_TRUE(selected_ids.contains(readded_id));

  // The view was not thrown back to the top (a model reset would do that).
  EXPECT_GT(view.verticalScrollBar()->value(), 0);

}

// Regression test: actions on the selection, like deleting or organizing the files, used the songs of the selected containers in the collection model, including songs hidden by the search.
TEST_F(CollectionModelTest, SelectedSongsExcludeSongsHiddenByFilter) {

  AddSong(u"Matching"_s, u"Artist"_s, u"Album"_s, 123);
  AddSong(u"Hidden"_s, u"Artist"_s, u"Album"_s, 123);

  TestCollectionTreeView view(&*model_);
  collection_filter_->SetFilterString(u"matching"_s);

  const auto artist_index = [this]() {
    for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
      const QModelIndex idx = collection_filter_->index(row, 0, QModelIndex());
      if (idx.data().toString() == u"Artist"_s) return idx;
    }
    return QModelIndex();
  };

  // Select the artist, the only artist shown by the search.
  ASSERT_TRUE(artist_index().isValid());
  view.selectionModel()->select(artist_index(), QItemSelectionModel::ClearAndSelect);

  const SongList songs = view.GetSelectedSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(u"Matching"_s, songs.first().title());

  // Without a search, all songs of the artist are included.
  collection_filter_->SetFilterString(QString());
  ASSERT_TRUE(artist_index().isValid());
  view.selectionModel()->select(artist_index(), QItemSelectionModel::ClearAndSelect);
  EXPECT_EQ(2, view.GetSelectedSongs().count());

}

// Regression test: the current container was found again by its sort text after a reload, which has no punctuation, so it was lost for "!!!", and "AC/DC" was selected instead of "ACDC".
TEST_F(CollectionModelTest, CurrentContainerIsRestoredAfterReload) {

  UseDatabaseFile();
  backend_->AddDirectory(u"/tmp"_s);
  const QStringList artists = QStringList() << u"!!!"_s << u"???"_s << u"AC/DC"_s << u"ACDC"_s << u"Beta"_s;
  SongList songs;
  for (const QString &artist : artists) {
    songs << MakeSongForDirectory(u"Title"_s, artist, u"Album"_s, QString::number(songs.count()));
  }
  backend_->AddOrUpdateSongs(songs);
  Drain();

  TestCollectionTreeView view(&*model_);
  QObject::connect(&*model_, &CollectionModel::modelAboutToBeReset, &view, &CollectionTreeView::SaveFocus);
  QObject::connect(&*model_, &CollectionModel::modelReset, &view, &CollectionTreeView::RestoreFocus);

  const auto artist_index = [this](const QString &artist) {
    for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
      const QModelIndex idx = collection_filter_->index(row, 0, QModelIndex());
      if (idx.data().toString() == artist) return idx;
    }
    return QModelIndex();
  };
  const auto reload = [this]() {
    QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
    model_->Reset();
    EXPECT_TRUE(WaitForResets(&spy_reset, 2));
    Drain();
  };

  for (const QString &artist : artists) {
    ASSERT_TRUE(artist_index(artist).isValid());
    view.setCurrentIndex(artist_index(artist));
    reload();
    EXPECT_EQ(artist, view.currentIndex().data().toString());

    // The album of the artist, the albums of all artists have the same name.
    view.setCurrentIndex(collection_filter_->index(0, 0, artist_index(artist)));
    ASSERT_TRUE(view.currentIndex().isValid());
    reload();
    EXPECT_EQ(u"Album"_s, view.currentIndex().data().toString());
    EXPECT_EQ(artist, view.currentIndex().parent().data().toString());
  }

  // A divider.
  ASSERT_TRUE(artist_index(u"B"_s).isValid());
  view.setCurrentIndex(artist_index(u"B"_s));
  reload();
  EXPECT_EQ(u"B"_s, view.currentIndex().data().toString());

}

// Regression test: the songs were in the order of the selection, where the items below an expanded artist are before the other artists, so they were added to the playlist in another order than in the tree.
TEST_F(CollectionModelTest, SelectedSongsAreInTreeOrder) {

  const QStringList artists = QStringList() << u"Aa"_s << u"Ab"_s << u"Ac"_s;
  for (const QString &artist : artists) {
    AddSong(u"First"_s, artist, artist + u" album 1"_s, 123);
    AddSong(u"Second"_s, artist, artist + u" album 2"_s, 123);
  }

  TestCollectionTreeView view(&*model_);

  const auto artist_index = [this](const QString &artist) {
    for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
      const QModelIndex idx = collection_filter_->index(row, 0, QModelIndex());
      if (idx.data().toString() == artist) return idx;
    }
    return QModelIndex();
  };
  const auto albums = [](const SongList &songs) {
    QStringList song_albums;
    for (const Song &song : songs) song_albums << song.album();
    return song_albums;
  };
  const auto mime_data_albums = [&view, &albums]() {
    const ScopedPtr<QMimeData> mimedata(view.model()->mimeData(view.selectionModel()->selectedIndexes()));
    const SongMimeData *song_mimedata = qobject_cast<const SongMimeData*>(&*mimedata);
    return song_mimedata ? albums(song_mimedata->songs) : QStringList();
  };

  const QStringList all_albums = QStringList() << u"Aa album 1"_s << u"Aa album 2"_s << u"Ab album 1"_s << u"Ab album 2"_s << u"Ac album 1"_s << u"Ac album 2"_s;

  // An artist and one of its albums are expanded.
  const QModelIndex expanded_artist = artist_index(u"Ab"_s);
  ASSERT_TRUE(expanded_artist.isValid());
  view.expand(expanded_artist);
  view.expand(collection_filter_->index(1, 0, expanded_artist));
  view.selectAll();
  EXPECT_EQ(all_albums, albums(view.GetSelectedSongs()));
  EXPECT_EQ(all_albums, mime_data_albums());

  // Items selected one by one, an album and other artists.
  view.selectionModel()->clearSelection();
  view.selectionModel()->select(artist_index(u"Ac"_s), QItemSelectionModel::Select);
  view.selectionModel()->select(collection_filter_->index(1, 0, expanded_artist), QItemSelectionModel::Select);
  view.selectionModel()->select(artist_index(u"Aa"_s), QItemSelectionModel::Select);
  const QStringList selected_albums = QStringList() << u"Aa album 1"_s << u"Aa album 2"_s << u"Ab album 2"_s << u"Ac album 1"_s << u"Ac album 2"_s;
  EXPECT_EQ(selected_albums, albums(view.GetSelectedSongs()));
  EXPECT_EQ(selected_albums, mime_data_albums());

}

// Regression test: the URL of a song was added again for each selected container above it, so other programs got the same file several times.
TEST_F(CollectionModelTest, MimeDataHasUrlOfEachSongOnce) {

  for (const QString &title : {u"First"_s, u"Second"_s}) {
    Song song(Song::Source::Collection);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl::fromLocalFile(u"/tmp/"_s + title + u".flac"_s));
    AddSong(song);
  }

  TestCollectionTreeView view(&*model_);

  // The artist, the album and the songs are selected.
  view.expandAll();
  view.selectAll();
  const QModelIndexList indexes = view.selectionModel()->selectedIndexes();
  QModelIndexList source_indexes;
  for (const QModelIndex &idx : indexes) {
    source_indexes << collection_filter_->mapToSource(idx);
  }

  const QList<QUrl> urls = QList<QUrl>() << QUrl::fromLocalFile(u"/tmp/First.flac"_s) << QUrl::fromLocalFile(u"/tmp/Second.flac"_s);
  const auto sorted_urls = [](const QMimeData *mimedata) {
    QList<QUrl> mimedata_urls = mimedata->urls();
    std::sort(mimedata_urls.begin(), mimedata_urls.end());
    return mimedata_urls;
  };

  const ScopedPtr<QMimeData> filter_mimedata(view.model()->mimeData(indexes));
  ASSERT_TRUE(filter_mimedata);
  EXPECT_EQ(urls, sorted_urls(&*filter_mimedata));

  const ScopedPtr<QMimeData> model_mimedata(model_->mimeData(source_indexes));
  ASSERT_TRUE(model_mimedata);
  EXPECT_EQ(urls, sorted_urls(&*model_mimedata));

}

// Regression test: the divider only had the first half of a character which is two QChars, which can't be shown, and different characters could be under the same divider.
TEST_F(CollectionModelTest, DividersOfCharactersOutsideBasicMultilingualPlane) {

  // CJK characters with the same first half.
  AddSong(u"Title"_s, u"\U00020BB7\u91CE"_s, u"Album"_s, 123);
  AddSong(u"Title"_s, u"\U00020BB8\u91CE"_s, u"Album"_s, 123);
  // A CJK compatibility character which is decomposed to another character outside the basic multilingual plane.
  AddSong(u"Title"_s, u"\U0002F803\u91CE"_s, u"Album"_s, 123);
  // Mathematical letters and digits are under the divider of the normal letter and digits, like the letters with accents.
  AddSong(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  AddSong(u"Title"_s, u"\U0001D4D0rt"_s, u"Album"_s, 123);
  AddSong(u"Title"_s, u"\U0001D7CF23"_s, u"Album"_s, 123);
  AddSong(u"Title"_s, u"\u00C9lan"_s, u"Album"_s, 123);

  QStringList dividers;
  for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
    const QModelIndex idx = collection_filter_->index(row, 0, QModelIndex());
    if (idx.data(CollectionModel::Role_IsDivider).toBool()) dividers << idx.data().toString();
  }
  dividers.sort();

  QStringList expected_dividers = QStringList() << u"0-9"_s << u"A"_s << u"E"_s << u"\U00020122"_s << u"\U00020BB7"_s << u"\U00020BB8"_s;
  expected_dividers.sort();
  EXPECT_EQ(expected_dividers, dividers);

}

// Regression test: a number like a superscript, which is only a digit when it's decomposed, had its own divider, and the divider was blank or a parenthesis when the decomposition of the character starts with one.
TEST_F(CollectionModelTest, DividersOfDecomposedCharacters) {

  const auto divider = [this](const QString &artist) {
    AddSong(u"Title"_s, artist, u"Album"_s, 123);
    Drain();
    // The artist is after its divider.
    for (int row = 1; row < collection_filter_->rowCount(QModelIndex()); ++row) {
      if (collection_filter_->index(row, 0, QModelIndex()).data().toString() != artist) continue;
      for (int divider_row = row - 1; divider_row >= 0; --divider_row) {
        const QModelIndex idx = collection_filter_->index(divider_row, 0, QModelIndex());
        if (idx.data(CollectionModel::Role_IsDivider).toBool()) return idx.data().toString();
      }
    }
    return QString();
  };

  // Superscript two, circled one, one half, and one and an ideograph in parentheses.
  EXPECT_EQ(u"0-9"_s, divider(u"\u00B2nd"_s));
  EXPECT_EQ(u"0-9"_s, divider(u"\u2460st"_s));
  EXPECT_EQ(u"0-9"_s, divider(u"\u00BD Life"_s));
  EXPECT_EQ(u"0-9"_s, divider(u"\u2474st"_s));
  EXPECT_EQ(u"\u4E00"_s, divider(u"\u3220 Artist"_s));
  // The isolated form of an Arabic vowel sign is decomposed to a space and the vowel sign.
  EXPECT_EQ(u"\uFE70"_s, divider(u"\uFE70 Artist"_s));
  // A roman numeral is decomposed to a letter.
  EXPECT_EQ(u"I"_s, divider(u"\u2163 Artist"_s));

}

// Regression test: changing a filter reloaded the songs, which collapsed the view.
TEST_F(CollectionModelTest, FilterChangesDoNotResetModel) {

  AddSong(u"Title 1"_s, u"Artist 1"_s, u"Album 1"_s, 1);
  AddSong(u"Title 2"_s, u"Artist 2"_s, u"Album 2"_s, 1);
  Drain();
  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);

  collection_filter_->SetFilterMode(CollectionFilterOptions::FilterMode::Duplicates);
  EXPECT_EQ(0, VisibleSongs().count());
  collection_filter_->SetFilterMode(CollectionFilterOptions::FilterMode::All);
  EXPECT_EQ(2, VisibleSongs().count());
  collection_filter_->SetFilterMinRating(0.5F);
  EXPECT_EQ(0, VisibleSongs().count());
  collection_filter_->SetFilterMinRating(-1.0F);
  EXPECT_EQ(2, VisibleSongs().count());
  Drain();

  EXPECT_EQ(0, spy_reset.count());
  EXPECT_EQ(2, model_->song_nodes().count());

}

TEST_F(CollectionModelTest, UntaggedFilterFollowsSongChanges) {

  collection_filter_->SetFilterMode(CollectionFilterOptions::FilterMode::Untagged);

  model_->AddReAddOrUpdate(SongList() << MakeSongWithId(1, u"Artist"_s, u"Album"_s));
  Drain();
  EXPECT_EQ(0, VisibleSongs().count());

  model_->AddReAddOrUpdate(SongList() << MakeSongWithId(2, u"Artist"_s, QString()));
  Drain();
  EXPECT_EQ(1, VisibleSongs().count());

  // The missing tag is added.
  model_->AddReAddOrUpdate(SongList() << MakeSongWithId(2, u"Artist"_s, u"Album"_s));
  Drain();
  EXPECT_EQ(0, VisibleSongs().count());

  collection_filter_->SetFilterMode(CollectionFilterOptions::FilterMode::All);
  EXPECT_EQ(2, VisibleSongs().count());

}

TEST_F(CollectionModelTest, MinRatingFilterFollowsRatingChanges) {

  collection_filter_->SetFilterMinRating(0.5F);

  Song song = MakeSongWithId(1, u"Artist"_s, u"Album"_s);
  song.set_rating(0.8F);
  model_->AddReAddOrUpdate(SongList() << song);
  Drain();
  EXPECT_EQ(1, VisibleSongs().count());

  song.set_rating(0.2F);
  model_->AddReAddOrUpdate(SongList() << song);
  Drain();
  EXPECT_EQ(0, VisibleSongs().count());
  // The containers of the song are hidden too.
  EXPECT_EQ(0, collection_filter_->rowCount(QModelIndex()));

  song.set_rating(0.8F);
  model_->AddReAddOrUpdate(SongList() << song);
  Drain();
  EXPECT_EQ(1, VisibleSongs().count());

}

// Updates of more songs are applied with one layout change, instead of a change for each song.
TEST_F(CollectionModelTest, MinRatingFilterFollowsBulkUpdates) {

  SongList songs = MakeSongs(1200, u"bulk"_s);
  for (qsizetype i = 0; i < songs.count(); ++i) {
    songs[i].set_id(static_cast<int>(i) + 1);
    songs[i].set_rating(0.8F);
  }
  collection_filter_->SetFilterMinRating(0.5F);
  model_->AddReAddOrUpdate(songs);
  Drain();
  ASSERT_EQ(1200, VisibleSongs().count());

  for (Song &song : songs) {
    song.set_rating(0.2F);
  }
  model_->AddReAddOrUpdate(songs);
  Drain();

  EXPECT_EQ(0, VisibleSongs().count());

}

TEST_F(CollectionModelTest, MaxAgeFilter) {

  Song old_song = MakeSongWithId(1, u"Artist"_s, u"Album"_s);
  old_song.set_ctime(1);
  Song new_song = MakeSongWithId(2, u"Artist"_s, u"Album"_s);
  new_song.set_ctime(QDateTime::currentSecsSinceEpoch());
  model_->AddReAddOrUpdate(SongList() << old_song << new_song);
  Drain();
  ASSERT_EQ(2, VisibleSongs().count());

  collection_filter_->SetFilterMaxAge(3600);

  ASSERT_EQ(1, VisibleSongs().count());
  EXPECT_EQ(2, VisibleSongs().first().id());

}

// Regression test: a song passing the age limit was hidden when filtered again, while its divider stayed since that's only updated with the songs.
TEST_F(CollectionModelTest, MaxAgeFilterKeepsSongAndDividerInSync) {

  Song song = MakeSongWithId(1, u"Artist"_s, u"Album"_s);
  song.set_ctime(QDateTime::currentSecsSinceEpoch());
  model_->AddReAddOrUpdate(SongList() << song);
  Drain();

  collection_filter_->SetFilterMaxAge(3);
  ASSERT_EQ(1, VisibleSongs().count());
  ASSERT_EQ(2, collection_filter_->rowCount(QModelIndex()));

  QThread::sleep(4);
  collection_filter_->SetFilterString(u"artist"_s);
  collection_filter_->SetFilterString(QString());

  EXPECT_EQ(1, VisibleSongs().count());
  EXPECT_EQ(2, collection_filter_->rowCount(QModelIndex()));

}

// Songs are hidden when they become older than the age while the filter is set, not only when the filter is set.
TEST_F(CollectionModelTest, MaxAgeFilterHidesSongsWhenTheyBecomeOlder) {

  // The artists of the songs have different dividers.
  constexpr qint64 kCtime = 1000000;
  Song first_expiring_song = MakeSongWithId(1, u"Beta"_s, u"Album"_s);
  first_expiring_song.set_ctime(kCtime);
  Song second_expiring_song = MakeSongWithId(3, u"Charlie"_s, u"Album"_s);
  second_expiring_song.set_ctime(kCtime + 3);
  Song new_song = MakeSongWithId(2, u"Artist"_s, u"Album"_s);
  new_song.set_ctime(QDateTime::currentSecsSinceEpoch() + 3600);
  model_->AddReAddOrUpdate(SongList() << first_expiring_song << second_expiring_song << new_song);
  Drain();

  // The age is set from the time after the songs were added, so the songs become older than the age about 2 and 5 seconds after the filter is set, however long adding them took.
  collection_filter_->SetFilterMaxAge(static_cast<int>(QDateTime::currentSecsSinceEpoch() - kCtime + 2));
  ASSERT_EQ(3, VisibleSongs().count());

  QElapsedTimer timer;
  timer.start();
  while (VisibleSongs().count() == 3 && timer.elapsed() < 10000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }
  ASSERT_EQ(2, VisibleSongs().count());

  // The timer is started again for the next song.
  timer.restart();
  while (VisibleSongs().count() == 2 && timer.elapsed() < 10000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }
  ASSERT_EQ(1, VisibleSongs().count());
  EXPECT_EQ(2, VisibleSongs().first().id());
  // The divider and the artist of the song which is still shown, the dividers of the hidden songs are hidden too.
  EXPECT_EQ(2, collection_filter_->rowCount(QModelIndex()));

}

// The age filter is checked again while no song is shown, since songs are shown again when the system clock is set back.
TEST_F(CollectionModelTest, MaxAgeFilterKeepsCheckingWhenNoSongIsShown) {

  Song old_song = MakeSongWithId(1, u"Artist"_s, u"Album"_s);
  old_song.set_ctime(1);
  model_->AddReAddOrUpdate(SongList() << old_song);
  Drain();

  const QList<QTimer*> timers = collection_filter_->findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
  ASSERT_EQ(1, timers.count());
  QTimer *timer_max_age = timers.first();
  EXPECT_FALSE(timer_max_age->isActive());

  collection_filter_->SetFilterMaxAge(3600);
  ASSERT_EQ(0, VisibleSongs().count());
  EXPECT_TRUE(timer_max_age->isActive());

  collection_filter_->SetFilterMaxAge(-1);
  EXPECT_FALSE(timer_max_age->isActive());

}

// A song added while the filter is set can become older than the age before the songs which were already shown.
TEST_F(CollectionModelTest, MaxAgeFilterHidesAddedSongsWhenTheyBecomeOlder) {

  Song new_song = MakeSongWithId(2, u"Artist 2"_s, u"Album"_s);
  new_song.set_ctime(QDateTime::currentSecsSinceEpoch());
  model_->AddReAddOrUpdate(SongList() << new_song);
  Drain();

  constexpr int kMaxAge = 60;
  collection_filter_->SetFilterMaxAge(kMaxAge);
  ASSERT_EQ(1, VisibleSongs().count());

  // The song becomes older than the age about 5 seconds after it's added, which leaves time for adding it.
  Song expiring_song = MakeSongWithId(1, u"Artist 1"_s, u"Album"_s);
  expiring_song.set_ctime(QDateTime::currentSecsSinceEpoch() - kMaxAge + 5);
  model_->AddReAddOrUpdate(SongList() << expiring_song);
  Drain();
  ASSERT_EQ(2, VisibleSongs().count());

  QElapsedTimer timer;
  timer.start();
  while (VisibleSongs().count() != 1 && timer.elapsed() < 10000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }

  ASSERT_EQ(1, VisibleSongs().count());
  EXPECT_EQ(2, VisibleSongs().first().id());

}

// Whether a song is a duplicate depends on the other songs in the collection.
TEST_F(CollectionModelTest, DuplicatesFilterFollowsCollectionChanges) {

  AddSong(u"Title 1"_s, u"Artist 1"_s, u"Album 1"_s, 1);
  AddSong(u"Title 2"_s, u"Artist 2"_s, u"Album 2"_s, 1);
  Drain();
  collection_filter_->SetFilterMode(CollectionFilterOptions::FilterMode::Duplicates);
  ASSERT_EQ(0, VisibleSongs().count());

  backend_->AddOrUpdateSongs(SongList() << MakeSongForDirectory(u"Unique"_s, u"Artist 3"_s, u"Album 3"_s, u"unique"_s));
  Drain();
  EXPECT_EQ(0, VisibleSongs().count());

  backend_->AddOrUpdateSongs(SongList() << MakeSongForDirectory(u"Title 1"_s, u"Artist 1"_s, u"Album 1"_s, u"duplicate"_s));
  Drain();
  ASSERT_EQ(2, VisibleSongs().count());

  // Changing a tag can make both songs stop being duplicates.
  const Song original_song = VisibleSongs().first();
  Song changed_song = original_song;
  changed_song.set_title(u"Changed"_s);
  backend_->AddOrUpdateSongs(SongList() << changed_song);
  Drain();
  EXPECT_EQ(0, VisibleSongs().count());

  backend_->AddOrUpdateSongs(SongList() << original_song);
  Drain();
  ASSERT_EQ(2, VisibleSongs().count());

  backend_->DeleteSongs(SongList() << VisibleSongs().first());
  Drain();
  EXPECT_EQ(0, VisibleSongs().count());

}

TEST_F(CollectionModelTest, DuplicatesFilterIgnoresSongsWithoutTags) {

  model_->AddReAddOrUpdate(SongList() << MakeSongWithId(1, u"Artist"_s, QString()) << MakeSongWithId(2, u"Artist"_s, QString()));
  Drain();

  collection_filter_->SetFilterMode(CollectionFilterOptions::FilterMode::Duplicates);

  EXPECT_EQ(0, VisibleSongs().count());

}

// Regression test: an unavailable song can be added to the model by an update, and made the available song with the same tags a duplicate.
TEST_F(CollectionModelTest, DuplicatesFilterIgnoresUnavailableSongs) {

  Song available = MakeSongWithId(1, u"Artist"_s, u"Album"_s);
  Song unavailable = MakeSongWithId(2, u"Artist"_s, u"Album"_s);
  unavailable.set_unavailable(true);
  model_->AddReAddOrUpdate(SongList() << available << unavailable);
  Drain();

  collection_filter_->SetFilterMode(CollectionFilterOptions::FilterMode::Duplicates);
  EXPECT_EQ(0, VisibleSongs().count());

  // The song becomes available, which only updates its metadata.
  unavailable.set_unavailable(false);
  model_->AddReAddOrUpdate(SongList() << unavailable);
  Drain();
  EXPECT_EQ(2, VisibleSongs().count());

}

// Regression test: a song which stopped or started matching the filter string because of a field the filter options don't use, like the play count or the genre, kept its visibility.
TEST_F(CollectionModelTest, FilterStringIsCheckedAgainWhenSongChanges) {

  AddSong(u"Played"_s, u"Artist"_s, u"Album"_s, 1);
  AddSong(u"Unplayed"_s, u"Artist"_s, u"Album"_s, 1);
  int played_song_id = -1;
  for (const Song &song : VisibleSongs()) {
    if (song.title() == u"Played"_s) played_song_id = song.id();
  }
  ASSERT_NE(-1, played_song_id);
  collection_filter_->SetFilterString(u"playcount:0"_s);
  ASSERT_EQ(2, VisibleSongs().count());

  backend_->IncrementPlayCount(played_song_id);
  Drain();
  SongList visible_songs = VisibleSongs();
  ASSERT_EQ(1, visible_songs.count());
  EXPECT_EQ(u"Unplayed"_s, visible_songs.first().title());

  collection_filter_->SetFilterString(u"genre:rock"_s);
  ASSERT_EQ(0, VisibleSongs().count());

  const CollectionItem *played_song_item = ItemForSongId(played_song_id);
  ASSERT_NE(nullptr, played_song_item);
  Song rock_song = played_song_item->metadata;
  rock_song.set_genre(u"Rock"_s);
  model_->AddReAddOrUpdate(SongList() << rock_song);
  Drain();
  visible_songs = VisibleSongs();
  ASSERT_EQ(1, visible_songs.count());
  EXPECT_EQ(u"Played"_s, visible_songs.first().title());

}

// Regression test: the rating and statistics of an unavailable song can still change, for example when it's rated in a playlist, which added it to the collection again.
TEST_F(CollectionModelTest, UnavailableSongIsNotAddedWhenItChanges) {

  Song song = AddSong(u"Title"_s, u"Artist"_s, u"Album"_s, 1);
  ASSERT_EQ(1, VisibleSongs().count());
  song = VisibleSongs().first();

  backend_->MarkSongsUnavailable(SongList() << song);
  Drain();
  ASSERT_EQ(0, VisibleSongs().count());
  ASSERT_EQ(0, model_->rowCount(QModelIndex()));

  backend_->UpdateSongRating(song.id(), 0.8F);
  Drain();
  EXPECT_EQ(0, VisibleSongs().count());
  EXPECT_EQ(0, model_->rowCount(QModelIndex()));

  backend_->IncrementPlayCount(song.id());
  backend_->IncrementSkipCount(song.id(), 0.5F);
  backend_->ResetPlayStatistics(song.id());
  Drain();
  EXPECT_EQ(0, VisibleSongs().count());
  EXPECT_EQ(0, model_->rowCount(QModelIndex()));

  // The song is shown again when it's available again.
  backend_->MarkSongsUnavailable(SongList() << song, false);
  Drain();
  ASSERT_EQ(1, VisibleSongs().count());
  EXPECT_EQ(song.id(), VisibleSongs().first().id());

}

// A song which becomes unavailable through a change is removed, like when it's deleted.
TEST_F(CollectionModelTest, SongChangedToUnavailableIsRemoved) {

  Song song = MakeSongWithId(1, u"Artist"_s, u"Album"_s);
  model_->AddReAddOrUpdate(SongList() << song);
  Drain();
  ASSERT_EQ(1, VisibleSongs().count());

  song.set_unavailable(true);
  model_->AddReAddOrUpdate(SongList() << song);
  Drain();
  EXPECT_EQ(0, VisibleSongs().count());
  EXPECT_EQ(0, model_->rowCount(QModelIndex()));

}

// Regression test: when a song was deleted from the collection while it was playing, the play count was still updated when it ended, which added an empty song to the collection.
TEST_F(CollectionModelTest, DeletedSongIsNotAddedWhenItsPlayCountChanges) {

  Song song = AddSong(u"Title"_s, u"Artist"_s, u"Album"_s, 1);
  ASSERT_EQ(1, VisibleSongs().count());
  song = VisibleSongs().first();

  backend_->DeleteSongs(SongList() << song);
  Drain();
  ASSERT_EQ(0, VisibleSongs().count());

  QSignalSpy spy_statistics_changed(&*backend_, &CollectionBackend::SongsStatisticsChanged);
  backend_->IncrementPlayCount(song.id());
  backend_->IncrementSkipCount(song.id(), 0.5F);
  Drain();
  EXPECT_EQ(0, spy_statistics_changed.count());
  EXPECT_EQ(0, VisibleSongs().count());
  EXPECT_EQ(0, model_->rowCount(QModelIndex()));

  // An empty song, like the deleted song read from the collection, is not added either.
  model_->AddReAddOrUpdate(SongList() << Song());
  Drain();
  EXPECT_EQ(0, model_->rowCount(QModelIndex()));

}

// Regression test: the songs restored by the watcher still had the unavailable flag, so they were not counted as duplicates.
TEST_F(CollectionModelTest, DuplicatesFilterIncludesRestoredSongs) {

  AddSong(u"Title"_s, u"Artist"_s, u"Album"_s, 1);
  backend_->AddOrUpdateSongs(SongList() << MakeSongForDirectory(u"Title"_s, u"Artist"_s, u"Album"_s, u"duplicate"_s));
  Drain();
  collection_filter_->SetFilterMode(CollectionFilterOptions::FilterMode::Duplicates);
  ASSERT_EQ(2, VisibleSongs().count());

  Song song = VisibleSongs().first();
  backend_->MarkSongsUnavailable(SongList() << song);
  Drain();
  ASSERT_EQ(0, VisibleSongs().count());

  song.set_unavailable(true);
  backend_->MarkSongsUnavailable(SongList() << song, false);
  Drain();

  EXPECT_EQ(2, VisibleSongs().count());

}

// Statistics aren't used by the filters, the songs shown stay the same when they change.
TEST_F(CollectionModelTest, DuplicatesFilterKeepsSongsWhenStatisticsChange) {

  Song song1 = MakeSongWithId(1, u"Artist"_s, u"Album"_s);
  Song song2 = MakeSongWithId(2, u"Artist"_s, u"Album"_s);
  model_->AddReAddOrUpdate(SongList() << song1 << song2);
  Drain();
  collection_filter_->SetFilterMode(CollectionFilterOptions::FilterMode::Duplicates);
  ASSERT_EQ(2, VisibleSongs().count());

  song1.set_playcount(5);
  model_->AddReAddOrUpdate(SongList() << song1);
  Drain();
  EXPECT_EQ(2, VisibleSongs().count());

}

// A duplicate hidden by the minimum rating is shown again when it's rated higher, also when updates of the song are mixed.
TEST_F(CollectionModelTest, DuplicatesFilterWithMinRatingFollowsRatingChanges) {

  Song song1 = MakeSongForDirectory(u"Title"_s, u"Artist"_s, u"Album"_s, u"one"_s);
  Song song2 = MakeSongForDirectory(u"Title"_s, u"Artist"_s, u"Album"_s, u"two"_s);
  song1.set_rating(0.8F);
  song2.set_rating(0.8F);
  AddSong(song1);
  backend_->AddOrUpdateSongs(SongList() << song2);
  Drain();
  collection_filter_->SetFilterMode(CollectionFilterOptions::FilterMode::Duplicates);
  collection_filter_->SetFilterMinRating(0.5F);
  ASSERT_EQ(2, VisibleSongs().count());
  const int id = VisibleSongs().first().id();

  backend_->UpdateSongRating(id, 0.2F);
  Drain();
  ASSERT_EQ(1, VisibleSongs().count());

  backend_->UpdateSongRating(id, 0.8F);
  Drain();
  EXPECT_EQ(2, VisibleSongs().count());

  backend_->UpdateSongRating(id, 0.2F);
  backend_->IncrementPlayCount(id);
  backend_->UpdateSongRating(id, 0.8F);
  Drain();
  EXPECT_EQ(2, VisibleSongs().count());

}

// Dividers are only shown when there's something shown below them, also when that changes.
TEST_F(CollectionModelTest, SongFiltersKeepDividers) {

  Song song_a = MakeSongWithId(1, u"Artist"_s, u"Album"_s);
  Song song_z = MakeSongWithId(2, u"Zed"_s, u"Album"_s);
  song_a.set_rating(0.8F);
  song_z.set_rating(0.2F);
  model_->AddReAddOrUpdate(SongList() << song_a << song_z);
  Drain();

  const auto top_level_rows = [this]() {
    QStringList rows;
    for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
      rows << collection_filter_->index(row, 0, QModelIndex()).data().toString();
    }
    return rows;
  };
  ASSERT_EQ(QStringList() << u"A"_s << u"Artist"_s << u"Z"_s << u"Zed"_s, top_level_rows());

  collection_filter_->SetFilterMinRating(0.5F);
  EXPECT_EQ(QStringList() << u"A"_s << u"Artist"_s, top_level_rows());

  song_a.set_rating(0.2F);
  song_z.set_rating(0.8F);
  model_->AddReAddOrUpdate(SongList() << song_a << song_z);
  Drain();
  EXPECT_EQ(QStringList() << u"Z"_s << u"Zed"_s, top_level_rows());

  // The search doesn't show dividers.
  collection_filter_->SetFilterString(u"zed"_s);
  EXPECT_EQ(QStringList() << u"Zed"_s, top_level_rows());

}

TEST_F(CollectionModelTest, SelectedSongsExcludeSongsHiddenBySongFilter) {

  Song matching = MakeSongWithId(1, u"Artist"_s, u"Album"_s);
  Song hidden = MakeSongWithId(2, u"Artist"_s, u"Album"_s);
  matching.set_rating(0.8F);
  hidden.set_rating(0.2F);
  model_->AddReAddOrUpdate(SongList() << matching << hidden);
  Drain();

  TestCollectionTreeView view(&*model_);
  collection_filter_->SetFilterMinRating(0.5F);

  QModelIndex artist_index;
  for (int row = 0; row < collection_filter_->rowCount(QModelIndex()); ++row) {
    const QModelIndex idx = collection_filter_->index(row, 0, QModelIndex());
    if (idx.data().toString() == u"Artist"_s) artist_index = idx;
  }
  ASSERT_TRUE(artist_index.isValid());
  view.selectionModel()->select(artist_index, QItemSelectionModel::ClearAndSelect);

  const SongList songs = view.GetSelectedSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(1, songs.first().id());

}

// A reset last in the queue is reused, but updates queued after a reset contain older songs than it loads.
TEST_F(CollectionModelTest, OnlyQueuedResetsLastInQueueAreCoalesced) {

  UseDatabaseFile();
  Drain();
  QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);

  model_->AddReAddOrUpdate(SongList() << MakeSongWithId(1, u"Artist"_s, u"Album"_s));
  model_->Reset();
  model_->Reset();
  model_->Reset();
  // One reload resets the model twice, when it starts and when the songs are loaded.
  EXPECT_TRUE(WaitForResets(&spy_reset, 2));
  Drain();
  EXPECT_EQ(2, spy_reset.count());

  spy_reset.clear();
  model_->Reset();
  model_->AddReAddOrUpdate(SongList() << MakeSongWithId(1, u"Artist"_s, u"Album"_s));
  model_->Reset();
  EXPECT_TRUE(WaitForResets(&spy_reset, 3));
  Drain();
  EXPECT_GE(spy_reset.count(), 3);

}

// Regression test: the thumbnails were always 32 physical pixels, also with a higher device pixel ratio, and the device pixel ratio was not set on a thumbnail from the disk cache.
TEST_F(CollectionModelTest, AlbumThumbnailKeepsAspectRatioAndUsesDevicePixelRatio) {

  const auto expect_thumbnail = [](const QPixmap &pixmap) {
    const qreal device_pixel_ratio = qGuiApp->devicePixelRatio();
    const int size = static_cast<int>(CollectionModel::kPrettyCoverSize * device_pixel_ratio);
    EXPECT_EQ(QSize(size, size), pixmap.size());
    EXPECT_DOUBLE_EQ(device_pixel_ratio, pixmap.devicePixelRatio());
    // The cover is three times as wide as it's high, so it's padded above and below.
    const QImage image = pixmap.toImage();
    EXPECT_EQ(0, image.pixelColor(size / 2, 0).alpha());
    EXPECT_EQ(QColor(Qt::red), image.pixelColor(size / 2, size / 2));
  };

  ASSERT_TRUE(temp_dir_.isValid());
  const QString cover_filename = temp_dir_.path() + u"/cover.png"_s;
  QImage cover(300, 100, QImage::Format_ARGB32);
  cover.fill(Qt::red);
  ASSERT_TRUE(cover.save(cover_filename));

  const QString disk_cache_enable_key = QLatin1String(CollectionSettings::kSettingsGroup) + u'/' + QLatin1String(CollectionSettings::kSettingsDiskCacheEnable);
  const auto remove_disk_cache_enable = qScopeGuard([disk_cache_enable_key]() { Settings().remove(disk_cache_enable_key); });
  Settings().setValue(disk_cache_enable_key, true);
  QPixmapCache::clear();

  model_ = make_unique<CollectionModel>(backend_, make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()));
  collection_filter_ = model_->filter();
  // The disk cache is in the temporary directory, the cache location is shared by the test processes on Windows and macOS.
  const QString disk_cache_directory = temp_dir_.filePath(u"pixmapcache"_s);
  model_->SetIconDiskCacheDirectory(disk_cache_directory);
  model_->ReloadSettings();

  Song song;
  song.Init(u"Title"_s, u"Thumbnail artist"_s, u"Thumbnail album"_s, 123);
  song.set_mtime(0);
  song.set_ctime(0);
  song.set_art_manual(QUrl::fromLocalFile(cover_filename));
  AddSong(song);

  QModelIndex artist_index;
  for (int i = 0; i < model_->rowCount(QModelIndex()); ++i) {
    const QModelIndex idx = model_->index(i, 0, QModelIndex());
    if (!idx.data(CollectionModel::Role_IsDivider).toBool()) artist_index = idx;
  }
  ASSERT_TRUE(artist_index.isValid());
  const QModelIndex album_index = model_->index(0, 0, artist_index);
  ASSERT_TRUE(album_index.isValid());

  // Thumbnails for another device pixel ratio are not used, they are loaded again and replaced.
  const QString cache_key = CollectionModel::AlbumIconPixmapCacheKey(Song::Source::Collection, song);
  QPixmap other_pixmap(CollectionModel::kPrettyCoverSize, CollectionModel::kPrettyCoverSize);
  other_pixmap.setDevicePixelRatio(qGuiApp->devicePixelRatio() * 2);
  QPixmapCache::insert(cache_key, other_pixmap);
  {
    QNetworkDiskCache disk_cache;
    disk_cache.setCacheDirectory(disk_cache_directory);
    QNetworkCacheMetaData disk_cache_metadata;
    disk_cache_metadata.setSaveToDisk(true);
    disk_cache_metadata.setUrl(QUrl(QString::fromLatin1(QUrl::toPercentEncoding(cache_key))));
    disk_cache_metadata.setRawHeaders(QNetworkCacheMetaData::RawHeaderList() << qMakePair(QByteArray("collection-thumbnail"), cache_key.toUtf8()));
    QIODevice *device = disk_cache.prepare(disk_cache_metadata);
    ASSERT_NE(nullptr, device);
    QImage other_image(CollectionModel::kPrettyCoverSize / 2, CollectionModel::kPrettyCoverSize / 2, QImage::Format_ARGB32);
    other_image.fill(Qt::green);
    other_image.save(device, "XPM");
    disk_cache.insert(device);
  }

  // The first request starts loading the cover.
  QSignalSpy spy_data_changed(&*model_, &CollectionModel::dataChanged);
  album_index.data(Qt::DecorationRole);
  QElapsedTimer timer;
  timer.start();
  while (spy_data_changed.isEmpty() && timer.elapsed() < 10000) spy_data_changed.wait(100);
  ASSERT_FALSE(spy_data_changed.isEmpty());

  expect_thumbnail(album_index.data(Qt::DecorationRole).value<QPixmap>());

  // The thumbnail replaced the one for the other device pixel ratio in the disk cache in the temporary directory.
  {
    QNetworkDiskCache disk_cache;
    disk_cache.setCacheDirectory(disk_cache_directory);
    const std::unique_ptr<QIODevice> device(disk_cache.data(QUrl(QString::fromLatin1(QUrl::toPercentEncoding(cache_key)))));
    ASSERT_TRUE(device);
    QImage disk_image;
    ASSERT_TRUE(disk_image.load(&*device, "XPM"));
    EXPECT_EQ(static_cast<int>(CollectionModel::kPrettyCoverSize * qGuiApp->devicePixelRatio()), disk_image.width());
  }

  // Without the pixmap cache it comes from the disk cache, where it replaced the thumbnail for the other device pixel ratio.
  QPixmapCache::clear();
  expect_thumbnail(album_index.data(Qt::DecorationRole).value<QPixmap>());

}

// Regression test: the thumbnail of an album was only loaded again when the cover of its songs changed, a cover file which was overwritten with another cover kept the old thumbnail.
TEST_F(CollectionModelTest, ThumbnailIsLoadedAgainWhenCoverIsSavedToSameFile) {

  ASSERT_TRUE(temp_dir_.isValid());
  const QString cover_filename = temp_dir_.path() + u"/cover.png"_s;
  QImage cover(100, 100, QImage::Format_ARGB32);
  cover.fill(Qt::red);
  ASSERT_TRUE(cover.save(cover_filename));

  QPixmapCache::clear();
  model_ = make_unique<CollectionModel>(backend_, make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()));
  collection_filter_ = model_->filter();

  Song song;
  song.Init(u"Title"_s, u"Saved cover artist"_s, u"Saved cover album"_s, 123);
  song.set_mtime(0);
  song.set_ctime(0);
  song.set_art_manual(QUrl::fromLocalFile(cover_filename));
  AddSong(song);

  QModelIndex artist_index;
  for (int i = 0; i < model_->rowCount(QModelIndex()); ++i) {
    const QModelIndex idx = model_->index(i, 0, QModelIndex());
    if (!idx.data(CollectionModel::Role_IsDivider).toBool()) artist_index = idx;
  }
  ASSERT_TRUE(artist_index.isValid());
  const QModelIndex album_index = model_->index(0, 0, artist_index);
  ASSERT_TRUE(album_index.isValid());

  const auto thumbnail_color = [this, &album_index]() {
    QSignalSpy spy_data_changed(&*model_, &CollectionModel::dataChanged);
    album_index.data(Qt::DecorationRole);
    QElapsedTimer timer;
    timer.start();
    while (spy_data_changed.isEmpty() && timer.elapsed() < 10000) spy_data_changed.wait(100);
    const QImage image = album_index.data(Qt::DecorationRole).value<QPixmap>().toImage();
    return image.pixelColor(image.width() / 2, image.height() / 2);
  };
  ASSERT_EQ(QColor(Qt::red), thumbnail_color());

  cover.fill(Qt::blue);
  ASSERT_TRUE(cover.save(cover_filename));
  backend_->UpdateManualAlbumArt(song.effective_albumartist(), song.album(), song.disc(), QUrl::fromLocalFile(cover_filename));
  Drain();

  EXPECT_EQ(QColor(Qt::blue), thumbnail_color());

}

// Regression test: the thumbnails were cached by the container, which depends on the grouping, so a cover changed in one grouping kept the thumbnail of the old cover in the other groupings.
TEST_F(CollectionModelTest, ThumbnailIsLoadedAgainInOtherGroupingWhenCoverChanges) {

  ASSERT_TRUE(temp_dir_.isValid());
  const QString cover_filename = temp_dir_.path() + u"/cover.png"_s;
  QImage cover(100, 100, QImage::Format_ARGB32);
  cover.fill(Qt::red);
  ASSERT_TRUE(cover.save(cover_filename));

  // The songs are loaded from the database when the grouping changes.
  UseDatabaseFile();
  QPixmapCache::clear();
  model_ = make_unique<CollectionModel>(backend_, make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()));
  collection_filter_ = model_->filter();

  Song song;
  song.Init(u"Title"_s, u"Grouping cover artist"_s, u"Grouping cover album"_s, 123);
  song.set_year(1981);
  song.set_mtime(0);
  song.set_ctime(0);
  song.set_art_manual(QUrl::fromLocalFile(cover_filename));
  AddSong(song);

  const auto set_grouping = [this](const CollectionModel::GroupBy album_group_by) {
    QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
    model_->SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::AlbumArtist, album_group_by));
    // The model is reset when it starts loading the songs, and again when they're loaded.
    if (!WaitForResets(&spy_reset, 2)) return false;
    Drain();
    return true;
  };

  // A cached thumbnail is returned right away, otherwise the cover is loaded first.
  const auto thumbnail_color = [this]() {
    QModelIndex artist_index;
    for (int i = 0; i < model_->rowCount(QModelIndex()); ++i) {
      const QModelIndex idx = model_->index(i, 0, QModelIndex());
      if (!idx.data(CollectionModel::Role_IsDivider).toBool()) artist_index = idx;
    }
    const QModelIndex album_index = model_->index(0, 0, artist_index);
    if (!album_index.isValid()) return QColor();
    const auto center_color = [&album_index]() {
      const QImage image = album_index.data(Qt::DecorationRole).value<QPixmap>().toImage();
      return image.pixelColor(image.width() / 2, image.height() / 2);
    };
    QSignalSpy spy_data_changed(&*model_, &CollectionModel::dataChanged);
    const QColor color = center_color();
    if (color == QColor(Qt::red) || color == QColor(Qt::blue)) return color;
    QElapsedTimer timer;
    timer.start();
    while (spy_data_changed.isEmpty() && timer.elapsed() < 10000) spy_data_changed.wait(100);
    return center_color();
  };

  ASSERT_TRUE(set_grouping(CollectionModel::GroupBy::YearAlbum));
  ASSERT_EQ(QColor(Qt::red), thumbnail_color());

  // The cover changes while the songs are grouped by album without the year.
  ASSERT_TRUE(set_grouping(CollectionModel::GroupBy::Album));
  ASSERT_EQ(QColor(Qt::red), thumbnail_color());
  cover.fill(Qt::blue);
  ASSERT_TRUE(cover.save(cover_filename));
  backend_->UpdateManualAlbumArt(song.effective_albumartist(), song.album(), song.disc(), QUrl::fromLocalFile(cover_filename));
  Drain();
  ASSERT_EQ(QColor(Qt::blue), thumbnail_color());

  ASSERT_TRUE(set_grouping(CollectionModel::GroupBy::YearAlbum));
  EXPECT_EQ(QColor(Qt::blue), thumbnail_color());

}

// Regression test: containers with the same thumbnail, like an album in two genres, only informed the container which started loading it, the other containers kept the icon without a cover.
TEST_F(CollectionModelTest, ContainersSharingThumbnailAreInformedWhenItIsLoaded) {

  ASSERT_TRUE(temp_dir_.isValid());
  const QString cover_filename = temp_dir_.path() + u"/cover.png"_s;
  QImage cover(100, 100, QImage::Format_ARGB32);
  cover.fill(Qt::red);
  ASSERT_TRUE(cover.save(cover_filename));

  QPixmapCache::clear();
  model_ = make_unique<CollectionModel>(backend_, make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()));
  collection_filter_ = model_->filter();
  model_->SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::Genre, CollectionModel::GroupBy::Album));

  for (const QString &genre : {u"Genre 1"_s, u"Genre 2"_s}) {
    Song song;
    song.Init(u"Title "_s + genre, u"Genre artist"_s, u"Genre album"_s, 123);
    song.set_genre(genre);
    song.set_mtime(0);
    song.set_ctime(0);
    song.set_art_manual(QUrl::fromLocalFile(cover_filename));
    AddSong(song);
  }

  QList<QPersistentModelIndex> album_indexes;
  for (int i = 0; i < model_->rowCount(QModelIndex()); ++i) {
    const QModelIndex idx = model_->index(i, 0, QModelIndex());
    if (!idx.data(CollectionModel::Role_IsDivider).toBool()) album_indexes << model_->index(0, 0, idx);
  }
  ASSERT_EQ(2, album_indexes.count());

  // Both albums are shown before the thumbnail is loaded.
  QSignalSpy spy_data_changed(&*model_, &CollectionModel::dataChanged);
  for (const QPersistentModelIndex &idx : std::as_const(album_indexes)) {
    idx.data(Qt::DecorationRole);
  }
  const auto informed = [&spy_data_changed](const QModelIndex &idx) {
    for (const QList<QVariant> &arguments : std::as_const(spy_data_changed)) {
      if (arguments.at(0).toModelIndex() == idx) return true;
    }
    return false;
  };
  QElapsedTimer timer;
  timer.start();
  while (!(informed(album_indexes.at(0)) && informed(album_indexes.at(1))) && timer.elapsed() < 10000) spy_data_changed.wait(100);

  for (const QPersistentModelIndex &idx : std::as_const(album_indexes)) {
    EXPECT_TRUE(informed(idx));
    const QImage image = idx.data(Qt::DecorationRole).value<QPixmap>().toImage();
    EXPECT_EQ(QColor(Qt::red), image.pixelColor(image.width() / 2, image.height() / 2));
  }

}

// The discs of an album can have other covers, each disc has its own thumbnail.
TEST_F(CollectionModelTest, DiscsHaveTheirOwnThumbnails) {

  ASSERT_TRUE(temp_dir_.isValid());
  QList<QColor> colors = QList<QColor>() << QColor(Qt::red) << QColor(Qt::blue);

  QPixmapCache::clear();
  model_ = make_unique<CollectionModel>(backend_, make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()));
  collection_filter_ = model_->filter();
  model_->SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::AlbumArtist, CollectionModel::GroupBy::AlbumDisc));

  for (int i = 0; i < colors.count(); ++i) {
    const QString cover_filename = temp_dir_.path() + u"/cover%1.png"_s.arg(i + 1);
    QImage cover(100, 100, QImage::Format_ARGB32);
    cover.fill(colors.at(i));
    ASSERT_TRUE(cover.save(cover_filename));
    Song song;
    song.Init(u"Title %1"_s.arg(i + 1), u"Disc artist"_s, u"Disc album"_s, 123);
    song.set_disc(i + 1);
    song.set_mtime(0);
    song.set_ctime(0);
    song.set_art_manual(QUrl::fromLocalFile(cover_filename));
    AddSong(song);
  }

  QModelIndex artist_index;
  for (int i = 0; i < model_->rowCount(QModelIndex()); ++i) {
    const QModelIndex idx = model_->index(i, 0, QModelIndex());
    if (!idx.data(CollectionModel::Role_IsDivider).toBool()) artist_index = idx;
  }
  ASSERT_TRUE(artist_index.isValid());
  ASSERT_EQ(2, model_->rowCount(artist_index));

  for (int row = 0; row < 2; ++row) {
    const QModelIndex disc_index = model_->index(row, 0, artist_index);
    QSignalSpy spy_data_changed(&*model_, &CollectionModel::dataChanged);
    disc_index.data(Qt::DecorationRole);
    QElapsedTimer timer;
    timer.start();
    while (spy_data_changed.isEmpty() && timer.elapsed() < 10000) spy_data_changed.wait(100);
    const QImage image = disc_index.data(Qt::DecorationRole).value<QPixmap>().toImage();
    EXPECT_EQ(colors.at(row), image.pixelColor(image.width() / 2, image.height() / 2)) << disc_index.data().toString().toStdString();
  }

}

// Regression test: the album thumbnail of a container was from the song it was created for, when the songs of that disc were removed, the cover of another disc was loaded and cached for the removed disc.
TEST_F(CollectionModelTest, AlbumThumbnailIsFromRemainingDiscWhenDiscIsRemoved) {

  ASSERT_TRUE(temp_dir_.isValid());
  const QList<QColor> colors = QList<QColor>() << QColor(Qt::red) << QColor(Qt::blue);

  QPixmapCache::clear();
  model_ = make_unique<CollectionModel>(backend_, make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()));
  collection_filter_ = model_->filter();
  model_->SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::AlbumArtist, CollectionModel::GroupBy::Album));

  SongList songs;
  for (int i = 0; i < colors.count(); ++i) {
    const QString cover_filename = temp_dir_.path() + u"/cover%1.png"_s.arg(i + 1);
    QImage cover(100, 100, QImage::Format_ARGB32);
    cover.fill(colors.at(i));
    ASSERT_TRUE(cover.save(cover_filename));
    Song song;
    song.Init(u"Title %1"_s.arg(i + 1), u"Disc artist"_s, u"Disc album"_s, 123);
    song.set_disc(i + 1);
    song.set_mtime(0);
    song.set_ctime(0);
    song.set_art_manual(QUrl::fromLocalFile(cover_filename));
    song = AddSong(song);
    song.set_id(i + 1);
    songs << song;
  }

  const auto thumbnail_color = [this]() {
    QModelIndex artist_index;
    for (int i = 0; i < model_->rowCount(QModelIndex()); ++i) {
      const QModelIndex idx = model_->index(i, 0, QModelIndex());
      if (!idx.data(CollectionModel::Role_IsDivider).toBool()) artist_index = idx;
    }
    const QModelIndex album_index = model_->index(0, 0, artist_index);
    if (!album_index.isValid()) return QColor();
    const auto center_color = [&album_index]() {
      const QImage image = album_index.data(Qt::DecorationRole).value<QPixmap>().toImage();
      return image.pixelColor(image.width() / 2, image.height() / 2);
    };
    QSignalSpy spy_data_changed(&*model_, &CollectionModel::dataChanged);
    const QColor color = center_color();
    if (color == QColor(Qt::red) || color == QColor(Qt::blue)) return color;
    QElapsedTimer timer;
    timer.start();
    while (spy_data_changed.isEmpty() && timer.elapsed() < 10000) spy_data_changed.wait(100);
    return center_color();
  };

  // The album is shown with the cover of the first disc.
  ASSERT_EQ(QColor(Qt::red), thumbnail_color());

  // The first disc is removed, the album is shown with the cover of the second disc.
  QEventLoop loop;
  QObject::connect(&*model_, &CollectionModel::rowsRemoved, &loop, &QEventLoop::quit);
  backend_->DeleteSongs(SongList() << songs.at(0));
  loop.exec();
  Drain();
  EXPECT_EQ(QColor(Qt::blue), thumbnail_color());

  // The cover of the second disc was not cached for the first disc.
  QPixmap first_disc_pixmap;
  if (QPixmapCache::find(CollectionModel::AlbumIconPixmapCacheKey(Song::Source::Collection, songs.at(0)), &first_disc_pixmap)) {
    const QImage image = first_disc_pixmap.toImage();
    EXPECT_NE(QColor(Qt::blue), image.pixelColor(image.width() / 2, image.height() / 2));
  }

}

// Regression test: with the size of the pixmap cache set to 0, a thumbnail couldn't be cached, so it was loaded again each time it was drawn, and never shown.
TEST_F(CollectionModelTest, ThumbnailIsShownWithCacheSizeZero) {

  ASSERT_TRUE(temp_dir_.isValid());
  const QString cover_filename = temp_dir_.path() + u"/cover.png"_s;
  QImage cover(100, 100, QImage::Format_ARGB32);
  cover.fill(Qt::red);
  ASSERT_TRUE(cover.save(cover_filename));

  const int previous_cache_limit = QPixmapCache::cacheLimit();
  const auto restore_settings = qScopeGuard([previous_cache_limit]() {
    Settings s;
    s.beginGroup(CollectionSettings::kSettingsGroup);
    s.remove(CollectionSettings::kSettingsCacheSize);
    s.endGroup();
    QPixmapCache::setCacheLimit(previous_cache_limit);
  });
  {
    Settings s;
    s.beginGroup(CollectionSettings::kSettingsGroup);
    s.setValue(CollectionSettings::kSettingsCacheSize, 0);
    s.endGroup();
  }

  QPixmapCache::clear();
  const SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>());
  model_ = make_unique<CollectionModel>(backend_, albumcover_loader);
  collection_filter_ = model_->filter();
  EXPECT_EQ(CollectionSettings::kSettingsCacheSizeMinimumKB, QPixmapCache::cacheLimit());
  model_->SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::Album));

  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_mtime(0);
  song.set_ctime(0);
  song.set_art_manual(QUrl::fromLocalFile(cover_filename));
  AddSong(song);
  ASSERT_EQ(1, model_->container_nodes(0).count());
  const QPersistentModelIndex album_index = model_->ItemToIndex(model_->container_nodes(0).first());

  // Get the thumbnail again when the model informs of it, like a view does.
  QSignalSpy spy_loaded(&*albumcover_loader, &AlbumCoverLoader::AlbumCoverLoaded);
  QObject::connect(&*model_, &CollectionModel::dataChanged, &*model_, [&album_index]() { album_index.data(Qt::DecorationRole); });
  album_index.data(Qt::DecorationRole);
  ASSERT_TRUE(spy_loaded.wait(10000));
  spy_loaded.wait(500);

  EXPECT_EQ(1, spy_loaded.count());
  const QImage image = album_index.data(Qt::DecorationRole).value<QPixmap>().toImage();
  ASSERT_FALSE(image.isNull());
  EXPECT_EQ(QColor(Qt::red), image.pixelColor(image.width() / 2, image.height() / 2));

}

// Regression test: the pixmap cache, which is shared with the other models and views, was cleared every time a model was created or the settings were reloaded without the disk cache.
TEST_F(CollectionModelTest, PixmapCacheOfOthersIsKeptWhenSettingsAreReloaded) {

  const QString other_cache_key = u"CollectionModelTest/other"_s;
  QPixmap other_pixmap(10, 10);
  other_pixmap.fill(Qt::green);
  ASSERT_TRUE(QPixmapCache::insert(other_cache_key, other_pixmap));

  model_ = make_unique<CollectionModel>(backend_, make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()));
  collection_filter_ = model_->filter();
  model_->ReloadSettings();
  model_->ClearIconDiskCache();

  QPixmap cached_pixmap;
  EXPECT_TRUE(QPixmapCache::find(other_cache_key, &cached_pixmap));
  QPixmapCache::remove(other_cache_key);

}

// Regression test: the thumbnails were kept when the types of covers changed, they could be of a type of cover which was no longer used.
TEST_F(CollectionModelTest, ThumbnailIsLoadedAgainWhenCoverTypesChange) {

  ASSERT_TRUE(temp_dir_.isValid());
  const QString cover_filename = temp_dir_.path() + u"/cover.png"_s;
  QImage cover(100, 100, QImage::Format_ARGB32);
  cover.fill(Qt::red);
  ASSERT_TRUE(cover.save(cover_filename));

  const QString cover_types_key = QLatin1String(CoversSettings::kSettingsGroup) + u'/' + QLatin1String(CoversSettings::kTypes);
  const auto remove_cover_types = qScopeGuard([cover_types_key]() { Settings().remove(cover_types_key); });
  Settings().remove(cover_types_key);

  // Without the disk cache, all the thumbnails were removed when the settings were reloaded.
  const QString disk_cache_enable_key = QLatin1String(CollectionSettings::kSettingsGroup) + u'/' + QLatin1String(CollectionSettings::kSettingsDiskCacheEnable);
  const auto remove_disk_cache_enable = qScopeGuard([disk_cache_enable_key]() { Settings().remove(disk_cache_enable_key); });
  Settings().setValue(disk_cache_enable_key, true);

  QPixmapCache::clear();
  model_ = make_unique<CollectionModel>(backend_, make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()));
  collection_filter_ = model_->filter();
  // The disk cache is in the temporary directory, the cache location is shared by the test processes on Windows and macOS.
  model_->SetIconDiskCacheDirectory(temp_dir_.filePath(u"pixmapcache"_s));
  model_->ReloadSettings();

  Song song;
  song.Init(u"Title"_s, u"Cover types artist"_s, u"Cover types album"_s, 123);
  song.set_mtime(0);
  song.set_ctime(0);
  song.set_art_manual(QUrl::fromLocalFile(cover_filename));
  AddSong(song);

  QModelIndex artist_index;
  for (int i = 0; i < model_->rowCount(QModelIndex()); ++i) {
    const QModelIndex idx = model_->index(i, 0, QModelIndex());
    if (!idx.data(CollectionModel::Role_IsDivider).toBool()) artist_index = idx;
  }
  ASSERT_TRUE(artist_index.isValid());
  const QPersistentModelIndex album_index = model_->index(0, 0, artist_index);
  ASSERT_TRUE(album_index.isValid());

  const auto thumbnail_color = [this, &album_index]() {
    QSignalSpy spy_data_changed(&*model_, &CollectionModel::dataChanged);
    album_index.data(Qt::DecorationRole);
    QElapsedTimer timer;
    timer.start();
    while (spy_data_changed.isEmpty() && timer.elapsed() < 10000) spy_data_changed.wait(100);
    const QImage image = album_index.data(Qt::DecorationRole).value<QPixmap>().toImage();
    return image.pixelColor(image.width() / 2, image.height() / 2);
  };
  ASSERT_EQ(QColor(Qt::red), thumbnail_color());

  // The manual covers are no longer used, the album has no cover.
  Settings().setValue(cover_types_key, QStringList() << u"art_embedded"_s << u"art_automatic"_s);
  model_->ReloadSettings();

  EXPECT_NE(QColor(Qt::red), thumbnail_color());

}

// Regression test: the thumbnails were cached by the album artist of a song, which is the artist of each song for a compilation without an album artist, so a cover change only removed the thumbnail of one artist, and the containers of the other artists, like the discs, kept the old cover.
TEST_F(CollectionModelTest, ThumbnailsOfCompilationWithoutAlbumArtistAreLoadedAgainWhenCoverChanges) {

  ASSERT_TRUE(temp_dir_.isValid());
  const QString cover_filename = temp_dir_.path() + u"/cover.png"_s;
  QImage cover(100, 100, QImage::Format_ARGB32);
  cover.fill(Qt::red);
  ASSERT_TRUE(cover.save(cover_filename));

  // The songs are loaded from the database when the grouping changes.
  UseDatabaseFile();
  QPixmapCache::clear();
  model_ = make_unique<CollectionModel>(backend_, make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()));
  collection_filter_ = model_->filter();

  const QStringList artists = QStringList() << u"Compilation artist 1"_s << u"Compilation artist 2"_s;
  for (int i = 0; i < artists.count(); ++i) {
    Song song;
    song.Init(u"Title %1"_s.arg(i + 1), artists.at(i), u"Compilation cover album"_s, 123);
    song.set_disc(i + 1);
    song.set_compilation(true);
    song.set_mtime(0);
    song.set_ctime(0);
    song.set_art_manual(QUrl::fromLocalFile(cover_filename));
    AddSong(song);
  }

  const auto set_grouping = [this](const CollectionModel::GroupBy album_group_by) {
    QSignalSpy spy_reset(&*model_, &CollectionModel::modelReset);
    model_->SetGroupBy(CollectionModel::Grouping(CollectionModel::GroupBy::AlbumArtist, album_group_by));
    // The model is reset when it starts loading the songs, and again when they're loaded.
    if (!WaitForResets(&spy_reset, 2)) return false;
    Drain();
    return true;
  };

  // A cached thumbnail is returned right away, otherwise the cover is loaded first.
  const auto thumbnail_colors = [this]() {
    QList<QColor> colors;
    QModelIndex artist_index;
    for (int i = 0; i < model_->rowCount(QModelIndex()); ++i) {
      const QModelIndex idx = model_->index(i, 0, QModelIndex());
      if (!idx.data(CollectionModel::Role_IsDivider).toBool()) artist_index = idx;
    }
    for (int row = 0; row < model_->rowCount(artist_index); ++row) {
      const QModelIndex album_index = model_->index(row, 0, artist_index);
      const auto center_color = [&album_index]() {
        const QImage image = album_index.data(Qt::DecorationRole).value<QPixmap>().toImage();
        return image.pixelColor(image.width() / 2, image.height() / 2);
      };
      QSignalSpy spy_data_changed(&*model_, &CollectionModel::dataChanged);
      QColor color = center_color();
      if (color != QColor(Qt::red) && color != QColor(Qt::blue)) {
        QElapsedTimer timer;
        timer.start();
        while (spy_data_changed.isEmpty() && timer.elapsed() < 10000) spy_data_changed.wait(100);
        color = center_color();
      }
      colors << color;
    }
    return colors;
  };

  ASSERT_TRUE(set_grouping(CollectionModel::GroupBy::AlbumDisc));
  ASSERT_EQ(QList<QColor>() << QColor(Qt::red) << QColor(Qt::red), thumbnail_colors());

  // The cover changes while the songs are grouped by album without the discs, the cover manager updates compilations without an album artist.
  ASSERT_TRUE(set_grouping(CollectionModel::GroupBy::Album));
  ASSERT_EQ(QList<QColor>() << QColor(Qt::red), thumbnail_colors());
  cover.fill(Qt::blue);
  ASSERT_TRUE(cover.save(cover_filename));
  for (const int disc : {1, 2}) {
    backend_->UpdateManualAlbumArt(QString(), u"Compilation cover album"_s, disc, QUrl::fromLocalFile(cover_filename));
  }
  Drain();
  ASSERT_EQ(QList<QColor>() << QColor(Qt::blue), thumbnail_colors());

  ASSERT_TRUE(set_grouping(CollectionModel::GroupBy::AlbumDisc));
  EXPECT_EQ(QList<QColor>() << QColor(Qt::blue) << QColor(Qt::blue), thumbnail_colors());

}

// Regression test: a file with an embedded cover which was changed, like when the embedded cover was replaced with a tag editor, kept the thumbnail of the old cover.
TEST_F(CollectionModelTest, ThumbnailIsClearedWhenFileWithEmbeddedCoverChanges) {

  Song song;
  song.Init(u"Title"_s, u"Embedded cover artist"_s, u"Embedded cover album"_s, 123);
  song.set_mtime(0);
  song.set_ctime(0);
  song.set_art_embedded(true);
  AddSong(song);

  QModelIndex artist_index;
  for (int i = 0; i < model_->rowCount(QModelIndex()); ++i) {
    const QModelIndex idx = model_->index(i, 0, QModelIndex());
    if (!idx.data(CollectionModel::Role_IsDivider).toBool()) artist_index = idx;
  }
  ASSERT_TRUE(artist_index.isValid());
  const QModelIndex album_index = model_->index(0, 0, artist_index);
  ASSERT_TRUE(album_index.isValid());

  const QString cache_key = CollectionModel::AlbumIconPixmapCacheKey(Song::Source::Collection, song);
  QPixmap pixmap(CollectionModel::kPrettyCoverSize, CollectionModel::kPrettyCoverSize);
  pixmap.fill(Qt::red);
  ASSERT_TRUE(QPixmapCache::insert(cache_key, pixmap));

  const QList<CollectionItem*> song_nodes = model_->song_nodes();
  ASSERT_EQ(1, song_nodes.count());
  Song changed_song = song_nodes.first()->metadata;
  changed_song.set_mtime(changed_song.mtime() + 10);
  model_->AddReAddOrUpdate(SongList() << changed_song);
  Drain();

  QPixmap cached_pixmap;
  EXPECT_FALSE(QPixmapCache::find(cache_key, &cached_pixmap));

}

TEST_F(CollectionModelTest, NoCoverThumbnailUsesDevicePixelRatio) {

  AddSong(u"Title"_s, u"No cover artist"_s, u"No cover album"_s, 123);

  QModelIndex artist_index;
  for (int i = 0; i < model_->rowCount(QModelIndex()); ++i) {
    const QModelIndex idx = model_->index(i, 0, QModelIndex());
    if (!idx.data(CollectionModel::Role_IsDivider).toBool()) artist_index = idx;
  }
  ASSERT_TRUE(artist_index.isValid());

  const QPixmap pixmap = model_->index(0, 0, artist_index).data(Qt::DecorationRole).value<QPixmap>();
  ASSERT_FALSE(pixmap.isNull());
  EXPECT_DOUBLE_EQ(qGuiApp->devicePixelRatio(), pixmap.devicePixelRatio());
  EXPECT_EQ(static_cast<int>(CollectionModel::kPrettyCoverSize * qGuiApp->devicePixelRatio()), pixmap.width());

}

#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
// Regression test: the filter string was changed before the proxy model knew which rows were shown, so without a row mapping, like after it was invalidated, no signals were sent for the changed rows.
TEST_F(CollectionModelTest, FilterStringChangeSendsRowSignals) {

  AddSong(u"Matching"_s, u"First"_s, u"Album"_s, 123);
  AddSong(u"Hidden"_s, u"Second"_s, u"Album"_s, 123);
  const int row_count = collection_filter_->rowCount(QModelIndex());
  ASSERT_GT(row_count, 1);

  // The rows can be removed and inserted in several parts.
  int removed_rows = 0;
  int inserted_rows = 0;
  QObject::connect(collection_filter_, &QAbstractItemModel::rowsRemoved, collection_filter_, [&removed_rows](const QModelIndex &parent, const int first, const int last) {
    if (!parent.isValid()) removed_rows += last - first + 1;
  });
  QObject::connect(collection_filter_, &QAbstractItemModel::rowsInserted, collection_filter_, [&inserted_rows](const QModelIndex &parent, const int first, const int last) {
    if (!parent.isValid()) inserted_rows += last - first + 1;
  });

  collection_filter_->invalidate();
  collection_filter_->SetFilterString(u"matching"_s);
  EXPECT_EQ(row_count - 1, removed_rows);
  EXPECT_EQ(0, inserted_rows);
  EXPECT_EQ(1, collection_filter_->rowCount(QModelIndex()));

  removed_rows = 0;
  collection_filter_->invalidate();
  collection_filter_->SetFilterString(QString());
  EXPECT_EQ(0, removed_rows);
  EXPECT_EQ(row_count - 1, inserted_rows);
  EXPECT_EQ(row_count, collection_filter_->rowCount(QModelIndex()));

}
#endif

}  // namespace
