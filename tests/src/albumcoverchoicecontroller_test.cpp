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

#include "config.h"

#include <algorithm>
#include <memory>
#include <functional>
#include <optional>

#include <utility>

#include "gtest_include.h"

#include <QCoreApplication>
#include <QThread>
#include <QMutexLocker>
#include <QTemporaryDir>
#include <QDir>
#include <QFileInfo>
#include <QDateTime>
#include <QStandardPaths>
#include <QStringList>
#include <QByteArray>
#include <QUrl>
#include <QDialogButtonBox>
#include <QFile>
#include <QString>
#include <QImage>
#include <QColor>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <QSignalSpy>
#include <QScopeGuard>
#include <QApplication>
#include <QMessageBox>
#include <QFileDialog>
#include <QLineEdit>
#include <QSize>
#include <QSizeF>
#include <QPixmap>
#include <QDialog>
#include <QScreen>
#include <QLabel>
#include <QMetaObject>
#include <QList>
#include <QAbstractButton>
#include <QBuffer>
#include <QImageReader>
#include <QMimeData>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QPoint>
#include <QPointF>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/database.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "tagger/taggerclient.h"
#include "tagger/taggerloadcoverimagereply.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/albumcoverloaderresult.h"
#include "covermanager/currentalbumcoverloader.h"
#include "covermanager/coverproviders.h"
#include "covermanager/albumcoverchoicecontroller.h"
#include "covermanager/albumcoverfetcher.h"
#include "covermanager/coversearchstatistics.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "constants/coverssettings.h"
#include "utilities/coveroptions.h"
#include "utilities/coverutils.h"
#include "covermanager/albumcoverimageresult.h"
#include "covermanager/albumcoverimageresult.h"
#include "covermanager/confirmedcoverfiles.h"
#include "streaming/streamingservices.h"
#include "utilities/imageutils.h"

#include "deleteconfirmationanswer.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

// clazy:excludeall=non-pod-global-static

namespace {

class AlbumCoverChoiceControllerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    tagger_client_ = SharedPtr<TaggerClient>(new TaggerClient(), [](TaggerClient *tagger_client) { tagger_client->deleteLater(); });
    tagger_client_thread_ = new QThread();
    tagger_client_->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();
    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<MemoryDatabase>(nullptr);
    collection_backend_ = make_shared<CollectionBackend>();
    collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    albumcover_loader_ = make_shared<AlbumCoverLoader>(tagger_client_);
  }

  void TearDown() override {
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_thread_;
  }

  // Processes events until the condition is true, returns false on timeout.
  template <typename Condition>
  static bool WaitFor(Condition condition, const int timeout_msec = 10000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
      if (timer.elapsed() > timeout_msec) return false;
      QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    return true;
  }

  // Returns true when the embedded cover of the file is mostly the color.
  // The cover is loaded in the tagger thread, after the cover being saved there, since loading it here at the same time can make the save fail on Windows, where TagLib can't open a file for writing while it's open elsewhere.
  bool HasEmbeddedCoverColor(const QString &filename, const QColor &color) const {
    // The Finished signal is queued to this thread, so it's not emitted before it's connected here.
    TaggerLoadCoverImageReplyPtr reply = tagger_client_->LoadCoverImageAsync(filename);
    // The wait is bounded, so the test fails instead of hanging when Finished is not emitted.
    constexpr int kTimeoutMsec = 30000;
    bool finished = false;
    QEventLoop loop;
    QObject::connect(&*reply, &TaggerLoadCoverImageReply::Finished, &loop, [&loop, &finished]() {
      finished = true;
      loop.quit();
    });
    QTimer::singleShot(kTimeoutMsec, &loop, &QEventLoop::quit);
    loop.exec();
    if (!finished) {
      ADD_FAILURE() << "Timed out loading the embedded cover of " << filename.toStdString();
      return false;
    }
    const QImage image = reply->image();
    if (!reply->success() || image.isNull()) return false;
    const QColor pixel = image.pixelColor(image.width() / 2, image.height() / 2);
    return qAbs(pixel.red() - color.red()) < 32 && qAbs(pixel.green() - color.green()) < 32 && qAbs(pixel.blue() - color.blue()) < 32;
  }

  static QImage CreateImage(const QColor &color) {
    QImage image(64, 64, QImage::Format_RGB32);
    image.fill(color);
    return image;
  }

  QThread *tagger_client_thread_ = nullptr;
  SharedPtr<TaggerClient> tagger_client_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> collection_backend_;
  SharedPtr<AlbumCoverLoader> albumcover_loader_;
};

// Regression test: two automatic cover searches for songs of the same album both saved the cover, the second one with a "0" prefix, since the cover was not overwritten.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchesForSameAlbumSaveOneCover) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Album));
    s.setValue(CoversSettings::kSaveFilename, static_cast<int>(CoverOptions::CoverFilename::Pattern));
    s.setValue(CoversSettings::kSaveOverwrite, false);
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  SongList songs;
  for (int track = 1; track <= 2; ++track) {
    Song song(Song::Source::Collection);
    song.Init(u"Title %1"_s.arg(track), u"Artist"_s, u"Album"_s, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"%1.flac"_s.arg(track))));
    song.set_track(track);
    song.set_valid(true);
    songs << song;
  }

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  // The second song is played while the search for the first song is still running.
  const quint64 first_id = controller.SearchCoverAutomatically(songs.at(0));
  const quint64 second_id = controller.SearchCoverAutomatically(songs.at(1));
  EXPECT_EQ(first_id, second_id);

  // The searches find the cover, before the searches without providers are finished.
  for (const quint64 id : {first_id, second_id}) {
    Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());
  }

  const QStringList cover_files = QDir(temp_dir.path()).entryList(QStringList() << u"*.jpg"_s, QDir::Files);
  EXPECT_EQ(1, cover_files.count()) << cover_files.join(u", "_s).toStdString();

}

// Songs without an album are searched for by the title, so the searches are not shared, otherwise the second song would get the cover of the first song.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchesForSongsWithoutAlbumAreSeparate) {

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

  SongList songs;
  for (int track = 1; track <= 2; ++track) {
    Song song(Song::Source::Collection);
    song.Init(u"Title %1"_s.arg(track), u"Artist"_s, QString(), 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(u"/music/%1.flac"_s.arg(track)));
    song.set_valid(true);
    songs << song;
  }

  EXPECT_NE(controller.SearchCoverAutomatically(songs.at(0)), controller.SearchCoverAutomatically(songs.at(1)));

}

// Regression test: the cover found for a collection song without an album was set for all songs without an album by the artist, or embedded in the files of the album with the title of the song as its name.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchForSongWithoutAlbumOnlySavesCoverToSong) {

  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  for (const CoverOptions::CoverType cover_type : {CoverOptions::CoverType::Cache, CoverOptions::CoverType::Album, CoverOptions::CoverType::Embedded}) {
    SCOPED_TRACE(static_cast<int>(cover_type));
    {
      Settings s;
      s.beginGroup(CoversSettings::kSettingsGroup);
      s.setValue(CoversSettings::kSaveType, static_cast<int>(cover_type));
      s.endGroup();
    }

    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());

    // The songs of an album are read in another thread, which has its own database with the in-memory database, so the database is in a file.
    // The previous database is deleted before the new one is created, the in-memory database reports all open connections when it's deleted.
    collection_backend_.reset();
    database_.reset();
    database_ = make_shared<Database>(task_manager_, nullptr, temp_dir.filePath(u"strawberry.db"_s));
    const QScopeGuard close_database([this]() { database_->Close(); });
    collection_backend_ = make_shared<CollectionBackend>();
    collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    collection_backend_->AddDirectory(temp_dir.path());

    // The first song has the name of the album as its title.
    // The name is different for each cover type, otherwise the cover already saved in the cache would be used for the song.
    const QString name = u"Name %1"_s.arg(static_cast<int>(cover_type));
    const QStringList titles = QStringList() << name << u"Other Title"_s << u"Album Track"_s;
    SongList songs;
    for (int i = 0; i < titles.count(); ++i) {
      const QString filename = temp_dir.filePath(u"song%1.mp3"_s.arg(i));
      ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
      ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
      Song song(Song::Source::LocalFile);
      ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
      song.set_source(Song::Source::Collection);
      song.set_directory_id(1);
      song.set_title(titles.value(i));
      song.set_artist(u"Artist"_s);
      song.set_albumartist(QString());
      song.set_album(i == 2 ? name : QString());
      song.set_art_embedded(false);
      songs << song;
    }
    collection_backend_->AddOrUpdateSongs(songs);
    ASSERT_EQ(3, collection_backend_->GetAllSongs().count());

    AlbumCoverChoiceController controller;
    controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
    AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
    ASSERT_NE(nullptr, cover_fetcher);
    QSignalSpy spy_songs_changed(&*collection_backend_, &CollectionBackend::SongsChanged);

    const quint64 id = controller.SearchCoverAutomatically(collection_backend_->GetSongByUrl(songs.at(0).url()));
    Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(QUrl(), u"image/jpeg"_s, ImageUtils::SaveImageToJpegData(CreateImage(Qt::red))), CoverSearchStatistics());
    ASSERT_TRUE(WaitFor([&spy_songs_changed]() { return !spy_songs_changed.isEmpty(); }));

    // Only the song is changed, the art of the changed song is what's stored for it.
    ASSERT_EQ(1, spy_songs_changed.count());
    const SongList changed_songs = spy_songs_changed.first().first().value<SongList>();
    ASSERT_EQ(1, changed_songs.count());
    EXPECT_EQ(songs.at(0).url(), changed_songs.first().url());
    const bool embedded = cover_type == CoverOptions::CoverType::Embedded;
    EXPECT_EQ(embedded, changed_songs.first().art_embedded());
    EXPECT_EQ(embedded, changed_songs.first().art_manual().isEmpty());
    for (int i = 0; i < songs.count(); ++i) {
      EXPECT_EQ(embedded && i == 0, HasEmbeddedCoverColor(songs.at(i).url().toLocalFile(), Qt::red)) << i;
    }
  }

}

// Regression test: a cover the user set or unset while the cover was searched for automatically was replaced by the cover found.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchKeepsCoverChangedWhileSearching) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString chosen_cover_filename = temp_dir.filePath(u"chosen.jpg"_s);
  ASSERT_TRUE(CreateImage(Qt::blue).save(chosen_cover_filename, "JPG"));
  const QUrl chosen_cover_url = QUrl::fromLocalFile(chosen_cover_filename);

  collection_backend_->AddDirectory(temp_dir.path());
  SongList songs;
  for (int i = 1; i <= 4; ++i) {
    Song song(Song::Source::Collection);
    song.Init(u"Title"_s, u"Artist"_s, u"Changed While Searching %1"_s.arg(i), 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"%1.flac"_s.arg(i))));
    song.set_directory_id(1);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_valid(true);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader = make_shared<CurrentAlbumCoverLoader>(albumcover_loader_);
  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, current_albumcover_loader, make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);
  QSignalSpy spy_search_done(&controller, &AlbumCoverChoiceController::AutomaticCoverSearchDone);

  // The cover of the playing song is set or unset in the player, or set for the album in the collection, like from the album cover manager, or not changed.
  for (int i = 1; i <= 4; ++i) {
    SCOPED_TRACE(i);
    Song song = collection_backend_->GetSongById(i);
    ASSERT_TRUE(song.is_valid());
    current_albumcover_loader->LoadAlbumCover(song);
    const quint64 id = controller.SearchCoverAutomatically(song);
    switch (i) {
      case 1:
        controller.SaveArtManualToSong(song, chosen_cover_url);
        break;
      case 2:
        controller.UnsetCover(song);
        break;
      case 3:
        collection_backend_->UpdateManualAlbumArt(song.effective_albumartist(), song.album(), song.disc(), chosen_cover_url);
        break;
      default:
        break;
    }
    // The search without providers is also finished, when the events are processed.
    spy_search_done.clear();
    Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());
    EXPECT_EQ(1, spy_search_done.count());
    QCoreApplication::processEvents();

    const Song collection_song = collection_backend_->GetSongById(i);
    const Song &current_song = current_albumcover_loader->last_song();
    EXPECT_EQ(song.url(), current_song.url());
    EXPECT_EQ(collection_song.art_manual(), current_song.art_manual());
    EXPECT_EQ(collection_song.art_unset(), current_song.art_unset());
    EXPECT_EQ(i == 2, collection_song.art_unset());
    if (i == 1 || i == 3) {
      EXPECT_EQ(chosen_cover_url, collection_song.art_manual());
    }
    else if (i == 2) {
      EXPECT_TRUE(collection_song.art_manual().isEmpty());
    }
    else {
      // The cover is in the cache, which is shared with the other tests.
      EXPECT_NE(chosen_cover_url, collection_song.art_manual());
      EXPECT_TRUE(QFile::remove(collection_song.art_manual().toLocalFile()));
    }
  }

}

