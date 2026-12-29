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

#include <atomic>
#include <cstdlib>
#include <functional>
#include <memory>

#include "gtest_include.h"

#include <QCoreApplication>
#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QFuture>
#include <QMutexLocker>
#include <QThread>
#include <QThreadPool>
#include <QTemporaryDir>
#include <QtConcurrentRun>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/database.h"
#include "core/memorydatabase.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "playlist/playlist.h"
#include "playlist/playlistitem.h"
#include "playlist/tagcompleter.h"
#include "smartplaylists/smartplaylistsearch.h"
#include "smartplaylists/smartplaylistsearchterm.h"
#include "smartplaylists/playlistquerygenerator.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

// clazy:excludeall=non-pod-global-static,returning-void-expression

namespace {

class PlaylistQueryGeneratorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    database_ = make_shared<MemoryDatabase>(nullptr);
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    backend_->AddDirectory(u"/tmp"_s);

    SongList songs;
    const QStringList titles = QStringList() << u"A"_s << u"B"_s << u"C"_s << u"D"_s << u"E"_s;
    for (const QString &title : titles) {
      Song song;
      song.set_directory_id(1);
      song.set_url(QUrl::fromLocalFile(u"/tmp/"_s + title + u".flac"_s));
      song.set_mtime(1);
      song.set_ctime(1);
      song.set_filesize(1);
      song.set_title(title);
      songs << song;
    }
    backend_->AddOrUpdateSongs(songs);
    ASSERT_EQ(5, backend_->GetAllSongs().count());
  }

  static QStringList Titles(const PlaylistItemPtrList &items) {
    QStringList titles;
    for (const PlaylistItemPtr &item : items) {
      titles << item->EffectiveMetadata().title();
    }
    return titles;
  }

  void AddSongs(const QStringList &titles) {
    SongList songs;
    for (const QString &title : titles) {
      Song song;
      song.set_directory_id(1);
      song.set_url(QUrl::fromLocalFile(u"/tmp/extra%1.flac"_s.arg(songs.count())));
      song.set_mtime(1);
      song.set_ctime(1);
      song.set_filesize(1);
      song.set_title(title);
      songs << song;
    }
    backend_->AddOrUpdateSongs(songs);
  }

  // Returns the sorted titles of the songs matching a single title term.
  QStringList TitlesMatching(const SmartPlaylistSearchTerm::Operator op, const QString &value) {
    const SmartPlaylistSearch search(SmartPlaylistSearch::SearchType::And, SmartPlaylistSearch::TermList() << SmartPlaylistSearchTerm(SmartPlaylistSearchTerm::Field::Title, op, value), SmartPlaylistSearch::SortType::FieldAsc, SmartPlaylistSearchTerm::Field::Title, -1);
    PlaylistQueryGenerator generator(u"Test"_s, search, false);
    generator.set_collection_backend(backend_);
    return Titles(generator.Generate());
  }

  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> backend_;
};

TEST_F(PlaylistQueryGeneratorTest, SortedDynamicDoesNotSkipSongs) {

  const SmartPlaylistSearch search(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::FieldAsc, SmartPlaylistSearchTerm::Field::Title, 2);
  PlaylistQueryGenerator generator(u"Sorted"_s, search, true);
  generator.set_collection_backend(backend_);

  // Each batch should continue right after the previous one.
  QStringList titles = Titles(generator.Generate());
  titles << Titles(generator.GenerateMore(2));
  titles << Titles(generator.GenerateMore(2));

  EXPECT_EQ(QStringList() << u"A"_s << u"B"_s << u"C"_s << u"D"_s << u"E"_s, titles);

}

TEST_F(PlaylistQueryGeneratorTest, SortedDynamicDoesNotRepeatSongsWhenCollectionChanges) {

  const SmartPlaylistSearch search(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::FieldAsc, SmartPlaylistSearchTerm::Field::Title, 2);
  PlaylistQueryGenerator generator(u"Sorted"_s, search, true);
  generator.set_collection_backend(backend_);

  QStringList titles = Titles(generator.Generate());

  // A song added before the songs already added moves them one row down, the next batch should not add them again.
  Song song;
  song.set_directory_id(1);
  song.set_url(QUrl::fromLocalFile(u"/tmp/AA.flac"_s));
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  song.set_title(u"AA"_s);
  backend_->AddOrUpdateSongs(SongList() << song);

  titles << Titles(generator.GenerateMore(2));
  titles << Titles(generator.GenerateMore(2));

  EXPECT_EQ(QStringList() << u"A"_s << u"B"_s << u"C"_s << u"D"_s << u"E"_s, titles);

}