// The cover is embedded in each file of a shared search for songs which are not in the collection.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchForSameAlbumEmbedsCoverInEachFile) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  SongList songs;
  for (int track = 1; track <= 2; ++track) {
    const QString filename = temp_dir.filePath(u"%1.mp3"_s.arg(track));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
    Song song(Song::Source::LocalFile);
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
    ASSERT_TRUE(song.save_embedded_cover_supported());
    song.set_artist(u"Artist"_s);
    song.set_album(u"Album"_s);
    songs << song;
  }

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  const quint64 id = controller.SearchCoverAutomatically(songs.at(0));
  ASSERT_EQ(id, controller.SearchCoverAutomatically(songs.at(1)));

  const QByteArray image_data = ImageUtils::SaveImageToJpegData(CreateImage(Qt::red));
  ASSERT_FALSE(image_data.isEmpty());
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(QUrl(), u"image/jpeg"_s, image_data), CoverSearchStatistics());

  for (const Song &song : std::as_const(songs)) {
    const QString filename = song.url().toLocalFile();
    EXPECT_TRUE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::red); })) << filename.toStdString();
  }

}

// Songs of the album in another directory get their own cover file, also when the cover can't be saved in the directory of the first song.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchForSameAlbumSavesCoverInEachDirectory) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Album));
    s.setValue(CoversSettings::kSaveFilename, static_cast<int>(CoverOptions::CoverFilename::Pattern));
    s.setValue(CoversSettings::kSaveOverwrite, false);
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString readonly_dir = temp_dir.filePath(u"CD1"_s);
  const QString writable_dir = temp_dir.filePath(u"CD2"_s);
  ASSERT_TRUE(QDir().mkpath(readonly_dir));
  ASSERT_TRUE(QDir().mkpath(writable_dir));
  ASSERT_TRUE(QFile::setPermissions(readonly_dir, QFile::ReadOwner | QFile::ExeOwner));
  const auto restore_permissions = qScopeGuard([&readonly_dir]() { QFile::setPermissions(readonly_dir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner); });
  if (QFileInfo(readonly_dir).isWritable()) {
    GTEST_SKIP() << "The directory is still writable, like when running as root.";
  }

  SongList songs;
  int track = 0;
  for (const QString &dir : {readonly_dir, writable_dir}) {
    ++track;
    Song song(Song::Source::Collection);
    song.Init(u"Title %1"_s.arg(track), u"Artist"_s, u"Album"_s, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(dir + u"/%1.flac"_s.arg(track)));
    song.set_track(track);
    song.set_valid(true);
    songs << song;
  }

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  const quint64 id = controller.SearchCoverAutomatically(songs.at(0));
  ASSERT_EQ(id, controller.SearchCoverAutomatically(songs.at(1)));
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  const QStringList cover_files = QDir(writable_dir).entryList(QStringList() << u"*.jpg"_s, QDir::Files);
  EXPECT_EQ(1, cover_files.count()) << cover_files.join(u", "_s).toStdString();

}

// Regression test: the engine reports ALAC for an MP4 file with ALAC while it's playing, which was not a type covers can be embedded in, so the cover was saved in the cache, and deleting the cover left the embedded cover in the file.
TEST_F(AlbumCoverChoiceControllerTest, CoverIsEmbeddedInPlayingALACSong) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  const QScopeGuard remove_settings([]() {
    Settings s;
    s.remove(QLatin1String(CoversSettings::kSettingsGroup));
  });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.m4a"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.m4a"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
  ASSERT_EQ(Song::FileType::MP4, song.filetype());
  song.set_artist(u"Artist"_s);
  song.set_album(u"Album"_s);
  song.set_filetype(Song::FileType::ALAC);

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  controller.ReloadSettings();
  QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);

  // There is no cover file when the cover is embedded.
  EXPECT_TRUE(controller.SaveCoverAutomatic(song, AlbumCoverImageResult(CreateImage(Qt::blue))).isEmpty());
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 1; }));
  EXPECT_TRUE(spy_embedded_cover_saved.first().at(1).toBool());
  EXPECT_TRUE(HasEmbeddedCoverColor(filename, Qt::blue));

  song.set_art_embedded(true);
  ASSERT_TRUE(controller.DeleteCover(song, true));
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 2; }));
  EXPECT_TRUE(spy_embedded_cover_saved.last().at(1).toBool());
  EXPECT_FALSE(HasEmbeddedCoverColor(filename, Qt::blue));

}

// Deleting the cover of the files of an album in one file type only removes the deleted cover file from the current song, when it's a song of the album in another file type.
TEST_F(AlbumCoverChoiceControllerTest, DeletingCoverOfFilesKeepsEmbeddedCoverOfCurrentSong) {

  SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader = make_shared<CurrentAlbumCoverLoader>(albumcover_loader_);
  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, current_albumcover_loader, make_shared<CoverProviders>(), make_shared<StreamingServices>());

  // The cover file doesn't exist, so nothing is deleted.
  const QUrl cover_url = QUrl::fromLocalFile(u"/music/cover.jpg"_s);
  Song flac_song(Song::Source::Collection);
  flac_song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 1'000'000'000LL);
  flac_song.set_url(QUrl::fromLocalFile(u"/music/song.flac"_s));
  flac_song.set_filetype(Song::FileType::FLAC);
  flac_song.set_art_automatic(cover_url);
  Song mp3_song = flac_song;
  mp3_song.set_url(QUrl::fromLocalFile(u"/music/song.mp3"_s));
  mp3_song.set_filetype(Song::FileType::MPEG);
  mp3_song.set_art_embedded(true);

  current_albumcover_loader->LoadAlbumCover(mp3_song);
  Song song = flac_song;
  ASSERT_TRUE(controller.DeleteCover(song, false, ConfirmedCoverFiles(), QList<QUrl>() << flac_song.url()));
  EXPECT_TRUE(current_albumcover_loader->last_song().art_embedded());
  EXPECT_TRUE(current_albumcover_loader->last_song().art_automatic().isEmpty());

  // A song in the files loses all of the cover.
  flac_song.set_art_embedded(true);
  current_albumcover_loader->LoadAlbumCover(flac_song);
  song = flac_song;
  song.set_art_embedded(false);
  ASSERT_TRUE(controller.DeleteCover(song, false, ConfirmedCoverFiles(), QList<QUrl>() << flac_song.url()));
  EXPECT_FALSE(current_albumcover_loader->last_song().art_embedded());
  EXPECT_TRUE(current_albumcover_loader->last_song().art_automatic().isEmpty());

}

// Regression test: a cover result with only an image, like an image dropped on the cover, was saved as empty cover data, which removed the embedded cover instead of replacing it.
TEST_F(AlbumCoverChoiceControllerTest, EmbeddingImageOnlyResultReplacesCover) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
  ASSERT_TRUE(song.save_embedded_cover_supported());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

  // The file has an embedded cover.
  const QByteArray blue_image_data = ImageUtils::SaveImageToJpegData(CreateImage(Qt::blue));
  ASSERT_FALSE(blue_image_data.isEmpty());
  controller.SaveCoverEmbeddedToCollectionSongs(song, QString(), blue_image_data, u"image/jpeg"_s);
  ASSERT_TRUE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::blue); }));

  // An image without the image data replaces the embedded cover.
  controller.SaveCoverEmbeddedToCollectionSongs(song, AlbumCoverImageResult(CreateImage(Qt::red)));
  EXPECT_TRUE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::red); }));

}

// Regression test: the songs of the album were looked up without the compilations, so saving the embedded cover of a compilation song from the player did nothing.
TEST_F(AlbumCoverChoiceControllerTest, EmbeddingCoverSavesToCompilationSongs) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // The songs of the album are read in another thread, which has its own database with the in-memory database, so the database is in a file.
  // The in-memory database is deleted first, it reports all open connections when it's deleted.
  collection_backend_.reset();
  database_.reset();
  database_ = make_shared<Database>(task_manager_, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  // Unlike the in-memory database, the connection isn't closed when the database is deleted, it's closed before the directory with the database file is removed, also when the test returns early.
  const QScopeGuard close_database([this]() { database_->Close(); });
  collection_backend_ = make_shared<CollectionBackend>();
  collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend_->AddDirectory(temp_dir.path());

  SongList songs;
  for (int i = 1; i <= 2; ++i) {
    const QString filename = temp_dir.filePath(u"song%1.mp3"_s.arg(i));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
    Song song(Song::Source::LocalFile);
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
    ASSERT_TRUE(song.save_embedded_cover_supported());
    song.set_source(Song::Source::Collection);
    song.set_directory_id(1);
    song.set_title(u"Title %1"_s.arg(i));
    song.set_artist(u"Artist %1"_s.arg(i));
    song.set_albumartist(QString());
    song.set_album(u"Compilation"_s);
    song.set_compilation(true);
    song.set_art_embedded(false);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);
  ASSERT_EQ(2, collection_backend_->GetAllSongs().count());
  ASSERT_TRUE(collection_backend_->GetAllSongs().first().is_compilation());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);

  controller.SaveCoverEmbeddedToCollectionSongs(songs.first(), AlbumCoverImageResult(QUrl(), QString(), QByteArray(), CreateImage(Qt::blue)));
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 2; }));
  EXPECT_TRUE(spy_embedded_cover_saved.at(0).at(1).toBool());
  EXPECT_TRUE(spy_embedded_cover_saved.at(1).at(1).toBool());
  for (const Song &song : std::as_const(songs)) {
    EXPECT_TRUE(HasEmbeddedCoverColor(song.url().toLocalFile(), Qt::blue)) << song.url().toLocalFile().toStdString();
  }

  // Removing the embedded cover removes it from the compilation songs too.
  controller.SaveCoverEmbeddedToCollectionSongs(songs.first(), AlbumCoverImageResult());
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 4; }));
  EXPECT_TRUE(spy_embedded_cover_saved.at(2).at(1).toBool());
  EXPECT_TRUE(spy_embedded_cover_saved.at(3).at(1).toBool());
  // The files are read to check that they have no embedded cover, a failed read or a different cover doesn't pass.
  for (const Song &song : std::as_const(songs)) {
    Song read_song(Song::Source::LocalFile);
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(song.url().toLocalFile(), read_song).success()) << song.url().toLocalFile().toStdString();
    EXPECT_FALSE(read_song.art_embedded()) << song.url().toLocalFile().toStdString();
  }

}

// Regression test: embedding a cover from a file, like a cover loaded from disk, stored the song as not having an embedded cover, since only the image data was checked.
TEST_F(AlbumCoverChoiceControllerTest, EmbeddingCoverFromFileSetsArtEmbedded) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  const QString cover_filename = temp_dir.filePath(u"cover.jpg"_s);
  ASSERT_TRUE(CreateImage(Qt::green).save(cover_filename, "JPG"));

  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
  ASSERT_TRUE(song.save_embedded_cover_supported());
  collection_backend_->AddDirectory(temp_dir.path());
  song.set_source(Song::Source::Collection);
  song.set_directory_id(1);
  song.set_artist(u"Artist"_s);
  song.set_album(u"Album"_s);
  song.set_art_embedded(false);
  collection_backend_->AddOrUpdateSongs(SongList() << song);
  ASSERT_EQ(collection_backend_->GetAllSongs().count(), 1);
  ASSERT_FALSE(collection_backend_->GetAllSongs().first().art_embedded());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

  controller.SaveCoverEmbeddedToSong(song, cover_filename, QByteArray());
  ASSERT_TRUE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::green); }));
  EXPECT_TRUE(WaitFor([this]() { return collection_backend_->GetAllSongs().first().art_embedded(); }));

}

// Regression test: when the cover was embedded in a song without an artist, the songs of the album were updated by album artist and album, which also updated the compilations with the same album name, although their files were not changed.
TEST_F(AlbumCoverChoiceControllerTest, EmbeddingCoverOnlyUpdatesSongsInTheFile) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
  ASSERT_TRUE(song.save_embedded_cover_supported());
  collection_backend_->AddDirectory(temp_dir.path());
  song.set_source(Song::Source::Collection);
  song.set_directory_id(1);
  song.set_artist(QString());
  song.set_albumartist(QString());
  song.set_album(u"Album"_s);
  song.set_compilation(false);
  song.set_art_embedded(false);

  // A compilation with the same album name, its file is not changed.
  Song compilation_song = song;
  compilation_song.set_title(u"Compilation title"_s);
  compilation_song.set_artist(u"Other artist"_s);
  compilation_song.set_compilation(true);
  compilation_song.set_art_unset(true);
  compilation_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"compilation.mp3"_s)));
  collection_backend_->AddOrUpdateSongs(SongList() << song << compilation_song);
  ASSERT_EQ(2, collection_backend_->GetAllSongs().count());
  ASSERT_EQ(1, collection_backend_->GetSongsByUrl(compilation_song.url()).count());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);

  const QByteArray blue_image_data = ImageUtils::SaveImageToJpegData(CreateImage(Qt::blue));
  ASSERT_FALSE(blue_image_data.isEmpty());
  controller.SaveCoverEmbeddedToSong(song, QString(), blue_image_data, u"image/jpeg"_s);
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 1; }));
  EXPECT_TRUE(spy_embedded_cover_saved.first().at(1).toBool());
  EXPECT_TRUE(HasEmbeddedCoverColor(filename, Qt::blue));
  ASSERT_TRUE(WaitFor([this, &song]() { return collection_backend_->GetSongsByUrl(song.url()).value(0).art_embedded(); }));

  // The collection is updated asynchronously, give it time to apply a wrong update.
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < 500) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }
  const Song stored_compilation_song = collection_backend_->GetSongsByUrl(compilation_song.url()).value(0);
  EXPECT_FALSE(stored_compilation_song.art_embedded());
  EXPECT_TRUE(stored_compilation_song.art_unset());

}

// Regression test: when saves to the same song overlapped, like when removing a cover right after setting it, the first save that finished removed both saves, so the result of the last save was ignored and the song was stored with the embedded cover of the first save.
TEST_F(AlbumCoverChoiceControllerTest, OverlappingSavesKeepResultOfLastSave) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
  ASSERT_TRUE(song.save_embedded_cover_supported());
  collection_backend_->AddDirectory(temp_dir.path());
  song.set_source(Song::Source::Collection);
  song.set_directory_id(1);
  song.set_artist(u"Artist"_s);
  song.set_album(u"Album"_s);
  song.set_art_embedded(false);
  collection_backend_->AddOrUpdateSongs(SongList() << song);
  ASSERT_EQ(collection_backend_->GetAllSongs().count(), 1);

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);

  // Set a cover and remove it again before the first save finished.
  const QByteArray blue_image_data = ImageUtils::SaveImageToJpegData(CreateImage(Qt::blue));
  ASSERT_FALSE(blue_image_data.isEmpty());
  controller.SaveCoverEmbeddedToSong(song, QString(), blue_image_data, u"image/jpeg"_s);
  controller.SaveCoverEmbeddedToSong(song, QString(), QByteArray());

  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 2; }));
  EXPECT_TRUE(spy_embedded_cover_saved.at(0).at(1).toBool());
  EXPECT_TRUE(spy_embedded_cover_saved.at(1).at(1).toBool());
  EXPECT_FALSE(HasEmbeddedCoverColor(filename, Qt::blue));

  // The collection is updated asynchronously, give it time to apply a wrong update.
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < 500) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }
  EXPECT_FALSE(collection_backend_->GetAllSongs().first().art_embedded());

}

// Regression test: when a save to a song succeeded while a newer save to the same song was pending, and the newer save failed, the result of the successful save was not stored, so the song was stored without the embedded cover it has.
TEST_F(AlbumCoverChoiceControllerTest, OverlappingSavesKeepLastSuccessfulResult) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
  ASSERT_TRUE(song.save_embedded_cover_supported());
  collection_backend_->AddDirectory(temp_dir.path());
  song.set_source(Song::Source::Collection);
  song.set_directory_id(1);
  song.set_artist(u"Artist"_s);
  song.set_album(u"Album"_s);
  song.set_art_embedded(false);
  collection_backend_->AddOrUpdateSongs(SongList() << song);
  ASSERT_EQ(collection_backend_->GetAllSongs().count(), 1);

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);

  // Set a cover, then set a cover from a file which does not exist before the first save finished, so the second save fails.
  const QByteArray blue_image_data = ImageUtils::SaveImageToJpegData(CreateImage(Qt::blue));
  ASSERT_FALSE(blue_image_data.isEmpty());
  controller.SaveCoverEmbeddedToSong(song, QString(), blue_image_data, u"image/jpeg"_s);
  controller.SaveCoverEmbeddedToSong(song, temp_dir.filePath(u"missing.jpg"_s), QByteArray());

  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 2; }));
  EXPECT_TRUE(spy_embedded_cover_saved.at(0).at(1).toBool());
  EXPECT_FALSE(spy_embedded_cover_saved.at(1).at(1).toBool());
  EXPECT_TRUE(HasEmbeddedCoverColor(filename, Qt::blue));
  EXPECT_TRUE(WaitFor([this]() { return collection_backend_->GetAllSongs().first().art_embedded(); }));

}

// Regression test: deleting and unsetting an embedded cover reloaded the current cover with the song copied before the cover was unset when the embedded cover was removed, so the cover was no longer unset and could be fetched again.
TEST_F(AlbumCoverChoiceControllerTest, DeletingEmbeddedCoverKeepsCurrentCoverUnset) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
  ASSERT_TRUE(song.save_embedded_cover_supported());
  song.set_artist(u"Artist"_s);
  song.set_album(u"Album"_s);

  SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader = make_shared<CurrentAlbumCoverLoader>(albumcover_loader_);
  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, current_albumcover_loader, make_shared<CoverProviders>(), make_shared<StreamingServices>());

  // The song is the current song, and the file has an embedded cover.
  current_albumcover_loader->LoadAlbumCover(song);
  const QByteArray blue_image_data = ImageUtils::SaveImageToJpegData(CreateImage(Qt::blue));
  ASSERT_FALSE(blue_image_data.isEmpty());
  controller.SaveCoverEmbeddedToCollectionSongs(song, QString(), blue_image_data, u"image/jpeg"_s);
  ASSERT_TRUE(WaitFor([&current_albumcover_loader]() { return current_albumcover_loader->last_song().art_embedded(); }));
  ASSERT_TRUE(HasEmbeddedCoverColor(filename, Qt::blue));
  song.set_art_embedded(true);

  // Delete and unset the cover, the embedded cover is removed after the cover is unset.
  QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);
  ASSERT_TRUE(controller.DeleteCover(song, true));
  EXPECT_TRUE(song.art_unset());
  EXPECT_TRUE(current_albumcover_loader->last_song().art_unset());
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 1; }));
  EXPECT_TRUE(spy_embedded_cover_saved.first().at(1).toBool());
  EXPECT_FALSE(HasEmbeddedCoverColor(filename, Qt::blue));

  EXPECT_TRUE(current_albumcover_loader->last_song().art_unset());
  EXPECT_FALSE(current_albumcover_loader->last_song().art_embedded());

}

// Regression test: deleting and unsetting the cover of an album, like from the album cover manager, did not reload the current cover when the current song was another song from the album.
TEST_F(AlbumCoverChoiceControllerTest, DeletingAlbumCoverUnsetsCurrentAlbumSong) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // The album songs are read from the collection in another thread, so use a database file, a memory database is empty in other threads.
  collection_backend_.reset();
  database_.reset();
  database_ = make_shared<Database>(task_manager_, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  collection_backend_ = make_shared<CollectionBackend>();
  collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend_->AddDirectory(temp_dir.path());

  SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader = make_shared<CurrentAlbumCoverLoader>(albumcover_loader_);
  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, current_albumcover_loader, make_shared<CoverProviders>(), make_shared<StreamingServices>());
  QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);

  // Two songs from the same album in the collection, with an embedded cover.
  const QByteArray blue_image_data = ImageUtils::SaveImageToJpegData(CreateImage(Qt::blue));
  ASSERT_FALSE(blue_image_data.isEmpty());
  SongList songs;
  for (const QString &name : {u"first.mp3"_s, u"second.mp3"_s}) {
    const QString filename = temp_dir.filePath(name);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
    Song song(Song::Source::LocalFile);
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
    ASSERT_TRUE(song.save_embedded_cover_supported());
    controller.SaveCoverEmbeddedToSong(song, QString(), blue_image_data, u"image/jpeg"_s);
    song.set_source(Song::Source::Collection);
    song.set_directory_id(1);
    song.set_artist(u"Artist"_s);
    song.set_album(u"Album"_s);
    song.set_art_embedded(true);
    songs << song;
  }
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 2; }));
  spy_embedded_cover_saved.clear();
  collection_backend_->AddOrUpdateSongs(songs);
  const SongList collection_songs = collection_backend_->GetAllSongs();
  ASSERT_EQ(2, collection_songs.count());

  // The second song is the current song, the cover is deleted for the album from the first song.
  Song current_song = collection_songs.value(1);
  ASSERT_TRUE(current_song.art_embedded());
  current_albumcover_loader->LoadAlbumCover(current_song);
  Song album_song = collection_songs.value(0);
  ASSERT_TRUE(controller.DeleteCover(album_song, true));

  EXPECT_TRUE(current_albumcover_loader->last_song() == current_song);
  EXPECT_TRUE(current_albumcover_loader->last_song().art_unset());
  EXPECT_FALSE(current_albumcover_loader->last_song().art_embedded());

  // The embedded covers of both songs are removed after the cover is unset, and the current cover stays unset.
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 2; }));
  EXPECT_TRUE(current_albumcover_loader->last_song().art_unset());
  EXPECT_FALSE(current_albumcover_loader->last_song().art_embedded());

  database_->Close();

}

// Regression test: after the disc number of the current song was edited, changing the cover of the new disc didn't change the current cover, and changing the cover of the old disc did.
TEST_F(AlbumCoverChoiceControllerTest, UnsettingCoverUsesEditedDiscOfCurrentSong) {

  SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader = make_shared<CurrentAlbumCoverLoader>(albumcover_loader_);
  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, current_albumcover_loader, make_shared<CoverProviders>(), make_shared<StreamingServices>());

  SongList songs;
  for (int disc = 1; disc <= 2; ++disc) {
    Song song(Song::Source::Collection);
    song.Init(u"Title %1"_s.arg(disc), u"Artist"_s, u"Album"_s, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(u"/music/%1.flac"_s.arg(disc)));
    song.set_disc(disc);
    songs << song;
  }

  // The current song is moved from the first to the second disc, the cover set for it before is kept.
  const QUrl art_manual = QUrl::fromLocalFile(u"/music/cover.jpg"_s);
  Song current_song = songs.at(0);
  current_song.set_url(QUrl::fromLocalFile(u"/music/current.flac"_s));
  Song current_song_with_art = current_song;
  current_song_with_art.set_art_manual(art_manual);
  current_albumcover_loader->LoadAlbumCover(current_song_with_art);
  current_song.set_disc(2);
  current_albumcover_loader->SongMetadataChanged(current_song);
  EXPECT_EQ(2, current_albumcover_loader->last_song().disc());
  EXPECT_EQ(art_manual, current_albumcover_loader->last_song().art_manual());

  Song first_disc_song = songs.at(0);
  controller.UnsetCover(first_disc_song);
  EXPECT_FALSE(current_albumcover_loader->last_song().art_unset());

  Song second_disc_song = songs.at(1);
  controller.UnsetCover(second_disc_song);
  EXPECT_TRUE(current_albumcover_loader->last_song().art_unset());

}

// Creates the directory of the file and saves an image to the file, returns false when it couldn't be saved.
bool SaveImageFile(const QString &filename) {

  if (!QDir().mkpath(QFileInfo(filename).path())) return false;
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);
  return image.save(filename, "JPG");

}