// Regression test: when songs were added to the collection before the songs already added, a batch with only songs which were skipped was empty, which turned off the dynamic playlist.
TEST_F(PlaylistQueryGeneratorTest, SortedDynamicSkipsToNextSongsWhenCollectionChanges) {

  const SmartPlaylistSearch search(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::FieldAsc, SmartPlaylistSearchTerm::Field::Title, 2);
  PlaylistQueryGenerator generator(u"Sorted"_s, search, true);
  generator.set_collection_backend(backend_);

  ASSERT_EQ(QStringList() << u"A"_s << u"B"_s, Titles(generator.Generate()));
  AddSongs(QStringList() << u"0"_s << u"1"_s);

  // One song is generated each time the playlist advances.
  EXPECT_EQ(QStringList() << u"C"_s, Titles(generator.GenerateMore(1)));
  EXPECT_EQ(QStringList() << u"D"_s, Titles(generator.GenerateMore(1)));
  EXPECT_EQ(QStringList() << u"E"_s, Titles(generator.GenerateMore(1)));

  // There are no more songs.
  EXPECT_EQ(QStringList(), Titles(generator.GenerateMore(1)));

}

TEST_F(PlaylistQueryGeneratorTest, RandomDynamicDoesNotRepeatSongs) {

  const SmartPlaylistSearch search(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::Random, SmartPlaylistSearchTerm::Field::Title, 2);
  PlaylistQueryGenerator generator(u"Random"_s, search, true);
  generator.set_collection_backend(backend_);

  QStringList titles = Titles(generator.Generate());
  titles << Titles(generator.GenerateMore(2));
  titles << Titles(generator.GenerateMore(2));

  // The songs already added are excluded, so all songs are added once.
  titles.sort();
  EXPECT_EQ(QStringList() << u"A"_s << u"B"_s << u"C"_s << u"D"_s << u"E"_s, titles);

}

// Regression test: the position was not saved, so after a restart, a sorted dynamic playlist added the first songs again.
TEST_F(PlaylistQueryGeneratorTest, SortedDynamicContinuesAfterRestoring) {

  const SmartPlaylistSearch search(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::FieldAsc, SmartPlaylistSearchTerm::Field::Title, 2);
  PlaylistQueryGenerator generator(u"Sorted"_s, search, true);
  generator.set_collection_backend(backend_);
  ASSERT_EQ(QStringList() << u"A"_s << u"B"_s, Titles(generator.Generate()));

  PlaylistQueryGenerator restored_generator;
  restored_generator.set_collection_backend(backend_);
  restored_generator.Load(generator.Save());
  EXPECT_TRUE(restored_generator.is_dynamic());
  EXPECT_EQ(QStringList() << u"C"_s << u"D"_s, Titles(restored_generator.GenerateMore(2)));

  // Generating a new playlist starts with the first songs.
  EXPECT_EQ(QStringList() << u"A"_s << u"B"_s, Titles(restored_generator.Generate()));

}

// Regression test: the songs already added were not saved, so after a restart, a random dynamic playlist could add the same songs again.
TEST_F(PlaylistQueryGeneratorTest, RandomDynamicDoesNotRepeatSongsAfterRestoring) {

  // The order is random.
  for (int i = 0; i < 20; ++i) {
    const SmartPlaylistSearch search(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::Random, SmartPlaylistSearchTerm::Field::Title, 2);
    PlaylistQueryGenerator generator(u"Random"_s, search, true);
    generator.set_collection_backend(backend_);
    QStringList titles = Titles(generator.Generate());

    PlaylistQueryGenerator restored_generator;
    restored_generator.set_collection_backend(backend_);
    restored_generator.Load(generator.Save());
    titles << Titles(restored_generator.GenerateMore(3));
    titles.sort();
    ASSERT_EQ(QStringList() << u"A"_s << u"B"_s << u"C"_s << u"D"_s << u"E"_s, titles);
  }

}

// Data saved by older versions doesn't have the state, the settings are still loaded, and data which can't be read is ignored.
TEST_F(PlaylistQueryGeneratorTest, LoadsDataWithoutState) {

  const SmartPlaylistSearch search(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::FieldAsc, SmartPlaylistSearchTerm::Field::Title, 2);
  QByteArray old_data;
  {
    QDataStream s(&old_data, QIODevice::WriteOnly);
    s << search << true;
  }

  // The second has a truncated list of songs.
  const QList<QByteArray> datas = QList<QByteArray>() << old_data << QByteArray(old_data + QByteArray("\x00\x00\x00\x05\x00", 5));
  for (const QByteArray &data : datas) {
    PlaylistQueryGenerator generator;
    generator.set_collection_backend(backend_);
    generator.Load(data);
    EXPECT_TRUE(generator.is_dynamic());
    EXPECT_EQ(2, generator.GetDynamicFuture());
    EXPECT_EQ(QStringList() << u"A"_s << u"B"_s, Titles(generator.GenerateMore(2)));
  }

  // The state is only saved for dynamic playlists.
  PlaylistQueryGenerator generator(u"Sorted"_s, search, false);
  QByteArray data;
  {
    QDataStream s(&data, QIODevice::WriteOnly);
    s << search << false;
  }
  EXPECT_EQ(data, generator.Save());

}