// Regression test: deleting the cover deleted the user's own image used as cover, like an image in the album directory or another directory, without asking.
// Only the cover files outside the album cover cache directory are listed for asking, the files in the cache are Strawberry's own copies.
TEST_F(AlbumCoverChoiceControllerTest, CoverFilesOutsideCacheSkipsCacheFiles) {

  // The cache is only redirected for the tests on Linux and BSD, keep the files out of the users own cache on Windows and macOS.
  QStandardPaths::setTestModeEnabled(true);

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString cache_dir = Song::ImageCacheDir(Song::Source::Collection);
  const QString album_cover = temp_dir.filePath(u"album/cover.jpg"_s);
  const QString cache_cover = cache_dir + u"/cache-cover-test.jpg"_s;
  // A directory starting with the name of the cache directory, and a path through the cache directory to a file outside of it.
  const QString similar_dir_cover = cache_dir + u"-other/cover-test.jpg"_s;
  const QString parent_dir_cover = QFileInfo(cache_dir).path() + u"/parent-cover-test.jpg"_s;
  const QString parent_dir_cover_through_cache = cache_dir + u"/../parent-cover-test.jpg"_s;
  for (const QString &filename : {album_cover, cache_cover, similar_dir_cover, parent_dir_cover}) {
    ASSERT_TRUE(SaveImageFile(filename)) << filename.toStdString();
  }

  Song song1(Song::Source::Collection);
  song1.set_art_automatic(QUrl::fromLocalFile(album_cover));
  song1.set_art_manual(QUrl::fromLocalFile(cache_cover));
  // The same cover as the first song is only listed once.
  Song song2(Song::Source::Collection);
  song2.set_art_manual(QUrl::fromLocalFile(album_cover));
  // A cover file which doesn't exist is not deleted.
  Song song3(Song::Source::Collection);
  song3.set_art_manual(QUrl::fromLocalFile(temp_dir.filePath(u"missing.jpg"_s)));
  Song song4(Song::Source::Collection);
  song4.set_art_automatic(QUrl::fromLocalFile(similar_dir_cover));
  song4.set_art_manual(QUrl::fromLocalFile(parent_dir_cover_through_cache));

  // A song from a source without a cache directory.
  Song song5(Song::Source::Device);
  ASSERT_FALSE(QFileInfo::exists(Song::ImageCacheDir(Song::Source::Device)));
  const QString device_cover = temp_dir.filePath(u"device/cover.jpg"_s);
  ASSERT_TRUE(SaveImageFile(device_cover));
  song5.set_art_manual(QUrl::fromLocalFile(device_cover));

  EXPECT_EQ(QStringList() << album_cover << similar_dir_cover << parent_dir_cover_through_cache << device_cover, AlbumCoverChoiceController::CoverFilesOutsideCache(SongList() << song1 << song2 << song3 << song4 << song5));

#ifndef Q_OS_WIN
  // A cache file through a symbolic link to the cache directory is in the cache.
  const QString cache_link = temp_dir.filePath(u"cache-link"_s);
  ASSERT_TRUE(QFile::link(cache_dir, cache_link));
  Song song6(Song::Source::Collection);
  song6.set_art_manual(QUrl::fromLocalFile(cache_link + u"/cache-cover-test.jpg"_s));
  EXPECT_TRUE(AlbumCoverChoiceController::CoverFilesOutsideCache(SongList() << song6).isEmpty());

  // Deleting a symbolic link deletes the link, so a link outside the cache to a cache file is outside the cache, and a link in the cache to a file outside of it is in the cache.
  const QString link_to_cache_cover = temp_dir.filePath(u"album/link-to-cache.jpg"_s);
  ASSERT_TRUE(QFile::link(cache_cover, link_to_cache_cover));
  const QString cache_link_to_album_cover = cache_dir + u"/link-to-album-cover-test.jpg"_s;
  ASSERT_TRUE(QFile::link(album_cover, cache_link_to_album_cover));
  Song song7(Song::Source::Collection);
  song7.set_art_automatic(QUrl::fromLocalFile(link_to_cache_cover));
  song7.set_art_manual(QUrl::fromLocalFile(cache_link_to_album_cover));
  EXPECT_EQ(QStringList() << link_to_cache_cover, AlbumCoverChoiceController::CoverFilesOutsideCache(SongList() << song7));
  QFile::remove(cache_link_to_album_cover);
#endif

#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
  // A cache file is in the cache when the path of the cache directory has a symbolic link, like a data directory which is a symbolic link.
  const QByteArray data_home = qgetenv("XDG_DATA_HOME");
  const QString data_home_link = temp_dir.filePath(u"data-home-link"_s);
  ASSERT_TRUE(QFile::link(QString::fromLocal8Bit(data_home), data_home_link));
  qputenv("XDG_DATA_HOME", data_home_link.toLocal8Bit());
  const bool cache_cover_outside_cache = AlbumCoverChoiceController::CoverFilesOutsideCache(SongList() << song1).contains(cache_cover);
  qputenv("XDG_DATA_HOME", data_home);
  EXPECT_FALSE(cache_cover_outside_cache);
#endif
  EXPECT_TRUE(AlbumCoverChoiceController::CoverFilesOutsideCache(SongList() << song3).isEmpty());

  for (const QString &filename : {cache_cover, similar_dir_cover, parent_dir_cover}) {
    QFile::remove(filename);
  }
  QDir().rmdir(QFileInfo(similar_dir_cover).path());

  QStandardPaths::setTestModeEnabled(false);

}

// Deleting a cover file outside the album cover cache directory asks first, a cover file in the cache is deleted without asking.
TEST_F(AlbumCoverChoiceControllerTest, ConfirmDeleteCoverAsksForFilesOutsideCache) {

  QStandardPaths::setTestModeEnabled(true);

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString album_cover = temp_dir.filePath(u"cover.jpg"_s);
  const QString cache_cover = Song::ImageCacheDir(Song::Source::Collection) + u"/cache-cover-test.jpg"_s;
  ASSERT_TRUE(SaveImageFile(album_cover));
  ASSERT_TRUE(SaveImageFile(cache_cover));

  Song album_song(Song::Source::Collection);
  album_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"song.flac"_s)));
  album_song.set_albumartist(u"Artist"_s);
  album_song.set_album(u"Album"_s);
  album_song.set_art_automatic(QUrl::fromLocalFile(album_cover));
  Song cache_song = album_song;
  cache_song.clear_art_automatic();
  cache_song.set_art_manual(QUrl::fromLocalFile(cache_cover));

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Cancel);
    EXPECT_FALSE(controller.ConfirmDeleteCover(SongList() << album_song << cache_song).has_value());
    EXPECT_EQ(1, answer.shown());
    EXPECT_EQ(QStringList() << album_cover, answer.files());
  }
  EXPECT_TRUE(QFile::exists(album_cover));

  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
    const std::optional<ConfirmedCoverFiles> confirmed_files = controller.ConfirmDeleteCover(SongList() << album_song);
    ASSERT_TRUE(confirmed_files.has_value());
    EXPECT_TRUE(confirmed_files->contains(album_cover));
    EXPECT_EQ(1, answer.shown());
  }

  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Cancel);
    const std::optional<ConfirmedCoverFiles> confirmed_files = controller.ConfirmDeleteCover(SongList() << cache_song);
    ASSERT_TRUE(confirmed_files.has_value());
    EXPECT_FALSE(confirmed_files->contains(cache_cover));
    EXPECT_EQ(0, answer.shown());
  }

  QFile::remove(cache_cover);

  QStandardPaths::setTestModeEnabled(false);

}

// Regression test: the cover could change while the user was asked, and then the new cover file was deleted, which the user wasn't asked about.
// The cover is only deleted when the user confirmed deleting the cover files outside the cache, the cover files in the cache are deleted without asking.
TEST_F(AlbumCoverChoiceControllerTest, DeleteCoverOnlyDeletesConfirmedFilesOutsideCache) {

  QStandardPaths::setTestModeEnabled(true);

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString album_cover = temp_dir.filePath(u"cover.jpg"_s);
  const QString cache_cover = Song::ImageCacheDir(Song::Source::Collection) + u"/cache-cover-test.jpg"_s;

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

  for (const bool confirmed : {false, true}) {
    ASSERT_TRUE(SaveImageFile(album_cover));
    ASSERT_TRUE(SaveImageFile(cache_cover));
    Song song(Song::Source::Collection);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"song.flac"_s)));
    song.set_albumartist(u"Artist"_s);
    song.set_album(u"Album"_s);
    song.set_art_automatic(QUrl::fromLocalFile(album_cover));
    song.set_art_manual(QUrl::fromLocalFile(cache_cover));
    // Without confirming, nothing of the cover is deleted, also not the cover file in the cache.
    EXPECT_EQ(confirmed, controller.DeleteCover(song, false, confirmed ? ConfirmedCoverFiles(QStringList() << album_cover) : ConfirmedCoverFiles()));
    EXPECT_EQ(!confirmed, QFile::exists(album_cover));
    EXPECT_EQ(!confirmed, QFile::exists(cache_cover));
    EXPECT_EQ(!confirmed, song.art_automatic().isValid());
    EXPECT_EQ(!confirmed, song.art_manual().isValid());
  }
  QFile::remove(cache_cover);

  database_->Close();

  QStandardPaths::setTestModeEnabled(false);

}

// The discs of an album can share a cover file, it's kept when the cover is deleted for one disc, and deleted when the covers of all the discs using it are deleted.
TEST_F(AlbumCoverChoiceControllerTest, DeleteCoverKeepsFileOfOtherDisc) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString album_cover = temp_dir.filePath(u"cover.jpg"_s);

  collection_backend_->AddDirectory(temp_dir.path());
  SongList songs;
  for (int disc = 1; disc <= 2; ++disc) {
    Song song(Song::Source::Collection);
    song.Init(u"Title %1"_s.arg(disc), u"Artist"_s, u"Album"_s, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"%1.flac"_s.arg(disc))));
    song.set_directory_id(1);
    song.set_disc(disc);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_art_manual(QUrl::fromLocalFile(album_cover));
    song.set_valid(true);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);
  songs = collection_backend_->GetAlbumSongs(u"Artist"_s, u"Album"_s);
  ASSERT_EQ(2, songs.count());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

  // The covers of both discs are deleted, either at once, or the other disc is already being deleted.
  for (const bool at_once : {true, false}) {
    ASSERT_TRUE(CreateImage(Qt::red).save(album_cover, "JPG"));
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
    const std::optional<ConfirmedCoverFiles> confirmed_files = at_once ? controller.ConfirmDeleteCover(songs) : controller.ConfirmDeleteCover(SongList() << songs.at(1), SongList() << songs.at(0));
    ASSERT_TRUE(confirmed_files.has_value());
    EXPECT_EQ(1, answer.shown());
    Song song = songs.at(1);
    EXPECT_TRUE(controller.DeleteCover(song, true, *confirmed_files));
    EXPECT_FALSE(QFile::exists(album_cover));
    QCoreApplication::processEvents();
    collection_backend_->UpdateManualAlbumArt(u"Artist"_s, u"Album"_s, 2, QUrl::fromLocalFile(album_cover));
  }

  // The user is not asked about the file, since it's not deleted.
  ASSERT_TRUE(CreateImage(Qt::red).save(album_cover, "JPG"));
  DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
  const std::optional<ConfirmedCoverFiles> confirmed_files = controller.ConfirmDeleteCover(SongList() << songs.at(0));
  ASSERT_TRUE(confirmed_files.has_value());
  EXPECT_EQ(0, answer.shown());
  Song song = songs.at(0);
  EXPECT_TRUE(controller.DeleteCover(song, true, *confirmed_files));
  QCoreApplication::processEvents();
  EXPECT_TRUE(QFile::exists(album_cover));
  EXPECT_TRUE(collection_backend_->GetSongById(songs.at(0).id()).art_unset());
  EXPECT_FALSE(collection_backend_->GetSongById(songs.at(1).id()).art_unset());
  EXPECT_EQ(QUrl::fromLocalFile(album_cover), collection_backend_->GetSongById(songs.at(1).id()).art_manual());

}

// Regression test: a cover could be saved to the same file while the user was asked, and then the new cover was deleted, which the user wasn't asked about.
// The content of the file is compared, a file with the same content and another modification time is the same cover.
TEST_F(AlbumCoverChoiceControllerTest, DeleteCoverKeepsFileChangedWhileAsking) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString album_cover = temp_dir.filePath(u"cover.jpg"_s);

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

  struct Change {
    const char *description;
    std::function<bool()> change;
    bool cover_changed;
  };
  const QList<Change> changes = {
    {"Another size", [&album_cover]() {
      QFile file(album_cover);
      return file.open(QIODevice::Append) && file.write("new") == 3;
    }, true},
    // Like on file systems where the modification time is only in seconds.
    {"The same size and modification time", [&album_cover]() {
      const QDateTime modified = QFileInfo(album_cover).lastModified();
      QFile file(album_cover);
      if (!file.open(QIODevice::ReadWrite) || !file.seek(file.size() / 2)) return false;
      const QByteArray byte = file.peek(1);
      if (byte.size() != 1) return false;
      // Flushed before setting the modification time, writing the data changes it.
      return file.write(QByteArray(1, static_cast<char>(byte.at(0) ^ 0x5A))) == 1 && file.flush() && file.setFileTime(modified, QFileDevice::FileModificationTime);
    }, true},
    {"The same content", [&album_cover]() {
      QFile file(album_cover);
      return file.open(QIODevice::ReadWrite) && file.setFileTime(file.fileTime(QFileDevice::FileModificationTime).addSecs(10), QFileDevice::FileModificationTime);
    }, false},
  };
  for (const Change &change : changes) {
    SCOPED_TRACE(change.description);
    ASSERT_TRUE(SaveImageFile(album_cover));
    Song song(Song::Source::Collection);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"song.flac"_s)));
    song.set_albumartist(u"Artist"_s);
    song.set_album(u"Album"_s);
    song.set_art_automatic(QUrl::fromLocalFile(album_cover));
    std::optional<ConfirmedCoverFiles> confirmed_files;
    {
      bool changed = false;
      DeleteConfirmationAnswer answer(QDialogButtonBox::Yes, [&change, &changed]() { changed = change.change(); });
      confirmed_files = controller.ConfirmDeleteCover(SongList() << song);
      ASSERT_EQ(1, answer.shown());
      ASSERT_TRUE(changed);
    }
    ASSERT_TRUE(confirmed_files.has_value());
    // The cover is kept when the file changed.
    EXPECT_EQ(!change.cover_changed, controller.DeleteCover(song, false, *confirmed_files));
    EXPECT_EQ(change.cover_changed, QFile::exists(album_cover));
    EXPECT_EQ(change.cover_changed, song.art_automatic().isValid());
  }

  database_->Close();

}

#ifndef Q_OS_WIN
// A cover file which can't be read can't be compared, so it's not handled as unchanged, and the cover is not deleted.
TEST_F(AlbumCoverChoiceControllerTest, DeleteCoverKeepsFileWhichCantBeRead) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString album_cover = temp_dir.filePath(u"cover.jpg"_s);
  ASSERT_TRUE(SaveImageFile(album_cover));
  ASSERT_TRUE(QFile::setPermissions(album_cover, QFileDevice::Permissions()));
  QFile file(album_cover);
  if (file.open(QIODevice::ReadOnly)) {
    GTEST_SKIP() << "The file can be read without permissions, like when running as root.";
  }

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

  Song song(Song::Source::Collection);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"song.flac"_s)));
  song.set_albumartist(u"Artist"_s);
  song.set_album(u"Album"_s);
  song.set_art_automatic(QUrl::fromLocalFile(album_cover));
  std::optional<ConfirmedCoverFiles> confirmed_files;
  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
    confirmed_files = controller.ConfirmDeleteCover(SongList() << song);
    ASSERT_EQ(1, answer.shown());
  }
  ASSERT_TRUE(confirmed_files.has_value());
  EXPECT_FALSE(controller.DeleteCover(song, false, *confirmed_files));
  EXPECT_TRUE(QFile::exists(album_cover));

  database_->Close();

}
#endif

// Songs can share a cover file, and the cover of each song can be confirmed separately, then the file is compared with the file confirmed for each of the songs.
TEST_F(AlbumCoverChoiceControllerTest, CanDeleteCoversComparesSharedFileForEachSong) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString album_cover = temp_dir.filePath(u"cover.jpg"_s);
  ASSERT_TRUE(SaveImageFile(album_cover));

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

  SongList songs;
  for (const QString &name : {u"song1.flac"_s, u"song2.flac"_s}) {
    Song song(Song::Source::Collection);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(name)));
    song.set_albumartist(u"Artist"_s);
    song.set_album(name);
    song.set_art_manual(QUrl::fromLocalFile(album_cover));
    songs << song;
  }

  const ConfirmedCoverFiles old_confirmed_files(QStringList() << album_cover);
  {
    QFile file(album_cover);
    ASSERT_TRUE(file.open(QIODevice::Append));
    ASSERT_EQ(3, file.write("new"));
  }
  const ConfirmedCoverFiles new_confirmed_files(QStringList() << album_cover);

  using SongConfirmedCoverFiles = std::pair<Song, ConfirmedCoverFiles>;
  EXPECT_TRUE(controller.CanDeleteCovers(QList<SongConfirmedCoverFiles>() << SongConfirmedCoverFiles(songs.value(0), new_confirmed_files) << SongConfirmedCoverFiles(songs.value(1), new_confirmed_files)));
  EXPECT_FALSE(controller.CanDeleteCovers(QList<SongConfirmedCoverFiles>() << SongConfirmedCoverFiles(songs.value(0), new_confirmed_files) << SongConfirmedCoverFiles(songs.value(1), old_confirmed_files)));
  EXPECT_FALSE(controller.CanDeleteCovers(QList<SongConfirmedCoverFiles>() << SongConfirmedCoverFiles(songs.value(0), old_confirmed_files) << SongConfirmedCoverFiles(songs.value(1), new_confirmed_files)));
  EXPECT_TRUE(QFile::exists(album_cover));

  database_->Close();

}

// Returns the contents of the file, or an empty byte array when it can't be read.
QByteArray ReadFile(const QString &filename) {
  QFile file(filename);
  if (!file.open(QIODevice::ReadOnly)) return QByteArray();
  return file.readAll();
}

// Answers the message boxes with the button while it exists, and counts them.
class MessageBoxAnswer {
 public:
  explicit MessageBoxAnswer(const QMessageBox::StandardButton button) : shown_(0) {
    timer_.setInterval(10);
    QObject::connect(&timer_, &QTimer::timeout, &timer_, [this, button]() {
      QMessageBox *message_box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
      if (!message_box || !message_box->button(button)) return;
      ++shown_;
      message_box->button(button)->click();
    });
    timer_.start();
  }

  int shown() const { return shown_; }

 private:
  QTimer timer_;
  int shown_;
};

// Returns a cover with the image and the JPEG data of it.
AlbumCoverImageResult JpegCoverResult(const QColor &color) {
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(color);
  QByteArray data;
  QBuffer buffer(&data);
  buffer.open(QIODevice::WriteOnly);
  image.save(&buffer, "JPG");
  return AlbumCoverImageResult(QUrl(), u"image/jpeg"_s, data, image);
}

// Returns the format of the image in the file, or an empty string when it's not an image.
QByteArray ImageFormat(const QString &filename) {
  return QImageReader(filename).format();
}

// Regression test: ".jpg" was added to a file name without an extension after the file dialog asked about overwriting the file, so an existing file with the extension was overwritten without asking.
TEST_F(AlbumCoverChoiceControllerTest, SaveCoverAsksBeforeOverwritingFileWithAddedExtension) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString existing_file = temp_dir.filePath(u"cover.jpg"_s);
  ASSERT_TRUE(SaveImageFile(existing_file));
  const QByteArray existing_data = ReadFile(existing_file);
  ASSERT_FALSE(existing_data.isEmpty());

  AlbumCoverChoiceController controller;
  const AlbumCoverImageResult result = JpegCoverResult(Qt::blue);

  {
    MessageBoxAnswer answer(QMessageBox::No);
    EXPECT_FALSE(controller.SaveCoverToChosenFile(temp_dir.filePath(u"cover"_s), result));
    EXPECT_EQ(1, answer.shown());
  }
  EXPECT_EQ(existing_data, ReadFile(existing_file));

  {
    MessageBoxAnswer answer(QMessageBox::Yes);
    EXPECT_TRUE(controller.SaveCoverToChosenFile(temp_dir.filePath(u"cover"_s), result));
    EXPECT_EQ(1, answer.shown());
  }
  EXPECT_EQ(result.image_data, ReadFile(existing_file));

  // Without an existing file, it's saved without asking.
  {
    MessageBoxAnswer answer(QMessageBox::No);
    EXPECT_TRUE(controller.SaveCoverToChosenFile(temp_dir.filePath(u"new-cover"_s), result));
    EXPECT_EQ(0, answer.shown());
  }
  EXPECT_EQ(result.image_data, ReadFile(temp_dir.filePath(u"new-cover.jpg"_s)));

}

// Regression test: the transparent parts of a cover saved as JPEG were black.
TEST_F(AlbumCoverChoiceControllerTest, SaveTransparentCoverAsJpegUsesWhiteBackground) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  QImage image(32, 32, QImage::Format_ARGB32);
  image.fill(Qt::transparent);

  AlbumCoverChoiceController controller;
  for (const QString &filename : {u"cover.jpg"_s, u"cover.jpeg"_s, u"cover.unsupported-format"_s}) {
    const QString chosen_file = temp_dir.filePath(filename);
    EXPECT_TRUE(controller.SaveCoverToChosenFile(chosen_file, AlbumCoverImageResult(image)));
    const QImage saved_image(chosen_file, "JPEG");
    ASSERT_EQ(image.size(), saved_image.size()) << filename.toStdString();
    EXPECT_GT(qGray(saved_image.pixel(16, 16)), 250) << filename.toStdString();
  }

  // PNG images can be transparent.
  const QString png_file = temp_dir.filePath(u"cover.png"_s);
  EXPECT_TRUE(controller.SaveCoverToChosenFile(png_file, AlbumCoverImageResult(image)));
  EXPECT_EQ(0, qAlpha(QImage(png_file).pixel(16, 16)));

}

// Regression test: the temporary JPEG files of the cover of the playing song, which are used by the desktop, were black where the cover is transparent.
TEST_F(AlbumCoverChoiceControllerTest, TransparentCoverOfPlayingSongHasWhiteBackgroundInTemporaryFiles) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString cover_filename = temp_dir.filePath(u"cover.png"_s);
  QImage image(200, 200, QImage::Format_ARGB32);
  image.fill(Qt::transparent);
  ASSERT_TRUE(image.save(cover_filename, "PNG"));

  Song song(Song::Source::Collection);
  song.set_valid(true);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"song.flac"_s)));
  song.set_art_manual(QUrl::fromLocalFile(cover_filename));

  CurrentAlbumCoverLoader current_albumcover_loader(albumcover_loader_);
  current_albumcover_loader.ReloadSettings();
  QUrl cover_url;
  QUrl thumbnail_url;
  QObject::connect(&current_albumcover_loader, &CurrentAlbumCoverLoader::AlbumCoverLoaded, &current_albumcover_loader, [&cover_url](const Song &loaded_song, const AlbumCoverLoaderResult &result) {
    Q_UNUSED(loaded_song)
    cover_url = result.temp_cover_url;
  });
  QObject::connect(&current_albumcover_loader, &CurrentAlbumCoverLoader::ThumbnailLoaded, &current_albumcover_loader, [&thumbnail_url](const Song &loaded_song, const QUrl &url, const QImage &thumbnail) {
    Q_UNUSED(loaded_song)
    Q_UNUSED(thumbnail)
    thumbnail_url = url;
  });
  current_albumcover_loader.LoadAlbumCover(song);
  ASSERT_TRUE(QTest::qWaitFor([&thumbnail_url]() { return !thumbnail_url.isEmpty(); }, 5000));

  const QImage cover(cover_url.toLocalFile(), "JPEG");
  ASSERT_EQ(QSize(200, 200), cover.size());
  EXPECT_GT(qGray(cover.pixel(100, 100)), 250);
  const QImage thumbnail(thumbnail_url.toLocalFile(), "JPEG");
  ASSERT_EQ(QSize(120, 120), thumbnail.size());
  EXPECT_GT(qGray(thumbnail.pixel(60, 60)), 250);

}

// Regression test: the extension of an image format which can't be written was replaced with ".jpg" after the file dialog asked about overwriting the file, so an existing JPEG file was overwritten without asking.
TEST_F(AlbumCoverChoiceControllerTest, SaveCoverKeepsChosenFileWithUnsupportedExtension) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString existing_file = temp_dir.filePath(u"cover.jpg"_s);
  ASSERT_TRUE(SaveImageFile(existing_file));
  const QByteArray existing_data = ReadFile(existing_file);

  AlbumCoverChoiceController controller;
  const AlbumCoverImageResult result = JpegCoverResult(Qt::blue);

  MessageBoxAnswer answer(QMessageBox::No);
  const QString chosen_file = temp_dir.filePath(u"cover.unsupported-format"_s);
  EXPECT_TRUE(controller.SaveCoverToChosenFile(chosen_file, result));
  EXPECT_EQ(0, answer.shown());
  EXPECT_EQ(existing_data, ReadFile(existing_file));
  // The cover is saved as JPEG to the chosen file.
  EXPECT_EQ(result.image_data, ReadFile(chosen_file));

}

// Regression test: no error was shown when saving a cover which isn't JPEG failed, and the cover was written directly to the file, so an existing cover was lost when it failed.
TEST_F(AlbumCoverChoiceControllerTest, FailedSaveShowsErrorAndKeepsExistingFile) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  AlbumCoverImageResult png_result(CreateImage(Qt::blue));
  {
    QBuffer buffer(&png_result.image_data);
    ASSERT_TRUE(buffer.open(QIODevice::WriteOnly));
    ASSERT_TRUE(png_result.image.save(&buffer, "PNG"));
  }
  png_result.mime_type = u"image/png"_s;

  AlbumCoverChoiceController controller;
  QSignalSpy spy_error(&controller, &AlbumCoverChoiceController::Error);

  // The covers can't be written, since a directory has the filename.
  const QList<AlbumCoverImageResult> results = QList<AlbumCoverImageResult>() << png_result << JpegCoverResult(Qt::blue) << AlbumCoverImageResult(CreateImage(Qt::blue));
  for (const AlbumCoverImageResult &result : results) {
    const QString cover_path = controller.SaveCoverToFileAutomatic(Song::Source::Collection, u"Artist"_s, u"Album"_s, 1, QString(), temp_dir.path(), result).toLocalFile();
    ASSERT_FALSE(cover_path.isEmpty());
    EXPECT_EQ("jpeg", QImageReader::imageFormat(cover_path));
    ASSERT_TRUE(QFile::remove(cover_path));
    ASSERT_TRUE(QDir().mkpath(cover_path));
    spy_error.clear();
    EXPECT_TRUE(controller.SaveCoverToFileAutomatic(Song::Source::Collection, u"Artist"_s, u"Album"_s, 1, QString(), temp_dir.path(), result).isEmpty());
    EXPECT_EQ(1, spy_error.count());
    ASSERT_TRUE(QDir().rmdir(cover_path));
  }

  // An image which can't be encoded keeps the existing file.
  const QString existing_file = temp_dir.filePath(u"cover.png"_s);
  ASSERT_TRUE(SaveImageFile(existing_file));
  const QByteArray existing_data = ReadFile(existing_file);
  spy_error.clear();
  EXPECT_FALSE(controller.SaveCoverToChosenFile(existing_file, AlbumCoverImageResult(QUrl(), QString(), "not an image")));
  EXPECT_EQ(1, spy_error.count());
  EXPECT_EQ(existing_data, ReadFile(existing_file));
  EXPECT_TRUE(controller.SaveCoverToChosenFile(existing_file, png_result));
  EXPECT_EQ("png", QImageReader::imageFormat(existing_file));

}