TEST_F(PlaylistQueryGeneratorTest, TextTermsMatchWildcardsLiterally) {

  AddSongs(QStringList() << u"100% Hits"_s << u"100 Hits"_s << u"a_b"_s << u"axb"_s << u"back\\slash"_s);

  // "%" and "_" are LIKE wildcards, they should only match themselves.
  EXPECT_EQ(QStringList() << u"100% Hits"_s, TitlesMatching(SmartPlaylistSearchTerm::Operator::Contains, u"%"_s));
  EXPECT_EQ(QStringList() << u"a_b"_s, TitlesMatching(SmartPlaylistSearchTerm::Operator::Contains, u"_"_s));
  EXPECT_EQ(QStringList() << u"100% Hits"_s, TitlesMatching(SmartPlaylistSearchTerm::Operator::StartsWith, u"100%"_s));
  EXPECT_EQ(QStringList() << u"a_b"_s, TitlesMatching(SmartPlaylistSearchTerm::Operator::EndsWith, u"_b"_s));
  EXPECT_EQ(QStringList() << u"back\\slash"_s, TitlesMatching(SmartPlaylistSearchTerm::Operator::Contains, u"\\"_s));
  EXPECT_FALSE(TitlesMatching(SmartPlaylistSearchTerm::Operator::NotContains, u"_"_s).contains(u"a_b"_s));
  EXPECT_TRUE(TitlesMatching(SmartPlaylistSearchTerm::Operator::NotContains, u"_"_s).contains(u"axb"_s));

}

TEST_F(PlaylistQueryGeneratorTest, TextEqualsIsExactAndCaseInsensitive) {

  AddSongs(QStringList() << u"a_b"_s << u"axb"_s);

  // Equals should not treat "_" as a wildcard, but still ignore case like before.
  EXPECT_EQ(QStringList() << u"a_b"_s, TitlesMatching(SmartPlaylistSearchTerm::Operator::Equals, u"a_b"_s));
  EXPECT_EQ(QStringList() << u"a_b"_s, TitlesMatching(SmartPlaylistSearchTerm::Operator::Equals, u"A_B"_s));
  EXPECT_EQ(QStringList() << u"A"_s, TitlesMatching(SmartPlaylistSearchTerm::Operator::Equals, u"a"_s));

  // NotEquals is the opposite of Equals, so it ignores case too.
  EXPECT_FALSE(TitlesMatching(SmartPlaylistSearchTerm::Operator::NotEquals, u"a"_s).contains(u"A"_s));
  EXPECT_TRUE(TitlesMatching(SmartPlaylistSearchTerm::Operator::NotEquals, u"a"_s).contains(u"B"_s));

}

TEST(PlaylistQueryGeneratorConcurrentTest, ConcurrentRandomDynamicDoesNotRepeatSongs) {

  // A database file instead of a memory database, since every thread has its own connection, and a memory database is not shared between connections.
  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  SharedPtr<Database> database = make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<CollectionBackend> backend = make_shared<CollectionBackend>();
  backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  backend->AddDirectory(u"/tmp"_s);

  constexpr int kSongCount = 20;
  SongList songs;
  for (int i = 0; i < kSongCount; ++i) {
    Song song;
    song.set_directory_id(1);
    song.set_url(QUrl::fromLocalFile(u"/tmp/%1.flac"_s.arg(i)));
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_title(QString::number(i));
    songs << song;
  }
  backend->AddOrUpdateSongs(songs);
  ASSERT_EQ(kSongCount, backend->GetAllSongs().count());

  const SmartPlaylistSearch search(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::Random, SmartPlaylistSearchTerm::Field::Title, kSongCount);
  PlaylistQueryGenerator generator(u"Random"_s, search, true);
  generator.set_collection_backend(backend);

  // Generate more songs from several threads at once, like a dynamic playlist advanced again before the previous songs were generated.
  // Each call excludes the songs added by the calls before it, so no song is added twice.
  constexpr int kCallCount = 10;
  QThreadPool threadpool;
  threadpool.setMaxThreadCount(kCallCount);
  QList<QFuture<PlaylistItemPtrList>> futures;
  for (int i = 0; i < kCallCount; ++i) {
    futures << QtConcurrent::run(&threadpool, [&generator]() { return generator.GenerateMore(1); });
  }

  QStringList titles;
  for (QFuture<PlaylistItemPtrList> &future : futures) {
    future.waitForFinished();
    for (const PlaylistItemPtr &item : future.result()) {
      titles << item->EffectiveMetadata().title();
    }
  }

  EXPECT_EQ(kCallCount, titles.count());
  EXPECT_EQ(kCallCount, QSet<QString>(titles.begin(), titles.end()).count());

}