// Regression test: a cover which isn't JPEG was compared with the JPEG file it was saved to, so the same cover was saved again with another filename.
TEST_F(AlbumCoverChoiceControllerTest, SameImageIsOnlySavedOnceInAlbumDirectory) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Album));
    s.setValue(CoversSettings::kSaveFilename, static_cast<int>(CoverOptions::CoverFilename::Pattern));
    s.setValue(CoversSettings::kSaveOverwrite, false);
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  AlbumCoverChoiceController controller;
  const QUrl blue_url = controller.SaveCoverToFileAutomatic(Song::Source::Collection, u"Artist"_s, u"Album"_s, 1, QString(), temp_dir.path(), AlbumCoverImageResult(CreateImage(Qt::blue)));
  ASSERT_FALSE(blue_url.isEmpty());
  EXPECT_EQ(blue_url, controller.SaveCoverToFileAutomatic(Song::Source::Collection, u"Artist"_s, u"Album"_s, 2, QString(), temp_dir.path(), AlbumCoverImageResult(CreateImage(Qt::blue))));

  // Another cover doesn't overwrite it.
  const QUrl red_url = controller.SaveCoverToFileAutomatic(Song::Source::Collection, u"Artist"_s, u"Album"_s, 3, QString(), temp_dir.path(), AlbumCoverImageResult(CreateImage(Qt::red)));
  EXPECT_FALSE(red_url.isEmpty());
  EXPECT_NE(blue_url, red_url);

}

// The format is chosen by the last extension, a file name with more dots was taken as having an unsupported extension.
TEST_F(AlbumCoverChoiceControllerTest, SaveCoverUsesLastExtension) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  AlbumCoverChoiceController controller;
  const QString chosen_file = temp_dir.filePath(u"cover.v2.png"_s);
  EXPECT_TRUE(controller.SaveCoverToChosenFile(chosen_file, JpegCoverResult(Qt::blue)));
  EXPECT_EQ("png", ImageFormat(chosen_file));
  EXPECT_FALSE(QFile::exists(temp_dir.filePath(u"cover.v2.jpg"_s)));

}

// Regression test: the cover was passed by reference, so when the song changed while the file dialog was open, the cover of the new song was saved, and when playback was stopped, no cover was saved.
TEST_F(AlbumCoverChoiceControllerTest, SaveCoverKeepsCoverWhileFileDialogIsOpen) {

  // The native file dialog can't be accepted from here.
  const bool dont_use_native_dialogs = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
  QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
  const auto restore_attribute = qScopeGuard([dont_use_native_dialogs]() { QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, dont_use_native_dialogs); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 1'000'000'000LL);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"song.flac"_s)));

  const AlbumCoverImageResult first_cover = JpegCoverResult(Qt::red);
  const QList<AlbumCoverImageResult> next_covers = QList<AlbumCoverImageResult>() << JpegCoverResult(Qt::blue) << AlbumCoverImageResult();
  for (int i = 0; i < next_covers.count(); ++i) {
    AlbumCoverImageResult cover = first_cover;
    const QString filename = temp_dir.filePath(u"saved%1.jpg"_s.arg(i));

    // Replaces the cover while the file dialog is open, and then accepts the dialog.
    QTimer timer;
    timer.setInterval(10);
    QObject::connect(&timer, &QTimer::timeout, &timer, [&timer, &cover, &next_covers, &filename, i]() {
      QFileDialog *file_dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
      if (!file_dialog) return;
      // QFileDialog::selectFile() doesn't change the filename while its field has focus.
      QLineEdit *filename_edit = file_dialog->findChild<QLineEdit*>();
      if (!filename_edit) return;
      timer.stop();
      cover = next_covers.at(i);
      filename_edit->setText(filename);
      QMetaObject::invokeMethod(file_dialog, "accept");
    });
    timer.start();

    AlbumCoverChoiceController controller;
    controller.SaveCoverToFileManual(song, cover);
    EXPECT_EQ(first_cover.image_data, ReadFile(filename)) << i;
  }

}

// Regression test: the size of the cover in device pixels was compared with the size of the screen in logical pixels, so with a scaled display, covers which fit on the screen were enlarged.
TEST_F(AlbumCoverChoiceControllerTest, ShowCoverInDevicePixelsOnlyScalesDown) {

  AlbumCoverChoiceController controller;
  const qreal device_pixel_ratio = controller.devicePixelRatioF();
  const QSize screen_size = controller.screen()->availableGeometry().size();
  const int max_size = static_cast<int>(std::min(screen_size.width() * 0.95, screen_size.height() * 0.85) * device_pixel_ratio);

  for (const int size : {max_size / 4, max_size * 3 / 4, max_size, max_size * 3 / 2}) {
    QImage image(size, size, QImage::Format_RGB32);
    image.fill(Qt::red);
    controller.ShowCover(Song(), image);
    const QList<QDialog*> dialogs = controller.findChildren<QDialog*>();
    ASSERT_EQ(1, dialogs.count());
    QDialog *dialog = dialogs.first();
    const QLabel *label = dialog->findChild<QLabel*>();
    ASSERT_NE(nullptr, label);
    const QPixmap pixmap = label->pixmap();
    EXPECT_EQ(QSize(std::min(size, max_size), std::min(size, max_size)), pixmap.size()) << size;
    EXPECT_EQ(pixmap.size() / device_pixel_ratio, dialog->size()) << size;
    // The title has the size of the cover, also when it's scaled down.
    EXPECT_TRUE(dialog->windowTitle().contains(u"(%1x%1px)"_s.arg(size))) << dialog->windowTitle().toStdString();
    delete dialog;
  }

}

// Regression test: only the height of the cover was limited on a landscape screen, and only the width on a portrait screen, so the window of a wide or tall cover was larger than the screen.
TEST_F(AlbumCoverChoiceControllerTest, ShowWideOrTallCoverInDevicePixelsFitsOnScreen) {

  AlbumCoverChoiceController controller;
  const qreal device_pixel_ratio = controller.devicePixelRatioF();
  const QSize screen_size = controller.screen()->availableGeometry().size();
  const QSize device_screen_size = (QSizeF(screen_size) * device_pixel_ratio).toSize();

  const QList<QSize> sizes = QList<QSize>() << QSize(device_screen_size.width() * 3, device_screen_size.height() / 2)
                                            << QSize(device_screen_size.width() / 2, device_screen_size.height() * 3)
                                            << QSize(device_screen_size.width() * 3, device_screen_size.height() * 2)
                                            << QSize(device_screen_size.width() * 2, device_screen_size.height() * 3)
                                            << QSize(device_screen_size.width() / 2, device_screen_size.height() / 4);
  for (const QSize size : sizes) {
    SCOPED_TRACE(u"%1x%2"_s.arg(size.width()).arg(size.height()).toStdString());
    QImage image(size, QImage::Format_RGB32);
    image.fill(Qt::red);
    controller.ShowCover(Song(), image);
    const QList<QDialog*> dialogs = controller.findChildren<QDialog*>();
    ASSERT_EQ(1, dialogs.count());
    QDialog *dialog = dialogs.first();
    const QLabel *label = dialog->findChild<QLabel*>();
    ASSERT_NE(nullptr, label);
    const QSize shown_size = label->pixmap().size();
    EXPECT_LE(dialog->width(), screen_size.width());
    EXPECT_LE(dialog->height(), screen_size.height());
    // The aspect ratio is kept, the shortest side is rounded to whole pixels.
    if (size.width() > size.height()) {
      EXPECT_NEAR(static_cast<double>(shown_size.width()) * size.height() / size.width(), shown_size.height(), 1.0);
    }
    else {
      EXPECT_NEAR(static_cast<double>(shown_size.height()) * size.width() / size.height(), shown_size.width(), 1.0);
    }
    // The cover is only scaled down when it's too large, and not more than needed.
    if (size.width() < device_screen_size.width() && size.height() < device_screen_size.height()) {
      EXPECT_EQ(size, shown_size);
    }
    else {
      EXPECT_TRUE(dialog->width() > screen_size.width() * 0.9 || dialog->height() > screen_size.height() * 0.8);
    }
    delete dialog;
  }

}

// Regression test: only the extension of a file dropped on the cover was checked, so a file which isn't an image replaced the cover of the album.
TEST_F(AlbumCoverChoiceControllerTest, DroppedFileWhichIsNotAnImageKeepsCover) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QUrl cover_url = QUrl::fromLocalFile(temp_dir.filePath(u"cover.jpg"_s));
  ASSERT_TRUE(SaveImageFile(cover_url.toLocalFile()));
  const QString invalid_filename = temp_dir.filePath(u"invalid.jpg"_s);
  {
    QFile file(invalid_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_GT(file.write("<html>Not an image</html>"), 0);
  }
  const QString empty_filename = temp_dir.filePath(u"empty.png"_s);
  {
    QFile file(empty_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Dropped Invalid File"_s, u"Album"_s, 1'000'000'000LL);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"song.flac"_s)));
  song.set_filetype(Song::FileType::FLAC);
  song.set_art_manual(cover_url);
  song.set_directory_id(1);
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  song.set_valid(true);
  collection_backend_->AddDirectory(temp_dir.path());
  collection_backend_->AddOrUpdateSongs(SongList() << song);
  song = collection_backend_->GetSongByUrl(song.url());
  ASSERT_TRUE(song.is_valid());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  QSignalSpy spy_error(&controller, &AlbumCoverChoiceController::Error);

  for (const QString &filename : {invalid_filename, empty_filename, temp_dir.filePath(u"missing.jpg"_s)}) {
    SCOPED_TRACE(filename.toStdString());
    spy_error.clear();
    QMimeData mime_data;
    mime_data.setUrls(QList<QUrl>() << QUrl::fromLocalFile(filename));
    const QDropEvent drop_event(QPointF(), Qt::CopyAction, &mime_data, Qt::LeftButton, Qt::NoModifier);
    controller.SaveCover(song, &drop_event);
    QCoreApplication::processEvents();
    EXPECT_EQ(1, spy_error.count());
    EXPECT_EQ(cover_url, song.art_manual());
    EXPECT_EQ(cover_url, collection_backend_->GetSongByUrl(song.url()).art_manual());
  }

}

// Regression test: WebP covers could be loaded from disk, but not dropped on the cover.
// WebP needs an image format plugin, so it's only accepted when it can be read.
TEST_F(AlbumCoverChoiceControllerTest, DroppedCoverFileIsAccepted) {

  const bool webp_supported = QImageReader::supportedImageFormats().contains("webp");

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  const QList<std::pair<QString, bool>> files = QList<std::pair<QString, bool>>() << std::make_pair(u"cover.jpg"_s, true)
                                                                                  << std::make_pair(u"cover.webp"_s, webp_supported)
                                                                                  << std::make_pair(u"cover.WEBP"_s, webp_supported)
                                                                                  << std::make_pair(u"song.flac"_s, false);
  for (const std::pair<QString, bool> &file : files) {
    SCOPED_TRACE(file.first.toStdString());
    const QString filename = temp_dir.filePath(file.first);
    if (file.second) {
      ASSERT_TRUE(CreateImage(Qt::red).save(filename, file.first.endsWith(".jpg"_L1) ? "JPEG" : "WEBP"));
    }
    const QUrl url = QUrl::fromLocalFile(filename);
    QMimeData mime_data;
    mime_data.setUrls(QList<QUrl>() << url);
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    const QPointF position;
#else
    const QPoint position;
#endif
    const QDragEnterEvent drag_enter_event(position, Qt::CopyAction, &mime_data, Qt::LeftButton, Qt::NoModifier);
    EXPECT_EQ(file.second, AlbumCoverChoiceController::CanAcceptDrag(&drag_enter_event));

    SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader = make_shared<CurrentAlbumCoverLoader>(albumcover_loader_);
    AlbumCoverChoiceController controller;
    controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, current_albumcover_loader, make_shared<CoverProviders>(), make_shared<StreamingServices>());
    Song song(Song::Source::LocalFile);
    song.set_valid(true);
    song.set_url(QUrl::fromLocalFile(u"/music/song.flac"_s));
    const QDropEvent drop_event(QPointF(), Qt::CopyAction, &mime_data, Qt::LeftButton, Qt::NoModifier);
    controller.SaveCover(song, &drop_event);
    EXPECT_EQ(file.second ? url : QUrl(), song.art_manual());
  }

}

// Regression test: covers which aren't JPEG images were saved as JPEG with the default quality, which blurred text in strong colors.
TEST_F(AlbumCoverChoiceControllerTest, CoverIsSavedAsJpegWithHighQuality) {

  // Red lines on black.
  QImage image(64, 64, QImage::Format_RGB32);
  image.fill(Qt::black);
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); x += 4) {
      image.setPixel(x, y, qRgb(255, 0, 0));
    }
  }

  const QByteArray high_quality_data = ImageUtils::SaveImageToJpegData(image, ImageUtils::kCoverJpegQuality);
  ASSERT_FALSE(high_quality_data.isEmpty());
  ASSERT_FALSE(high_quality_data == ImageUtils::SaveImageToJpegData(image));

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

  // The cover is saved in the cache.
  const QString cover_filename = controller.SaveCoverToFileAutomatic(Song::Source::Collection, u"High Quality"_s, u"Album"_s, 1, QString(), QString(), AlbumCoverImageResult(image)).toLocalFile();
  ASSERT_FALSE(cover_filename.isEmpty());
  const QScopeGuard remove_cover([&cover_filename]() { QFile::remove(cover_filename); });
  QFile cover_file(cover_filename);
  ASSERT_TRUE(cover_file.open(QIODevice::ReadOnly));
  EXPECT_TRUE(cover_file.readAll() == high_quality_data);
  cover_file.close();

  // The cover is embedded.
  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
  controller.SaveCoverEmbeddedToCollectionSongs(song, AlbumCoverImageResult(image));
  QByteArray embedded_data;
  ASSERT_TRUE(WaitFor([this, &filename, &embedded_data]() { return tagger_client_->LoadCoverDataBlocking(filename, embedded_data).success() && !embedded_data.isEmpty(); }));
  EXPECT_TRUE(embedded_data == high_quality_data);

}

// Regression test: the cover of a compilation was searched for once for each artist, and saved to the same file as the cover of an album by that artist with the same name.
TEST_F(AlbumCoverChoiceControllerTest, CompilationSongsShareCover) {

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

  const auto create_song = [](const QString &artist, const QString &albumartist, const bool compilation) {
    Song song(Song::Source::Collection);
    song.Init(u"Title"_s, artist, u"Hits"_s, 1'000'000'000LL);
    song.set_albumartist(albumartist);
    song.set_compilation(compilation);
    song.set_url(QUrl::fromLocalFile(u"/music/"_s + artist + (compilation ? u"-compilation.flac"_s : u".flac"_s)));
    return song;
  };
  const Song first_song = create_song(u"First"_s, QString(), true);
  const Song second_song = create_song(u"Second"_s, QString(), true);
  const Song album_song = create_song(u"Second"_s, QString(), false);

  EXPECT_EQ(controller.CoverFilePath(first_song, QUrl()), controller.CoverFilePath(second_song, QUrl()));
  EXPECT_NE(controller.CoverFilePath(second_song, QUrl()), controller.CoverFilePath(album_song, QUrl()));
  // The album artist is still used when the compilation has one.
  EXPECT_EQ(controller.CoverFilePath(create_song(u"First"_s, u"Various Artists"_s, true), QUrl()), controller.CoverFilePath(create_song(u"Second"_s, u"Various Artists"_s, true), QUrl()));
  EXPECT_NE(controller.CoverFilePath(first_song, QUrl()), controller.CoverFilePath(create_song(u"First"_s, u"Various Artists"_s, true), QUrl()));

  const quint64 id = controller.SearchCoverAutomatically(first_song);
  EXPECT_EQ(id, controller.SearchCoverAutomatically(second_song));
  EXPECT_NE(id, controller.SearchCoverAutomatically(album_song));

  // Songs without an album are not part of a compilation, songs with the same title have their own covers.
  Song first_song_without_album = first_song;
  first_song_without_album.set_album(QString());
  Song second_song_without_album = second_song;
  second_song_without_album.set_album(QString());
  EXPECT_NE(controller.CoverFilePath(first_song_without_album, QUrl()), controller.CoverFilePath(second_song_without_album, QUrl()));
  EXPECT_NE(controller.SearchCoverAutomatically(first_song_without_album), controller.SearchCoverAutomatically(second_song_without_album));

}

// The album is detected as a compilation after scanning, the current song can already be playing then.
TEST_F(AlbumCoverChoiceControllerTest, UnsettingCoverUsesCompilationDetectedForCurrentSong) {

  SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader = make_shared<CurrentAlbumCoverLoader>(albumcover_loader_);
  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, current_albumcover_loader, make_shared<CoverProviders>(), make_shared<StreamingServices>());

  Song current_song(Song::Source::Collection);
  current_song.Init(u"Title"_s, u"First"_s, u"Hits"_s, 1'000'000'000LL);
  current_song.set_url(QUrl::fromLocalFile(u"/music/1.flac"_s));
  current_albumcover_loader->LoadAlbumCover(current_song);

  Song other_song = current_song;
  other_song.set_artist(u"Second"_s);
  other_song.set_url(QUrl::fromLocalFile(u"/music/2.flac"_s));
  other_song.set_compilation_detected(true);
  controller.UnsetCover(other_song);
  EXPECT_FALSE(current_albumcover_loader->last_song().art_unset());

  current_song.set_compilation_detected(true);
  current_albumcover_loader->SongMetadataChanged(current_song);
  controller.UnsetCover(other_song);
  EXPECT_TRUE(current_albumcover_loader->last_song().art_unset());

}

// Regression test: unsetting or clearing the cover of the playing song while a cover was embedded was undone when the file was saved.
TEST_F(AlbumCoverChoiceControllerTest, CoverRemovedWhileEmbeddingStaysRemoved) {

  enum class Action {
    Unset,
    Clear,
    EmbedTwiceAndUnset,
    UnsetAndEmbedAgain
  };

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());
  const QByteArray blue_image_data = ImageUtils::SaveImageToJpegData(CreateImage(Qt::blue));
  ASSERT_FALSE(blue_image_data.isEmpty());

  for (const Song::Source source : {Song::Source::Collection, Song::Source::LocalFile}) {
    for (const Action action : {Action::Unset, Action::Clear, Action::EmbedTwiceAndUnset, Action::UnsetAndEmbedAgain}) {
      const QString name = u"%1-%2"_s.arg(static_cast<int>(source)).arg(static_cast<int>(action));
      SCOPED_TRACE(name.toStdString());
      const QString filename = temp_dir.filePath(name + u".mp3"_s);
      ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
      ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
      Song song(Song::Source::LocalFile);
      ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
      song.set_artist(u"Artist"_s);
      song.set_album(u"Album "_s + name);
      song.set_art_embedded(false);
      if (source == Song::Source::Collection) {
        song.set_source(source);
        song.set_directory_id(1);
        collection_backend_->AddOrUpdateSongs(SongList() << song);
        song = collection_backend_->GetSongsByUrl(song.url()).value(0);
        ASSERT_TRUE(song.is_valid());
      }

      SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader = make_shared<CurrentAlbumCoverLoader>(albumcover_loader_);
      current_albumcover_loader->LoadAlbumCover(song);
      AlbumCoverChoiceController controller;
      controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, current_albumcover_loader, make_shared<CoverProviders>(), make_shared<StreamingServices>());
      QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);

      // The file is saved in another thread, and the result is received from the event loop, so the cover is removed before that.
      const int saves = action == Action::EmbedTwiceAndUnset || action == Action::UnsetAndEmbedAgain ? 2 : 1;
      controller.SaveCoverEmbeddedToSong(song, QString(), blue_image_data, u"image/jpeg"_s);
      if (action == Action::EmbedTwiceAndUnset) {
        controller.SaveCoverEmbeddedToSong(song, QString(), blue_image_data, u"image/jpeg"_s);
      }
      Song changed_song = song;
      if (action == Action::Clear) {
        controller.ClearCover(changed_song);
      }
      else {
        controller.UnsetCover(changed_song);
      }
      if (action == Action::UnsetAndEmbedAgain) {
        controller.SaveCoverEmbeddedToSong(song, QString(), blue_image_data, u"image/jpeg"_s);
      }
      ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved, saves]() { return spy_embedded_cover_saved.count() == saves; }));
      // The collection is updated from the event loop, in the order of the changes.
      QCoreApplication::processEvents();

      const bool embedded = action == Action::UnsetAndEmbedAgain;
      const bool unset = action == Action::Unset || action == Action::EmbedTwiceAndUnset;
      EXPECT_EQ(embedded, current_albumcover_loader->last_song().art_embedded());
      EXPECT_EQ(unset, current_albumcover_loader->last_song().art_unset());
      if (source == Song::Source::Collection) {
        const Song collection_song = collection_backend_->GetSongsByUrl(song.url()).value(0);
        EXPECT_EQ(embedded, collection_song.art_embedded());
        EXPECT_EQ(unset, collection_song.art_unset());
      }
    }
  }

}

// Regression test: when a new cover was embedded, the existing cover set by the user, or the cover file in the directory of the song, was still shown instead of the new cover.
TEST_F(AlbumCoverChoiceControllerTest, NewEmbeddedCoverIsShown) {

  enum class ExistingCover {
    Manual,
    ManualInCache,
    Automatic,
    ManualSavingFails
  };

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());
  const QByteArray blue_image_data = ImageUtils::SaveImageToJpegData(CreateImage(Qt::blue));
  ASSERT_FALSE(blue_image_data.isEmpty());
  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  const QString image_cache_dir = Song::ImageCacheDir(Song::Source::Collection);
  ASSERT_TRUE(QDir().mkpath(image_cache_dir));

  for (const ExistingCover existing_cover : {ExistingCover::Manual, ExistingCover::ManualInCache, ExistingCover::Automatic, ExistingCover::ManualSavingFails}) {
    SCOPED_TRACE(static_cast<int>(existing_cover));
    const QString name = u"existing%1"_s.arg(static_cast<int>(existing_cover));
    const QString filename = temp_dir.filePath(name + u".mp3"_s);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

    QString cover_filename = temp_dir.filePath(name + u".jpg"_s);
    if (existing_cover == ExistingCover::ManualInCache) {
      cover_filename = image_cache_dir + u'/' + QString::fromLatin1(CoverUtils::Sha1CoverHash(u"Artist"_s, name, -1).toHex()) + u".jpg"_s;
    }
    ASSERT_TRUE(CreateImage(Qt::red).save(cover_filename, "JPG"));
    const QScopeGuard remove_cover([&cover_filename]() { QFile::remove(cover_filename); });

    Song song(Song::Source::LocalFile);
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
    song.set_source(Song::Source::Collection);
    song.set_directory_id(1);
    song.set_artist(u"Artist"_s);
    song.set_albumartist(QString());
    song.set_album(name);
    song.set_disc(-1);
    song.set_art_embedded(false);
    if (existing_cover == ExistingCover::Automatic) {
      song.set_art_automatic(QUrl::fromLocalFile(cover_filename));
    }
    else {
      song.set_art_manual(QUrl::fromLocalFile(cover_filename));
    }
    collection_backend_->AddOrUpdateSongs(SongList() << song);
    song = collection_backend_->GetSongsByUrl(song.url()).value(0);
    ASSERT_TRUE(song.is_valid());

    SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader = make_shared<CurrentAlbumCoverLoader>(albumcover_loader);
    QColor shown_color;
    QObject::connect(&*current_albumcover_loader, &CurrentAlbumCoverLoader::AlbumCoverLoaded, &*current_albumcover_loader, [&shown_color](const Song &loaded_song, const AlbumCoverLoaderResult &result) {
      Q_UNUSED(loaded_song);
      if (!result.album_cover.image.isNull()) shown_color = result.album_cover.image.pixelColor(result.album_cover.image.rect().center());
    });
    const auto is_red = [&shown_color]() { return shown_color.isValid() && shown_color.red() > 200 && shown_color.blue() < 50; };
    const auto is_blue = [&shown_color]() { return shown_color.isValid() && shown_color.blue() > 200 && shown_color.red() < 50; };
    current_albumcover_loader->LoadAlbumCover(song);
    ASSERT_TRUE(WaitFor(is_red));

    AlbumCoverChoiceController controller;
    controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, current_albumcover_loader, make_shared<CoverProviders>(), make_shared<StreamingServices>());
    QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);
    if (existing_cover == ExistingCover::ManualSavingFails) {
      controller.SaveCoverEmbeddedToSong(song, temp_dir.filePath(u"missing.jpg"_s), QByteArray());
    }
    else {
      controller.SaveCoverEmbeddedToSong(song, QString(), blue_image_data, u"image/jpeg"_s);
    }
    ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 1; }));

    if (existing_cover == ExistingCover::ManualSavingFails) {
      EXPECT_FALSE(spy_embedded_cover_saved.first().at(1).toBool());
      EXPECT_EQ(song.art_manual(), current_albumcover_loader->last_song().art_manual());
      EXPECT_EQ(song.art_manual(), collection_backend_->GetSongsByUrl(song.url()).value(0).art_manual());
      continue;
    }

    // The cover of the current song is loaded again.
    EXPECT_TRUE(WaitFor(is_blue, 3000));

    // The song is played again, it's read from the collection.
    ASSERT_TRUE(WaitFor([this, &song]() { return collection_backend_->GetSongsByUrl(song.url()).value(0).art_embedded(); }));
    shown_color = QColor();
    current_albumcover_loader->LoadAlbumCover(collection_backend_->GetSongsByUrl(song.url()).value(0));
    ASSERT_TRUE(WaitFor([&shown_color]() { return shown_color.isValid(); }));
    EXPECT_TRUE(is_blue());
  }

}