// A playlist is saved while the database is locked, so saving must not wait for songs being generated, which waits for the database.
TEST(PlaylistQueryGeneratorConcurrentTest, SaveWhileGeneratingWithLockedDatabase) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  SharedPtr<Database> database = make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<CollectionBackend> backend = make_shared<CollectionBackend>();
  backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));

  const SmartPlaylistSearch search(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::FieldAsc, SmartPlaylistSearchTerm::Field::Title, 2);
  PlaylistQueryGenerator generator(u"Sorted"_s, search, true);
  generator.set_collection_backend(backend);

  QThreadPool threadpool;
  QFuture<PlaylistItemPtrList> generate_future;
  QFuture<QByteArray> save_future;
  bool saved = false;
  {
    QMutexLocker l(database->Mutex());
    generate_future = QtConcurrent::run(&threadpool, [&generator]() { return generator.GenerateMore(1); });
    // Wait until the generator is likely waiting for the database.
    QThread::msleep(100);
    save_future = QtConcurrent::run(&threadpool, [&generator]() { return generator.Save(); });
    QElapsedTimer timer;
    timer.start();
    while (!save_future.isFinished() && timer.elapsed() < 5000) QThread::msleep(1);
    saved = save_future.isFinished();
  }
  generate_future.waitForFinished();
  save_future.waitForFinished();
  EXPECT_TRUE(saved);

}

#ifdef GTEST_HAS_DEATH_TEST

// Destroys the application while a thread of the global thread pool is about to read the database, and exits with 0 when it read the expected titles.
[[noreturn]] void DestroyApplicationWhileReadingTitles(const std::function<QStringList()> &read_titles, const QStringList &expected_titles) {

  std::atomic<bool> started = false;
  QStringList titles;
  QThreadPool::globalInstance()->start([&read_titles, &started, &titles]() {
    started = true;
    // Like waiting for the database, it's read after the application instance is cleared, unless destroying the application waits for this thread before that.
    const QDeadlineTimer deadline(500);
    while (QCoreApplication::instance() && !deadline.hasExpired()) QThread::msleep(1);
    titles = read_titles();
  });
  while (!started) QThread::msleep(1);

  // It's on the stack of main(), which isn't returned to. The threads of the global thread pool are finished after this.
  QCoreApplication::instance()->~QCoreApplication();
  titles.sort();
  std::_Exit(titles == expected_titles ? 0 : 1);

}

// Regression test: generating a smart playlist, or reading the values for the tag completion, crashed when it was still running when the application was destroyed.
TEST(PlaylistQueryGeneratorExitTest, DatabaseIsReadBeforeApplicationIsDestroyed) {

  // The threads of this process don't exist in a forked process, so the test is run again in a new process.
  testing::GTEST_FLAG(death_test_style) = "threadsafe";

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  SharedPtr<Database> database = make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<CollectionBackend> backend = make_shared<CollectionBackend>();
  backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  backend->AddDirectory(u"/tmp"_s);

  Song song;
  song.set_directory_id(1);
  song.set_url(QUrl::fromLocalFile(u"/tmp/song.flac"_s));
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  song.set_title(u"Title"_s);
  song.set_titlesort(u"Sort title"_s);
  backend->AddOrUpdateSongs(SongList() << song);
  ASSERT_EQ(1, backend->GetAllSongs().count());

  const auto generate = [backend]() {
    const SmartPlaylistSearch search(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::FieldAsc, SmartPlaylistSearchTerm::Field::Title, -1);
    PlaylistQueryGenerator generator(u"Test"_s, search, false);
    generator.set_collection_backend(backend);
    QStringList titles;
    const PlaylistItemPtrList items = generator.Generate();
    for (const PlaylistItemPtr &item : items) {
      titles << item->EffectiveMetadata().title();
    }
    return titles;
  };
  EXPECT_EXIT(DestroyApplicationWhileReadingTitles(generate, QStringList(u"Title"_s)), testing::ExitedWithCode(0), "");

  const auto complete = [backend]() { return TagCompleter::Values(backend, Playlist::Column::TitleSort); };
  EXPECT_EXIT(DestroyApplicationWhileReadingTitles(complete, QStringList(u"Sort title"_s)), testing::ExitedWithCode(0), "");

}

#endif  // GTEST_HAS_DEATH_TEST

}  // namespace