// Regression test: a cover in the cache which was replaced by an embedded cover was not deleted with the embedded cover, so the replaced cover was used again.
// The cover in the cache is kept when it's still used by the album in another file type.
TEST_F(AlbumCoverChoiceControllerTest, DeletingEmbeddedCoverDeletesReplacedCover) {

  enum class Album {
    Artist,
    Compilation,
    CompilationWithoutAlbumArtistInFilename,
    CoverUsedByOtherFile
  };

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());
  const QString image_cache_dir = Song::ImageCacheDir(Song::Source::Collection);
  ASSERT_TRUE(QDir().mkpath(image_cache_dir));

  for (const Album album : {Album::Artist, Album::Compilation, Album::CompilationWithoutAlbumArtistInFilename, Album::CoverUsedByOtherFile}) {
    SCOPED_TRACE(static_cast<int>(album));
    const bool compilation = album == Album::Compilation || album == Album::CompilationWithoutAlbumArtistInFilename;
    const bool used_by_other_file = album == Album::CoverUsedByOtherFile;
    const QString name = u"replaced%1"_s.arg(static_cast<int>(album));
    const QString albumartist = compilation ? u"Various Artists"_s : QString();
    const QString cover_artist = album == Album::CompilationWithoutAlbumArtistInFilename ? QString() : compilation ? albumartist : u"Artist"_s;
    const QString cover_filename = image_cache_dir + u'/' + QString::fromLatin1(CoverUtils::Sha1CoverHash(cover_artist, name, -1).toHex()) + u".jpg"_s;
    ASSERT_TRUE(CreateImage(Qt::red).save(cover_filename, "JPG"));
    const QScopeGuard remove_cover([&cover_filename]() { QFile::remove(cover_filename); });

    SongList songs;
    for (const QString &extension : {u"mp3"_s, u"flac"_s}) {
      const QString filename = temp_dir.filePath(name + u'.' + extension);
      ASSERT_TRUE(QFile::copy(u":/audio/strawberry."_s + extension, filename));
      ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
      const bool embedded = songs.isEmpty() || !used_by_other_file;
      if (embedded) {
        ASSERT_TRUE(tagger_client_->SaveCoverBlocking(filename, SaveTagCoverData(ImageUtils::SaveImageToJpegData(CreateImage(Qt::blue)), u"image/jpeg"_s)).success());
      }
      Song song(Song::Source::LocalFile);
      ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
      song.set_source(Song::Source::Collection);
      song.set_directory_id(1);
      song.set_artist(u"Artist"_s);
      song.set_albumartist(albumartist);
      song.set_album(name);
      song.set_disc(-1);
      song.set_compilation(compilation);
      song.set_art_embedded(embedded);
      songs << song;
    }
    collection_backend_->AddOrUpdateSongs(songs);
    const QUrl url = songs.at(0).url();
    const QUrl other_url = songs.at(1).url();
    ASSERT_TRUE(collection_backend_->GetSongsByUrl(url).value(0).art_manual().isEmpty());

    AlbumCoverChoiceController controller;
    controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

    // The album is listed in the album cover manager without the artists for a compilation.
    Song album_song = collection_backend_->GetSongsByUrl(url).value(0);
    if (compilation) {
      album_song = Song(Song::Source::Collection);
      album_song.set_album(name);
      album_song.set_url(url);
      album_song.set_filetype(songs.at(0).filetype());
      album_song.set_art_embedded(true);
      album_song.set_valid(true);
    }
    ASSERT_TRUE(controller.DeleteCover(album_song, false, ConfirmedCoverFiles(), QList<QUrl>() << url));
    ASSERT_TRUE(WaitFor([this, &url]() { return !collection_backend_->GetSongsByUrl(url).value(0).art_embedded(); }));
    ASSERT_TRUE(WaitFor([this, &url]() { return !HasEmbeddedCoverColor(url.toLocalFile(), Qt::blue); }));

    EXPECT_EQ(used_by_other_file, QFile::exists(cover_filename));
    const Song other_song = collection_backend_->GetSongsByUrl(other_url).value(0);
    if (used_by_other_file) {
      EXPECT_EQ(QUrl::fromLocalFile(cover_filename), other_song.art_manual());
    }
    else {
      EXPECT_TRUE(collection_backend_->GetSongsByUrl(url).value(0).art_manual().isEmpty());
      EXPECT_TRUE(other_song.art_embedded());
    }
  }

}

// Regression test: the cover was also embedded in the songs of the disc where that isn't supported, saving it failed for copies in some file types, and the media file of a CUE sheet was changed once for each song.
// These songs get a cover file instead.
TEST_F(AlbumCoverChoiceControllerTest, EmbeddingCoverSavesCoverFileForUnsupportedSongs) {

  QStandardPaths::setTestModeEnabled(true);
  const QScopeGuard disable_test_mode([]() { QStandardPaths::setTestModeEnabled(false); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // The songs of the album are read in another thread, so the database is in a file, see EmbeddingCoverSavesToCompilationSongs.
  collection_backend_.reset();
  database_.reset();
  database_ = make_shared<Database>(task_manager_, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  const QScopeGuard close_database([this]() { database_->Close(); });
  collection_backend_ = make_shared<CollectionBackend>();
  collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend_->AddDirectory(temp_dir.path());

  const auto read_file = [&temp_dir](const QString &filename) {
    QFile file(temp_dir.filePath(filename));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
  };

  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir.filePath(u"song.flac"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.wv"_s, temp_dir.filePath(u"copy.wv"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir.filePath(u"image.flac"_s)));
  SongList songs;
  for (const QString &filename : {u"song.flac"_s, u"copy.wv"_s, u"image.flac"_s, u"image.flac"_s}) {
    const QString filepath = temp_dir.filePath(filename);
    ASSERT_TRUE(QFile::setPermissions(filepath, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
    Song song(Song::Source::LocalFile);
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filepath, song).success());
    song.set_source(Song::Source::Collection);
    song.set_directory_id(1);
    song.set_title(u"Title %1"_s.arg(songs.count()));
    song.set_artist(u"Artist"_s);
    song.set_albumartist(QString());
    song.set_album(u"Mixed Album"_s);
    song.set_disc(-1);
    song.set_art_embedded(false);
    if (filename == u"image.flac"_s) {
      song.set_cue_path(temp_dir.filePath(u"image.cue"_s));
      song.set_beginning_nanosec(songs.count() * 1000000LL);
      song.set_art_embedded(true);
    }
    songs << song;
  }
  ASSERT_TRUE(songs.at(0).save_embedded_cover_supported());
  ASSERT_FALSE(songs.at(1).save_embedded_cover_supported());
  collection_backend_->AddOrUpdateSongs(songs);
  ASSERT_EQ(4, collection_backend_->GetAllSongs().count());
  const QByteArray copy_data = read_file(u"copy.wv"_s);
  const QByteArray image_data = read_file(u"image.flac"_s);

  // Returns the cover file of the songs where embedding isn't supported, or an empty URL when it's not the same for all of them.
  const auto cover_file_of_unsupported_songs = [this]() {
    QUrl cover_url;
    const SongList collection_songs = collection_backend_->GetAllSongs();
    for (const Song &song : collection_songs) {
      if (song.save_embedded_cover_supported()) continue;
      if (song.art_embedded() || song.art_manual().isEmpty() || (!cover_url.isEmpty() && song.art_manual() != cover_url)) return QUrl();
      cover_url = song.art_manual();
    }
    return cover_url;
  };

  const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader = make_shared<CurrentAlbumCoverLoader>(albumcover_loader_);
  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, current_albumcover_loader, make_shared<CoverProviders>(), make_shared<StreamingServices>());
  controller.set_save_embedded_cover_override(true);
  QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);
  QSignalSpy spy_error(&controller, &AlbumCoverChoiceController::Error);

  // The next song can be started while the cover is saved.
  current_albumcover_loader->LoadAlbumCover(songs.at(1));

  controller.SaveCoverAutomatic(songs.first(), AlbumCoverImageResult(CreateImage(Qt::blue)));
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() > 0; }));
  ASSERT_TRUE(WaitFor([&cover_file_of_unsupported_songs]() { return !cover_file_of_unsupported_songs().isEmpty(); }));
  const QUrl cover_url = cover_file_of_unsupported_songs();
  const QScopeGuard remove_cover([&cover_url]() { QFile::remove(cover_url.toLocalFile()); });
  EXPECT_GT(QImage(cover_url.toLocalFile()).pixelColor(0, 0).blue(), 200);
  EXPECT_EQ(cover_url, current_albumcover_loader->last_song().art_manual());
  EXPECT_TRUE(HasEmbeddedCoverColor(songs.first().url().toLocalFile(), Qt::blue));
  ASSERT_TRUE(WaitFor([this, &songs]() { return collection_backend_->GetSongByUrl(songs.first().url()).art_embedded(); }));
  EXPECT_TRUE(collection_backend_->GetSongByUrl(songs.first().url()).art_manual().isEmpty());

  // A cover file chosen by the user is used directly.
  const QString chosen_filename = temp_dir.filePath(u"chosen.jpg"_s);
  ASSERT_TRUE(CreateImage(Qt::red).save(chosen_filename, "JPG"));
  controller.SaveCoverEmbeddedToCollectionSongs(songs.first(), chosen_filename);
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() > 1; }));
  const QUrl chosen_url = QUrl::fromLocalFile(chosen_filename);
  EXPECT_TRUE(WaitFor([&cover_file_of_unsupported_songs, &chosen_url]() { return cover_file_of_unsupported_songs() == chosen_url; }));
  EXPECT_TRUE(HasEmbeddedCoverColor(songs.first().url().toLocalFile(), Qt::red));

  // Removing the embedded cover doesn't change the other songs.
  controller.SaveCoverEmbeddedToCollectionSongs(songs.first(), AlbumCoverImageResult());
  ASSERT_TRUE(WaitFor([this, &songs]() { return !collection_backend_->GetSongByUrl(songs.first().url()).art_embedded(); }));
  EXPECT_EQ(chosen_url, cover_file_of_unsupported_songs());

  // Only the supported file was written, once each time.
  EXPECT_EQ(3, spy_embedded_cover_saved.count());
  EXPECT_EQ(0, spy_error.count());
  EXPECT_EQ(copy_data, read_file(u"copy.wv"_s));
  EXPECT_EQ(image_data, read_file(u"image.flac"_s));

}

// Regression test: the songs of each album were read in separate threads, which could finish in any order, so an older cover could be saved after a newer one.
// The covers are saved for different albums here, so the order can be seen from the songs.
TEST_F(AlbumCoverChoiceControllerTest, EmbeddedCoversAreSavedInOrder) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // The songs of the album are read in another thread, so the database is in a file, see EmbeddingCoverSavesToCompilationSongs.
  collection_backend_.reset();
  database_.reset();
  database_ = make_shared<Database>(task_manager_, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  const QScopeGuard close_database([this]() { database_->Close(); });
  collection_backend_ = make_shared<CollectionBackend>();
  collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend_->AddDirectory(temp_dir.path());

  constexpr int kAlbums = 8;
  SongList songs;
  QStringList filenames;
  for (int i = 0; i < kAlbums; ++i) {
    const QString filename = temp_dir.filePath(u"song%1.mp3"_s.arg(i));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
    Song song(Song::Source::LocalFile);
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
    song.set_source(Song::Source::Collection);
    song.set_directory_id(1);
    song.set_artist(u"Artist"_s);
    song.set_albumartist(QString());
    song.set_album(u"Album %1"_s.arg(i));
    songs << song;
    filenames << filename;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);

  const AlbumCoverImageResult result(QUrl(), u"image/jpeg"_s, ImageUtils::SaveImageToJpegData(CreateImage(Qt::blue)));
  constexpr int kRounds = 5;
  for (int round = 0; round < kRounds; ++round) {
    SCOPED_TRACE(round);
    spy_embedded_cover_saved.clear();
    {
      // All the reads are waiting for the database, like when the collection is being scanned.
      QMutexLocker l(database_->Mutex());
      for (const Song &song : std::as_const(songs)) {
        controller.SaveCoverEmbeddedToCollectionSongs(song, result);
      }
      QThread::msleep(20);
    }
    ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == kAlbums; }));

    QStringList saved_filenames;
    for (const QList<QVariant> &arguments : std::as_const(spy_embedded_cover_saved)) {
      EXPECT_TRUE(arguments.at(1).toBool());
      saved_filenames << arguments.at(0).value<Song>().url().toLocalFile();
    }
    EXPECT_EQ(filenames, saved_filenames);
  }

}

}  // namespace
