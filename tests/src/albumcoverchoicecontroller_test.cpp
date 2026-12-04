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

#include <memory>
#include <functional>
#include <optional>
#include <utility>

#include <QtGlobal>

#ifdef Q_OS_UNIX
#  include <unistd.h>
#endif

#include "gtest_include.h"

#include <QCoreApplication>
#include <QThread>
#include <QThreadPool>
#include <QSemaphore>
#include <QUuid>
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
#include <QAbstractButton>
#include <QBuffer>
#include <QImageReader>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/database.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "core/networkaccessmanager.h"
#include "tagger/taggerclient.h"
#include "tagger/taggerloadcoverimagereply.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/currentalbumcoverloader.h"
#include "covermanager/coverproviders.h"
#include "covermanager/albumcoverchoicecontroller.h"
#include "covermanager/albumcoverfetcher.h"
#include "covermanager/coversearchstatistics.h"
#include "core/settings.h"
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

// Blocks the tagger thread until it's released, also when the test returns early.
// The semaphore is shared with the tagger thread, so it's not deleted while the tagger thread waits for it.
class TaggerBlock {
 public:
  explicit TaggerBlock(TaggerClient *tagger_client) : semaphore_(make_shared<QSemaphore>()), released_(false) {
    QMetaObject::invokeMethod(tagger_client, [semaphore = semaphore_]() { semaphore->acquire(); }, Qt::QueuedConnection);
  }
  ~TaggerBlock() { Release(); }

  void Release() {
    if (released_) return;
    released_ = true;
    semaphore_->release();
  }

 private:
  Q_DISABLE_COPY_MOVE(TaggerBlock)

  SharedPtr<QSemaphore> semaphore_;
  bool released_;
};

// Waits until the tagger thread processed the requests queued before, without processing the events of this thread, so the replies of the requests are not handled yet.
bool WaitForTagger(TaggerClient *tagger_client) {
  SharedPtr<QSemaphore> semaphore = make_shared<QSemaphore>();
  QMetaObject::invokeMethod(tagger_client, [semaphore]() { semaphore->release(); }, Qt::QueuedConnection);
  return semaphore->tryAcquire(1, 30000);
}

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

  // Returns true when the image file is mostly the color.
  static bool HasImageColor(const QString &filename, const QColor &color) {
    const QImage image(filename);
    if (image.isNull()) return false;
    const QColor pixel = image.pixelColor(image.width() / 2, image.height() / 2);
    return qAbs(pixel.red() - color.red()) < 32 && qAbs(pixel.green() - color.green()) < 32 && qAbs(pixel.blue() - color.blue()) < 32;
  }

  // Starts the automatic cover search for the searched song, sets the cover of the song, and returns the cover files the late result of the search saved to the directory.
  // The cover is saved in the album directory with a filename pattern, without overwriting, so each saved cover is a new file.
  QStringList CoverFilesSavedAfterSettingCover(const Song &searched_song, Song song, const QString &directory) {
    {
      Settings s;
      s.beginGroup(CoversSettings::kSettingsGroup);
      s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Album));
      s.setValue(CoversSettings::kSaveFilename, static_cast<int>(CoverOptions::CoverFilename::Pattern));
      s.setValue(CoversSettings::kSaveOverwrite, false);
      s.endGroup();
    }
    const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });
    AlbumCoverChoiceController controller;
    controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
    AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
    if (!cover_fetcher) {
      ADD_FAILURE() << "No cover fetcher";
      return QStringList();
    }
    const quint64 id = controller.SearchCoverAutomatically(searched_song);
    controller.SaveArtManualToSong(&song, QUrl::fromLocalFile(QDir(directory).filePath(u"manual.png"_s)));
    Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());
    return QDir(directory).entryList(QStringList() << u"*.jpg"_s, QDir::Files);
  }

  // Uses a database in a file in the directory, the songs of an album are looked up in another thread, which has its own database connection, which doesn't share an in-memory database.
  // The collection directory is the directory.
  void UseDatabaseInDirectory(const QString &path) {
    // The in-memory database is deleted first, it reports all open connections when it's deleted.
    collection_backend_.reset();
    database_.reset();
    database_ = make_shared<Database>(task_manager_, nullptr, QDir(path).filePath(u"strawberry.db"_s));
    collection_backend_ = make_shared<CollectionBackend>();
    collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    collection_backend_->AddDirectory(path);
  }

  // Copies the MP3 file to the filename, and returns the collection song of the file with the title, artist and album, which is invalid when the file could not be copied or read.
  Song CollectionSongOfFile(const QString &filename, const QString &title, const QString &artist, const QString &album) const {
    if (!QFile::copy(u":/audio/strawberry.mp3"_s, filename) || !QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser)) return Song();
    Song song(Song::Source::LocalFile);
    if (!tagger_client_->ReadFileBlocking(filename, &song).success() || !song.save_embedded_cover_supported()) return Song();
    song.set_source(Song::Source::Collection);
    song.set_directory_id(1);
    song.set_title(title);
    song.set_artist(artist);
    song.set_album(album);
    song.set_art_embedded(false);
    return song;
  }

  // Returns the song of the file in the collection.
  Song CollectionSongByUrl(const QUrl &url) const {
    const SongList songs = collection_backend_->GetAllSongs();
    for (const Song &song : songs) {
      if (song.url() == url) return song;
    }
    return Song();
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
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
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

// Regression test: the result of an automatic cover search which finished after the cover was set replaced the cover, the search for another album still saves its cover.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultDoesNotReplaceCoverSetWhileSearching) {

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
  for (const QString &album : {u"Album A"_s, u"Album B"_s}) {
    ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(album)));
    Song song(Song::Source::Collection);
    song.Init(u"Title"_s, u"Artist"_s, album, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(album + u"/1.flac"_s)));
    song.set_valid(true);
    songs << song;
  }
  const QString manual_cover_filename = temp_dir.filePath(u"manual.png"_s);
  ASSERT_TRUE(CreateImage(Qt::blue).save(manual_cover_filename));

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);
  int searches_done = 0;
  QObject::connect(&controller, &AlbumCoverChoiceController::AutomaticCoverSearchDone, &controller, [&searches_done]() { ++searches_done; });

  const quint64 first_id = controller.SearchCoverAutomatically(songs.at(0));
  const quint64 second_id = controller.SearchCoverAutomatically(songs.at(1));
  ASSERT_NE(first_id, second_id);

  // The cover of the first album is set while the searches are running.
  Song song = songs.at(0);
  controller.SaveArtManualToSong(&song, QUrl::fromLocalFile(manual_cover_filename));

  for (const quint64 id : {first_id, second_id}) {
    Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());
  }

  EXPECT_TRUE(QDir(temp_dir.filePath(u"Album A"_s)).entryList(QStringList() << u"*.jpg"_s, QDir::Files).isEmpty());
  EXPECT_EQ(1, QDir(temp_dir.filePath(u"Album B"_s)).entryList(QStringList() << u"*.jpg"_s, QDir::Files).count());
  EXPECT_EQ(QUrl::fromLocalFile(manual_cover_filename), song.art_manual());
  // The search which is not used is still done, so the widgets waiting for it stop waiting.
  EXPECT_EQ(2, searches_done);

}

// Regression test: the result of an automatic cover search which finished after the cover was unset set a cover.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultDoesNotReplaceCoverUnsetWhileSearching) {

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
  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 1'000'000'000LL);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"1.flac"_s)));
  song.set_valid(true);

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  const quint64 id = controller.SearchCoverAutomatically(song);
  controller.UnsetAlbumCoverForSong(&song);
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  EXPECT_TRUE(QDir(temp_dir.path()).entryList(QStringList() << u"*.jpg"_s, QDir::Files).isEmpty());
  EXPECT_TRUE(song.art_unset());

}

// Regression test: the cover set in another controller, like the one of the album cover manager, didn't stop the automatic cover search of the main window, so its late result replaced the cover.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultDoesNotReplaceCoverSetInOtherController) {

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
  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 1'000'000'000LL);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"1.flac"_s)));
  song.set_valid(true);
  const QString manual_cover_filename = temp_dir.filePath(u"manual.png"_s);
  ASSERT_TRUE(CreateImage(Qt::blue).save(manual_cover_filename));

  AlbumCoverChoiceController searching_controller;
  searching_controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = searching_controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);
  AlbumCoverChoiceController other_controller;
  other_controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());

  const quint64 id = searching_controller.SearchCoverAutomatically(song);
  Song other_song = song;
  other_controller.SaveArtManualToSong(&other_song, QUrl::fromLocalFile(manual_cover_filename));
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  EXPECT_TRUE(QDir(temp_dir.path()).entryList(QStringList() << u"*.jpg"_s, QDir::Files).isEmpty());

}

// Regression test: the cover of songs without an album is saved for the artist, so the late result of the search for another title of the artist replaced the cover set for a song without an album.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultForOtherTitleWithoutAlbumDoesNotReplaceCover) {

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
    song.Init(u"Title %1"_s.arg(track), u"Artist"_s, QString(), 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"%1.flac"_s.arg(track))));
    song.set_valid(true);
    songs << song;
  }
  const QString manual_cover_filename = temp_dir.filePath(u"manual.png"_s);
  ASSERT_TRUE(CreateImage(Qt::blue).save(manual_cover_filename));

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  // The search for the second title is running when the cover of the first title is set.
  const quint64 id = controller.SearchCoverAutomatically(songs.at(1));
  Song song = songs.at(0);
  controller.SaveArtManualToSong(&song, QUrl::fromLocalFile(manual_cover_filename));
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  EXPECT_TRUE(QDir(temp_dir.path()).entryList(QStringList() << u"*.jpg"_s, QDir::Files).isEmpty());

}

// Regression test: embedding the cover in a file which is not in the collection stopped the shared automatic cover search for the album, so the other files of the album didn't get the cover, the embedded cover is only saved for the file.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultIsEmbeddedInOtherFilesWhenCoverOfFileIsEmbedded) {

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
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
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
  // The result is emitted before processing events, the search without providers finishes with no result then.
  controller.SaveCoverEmbeddedToCollectionSongs(songs.at(0), AlbumCoverImageResult(CreateImage(Qt::blue)));
  const QByteArray image_data = ImageUtils::SaveImageToJpegData(CreateImage(Qt::red));
  ASSERT_FALSE(image_data.isEmpty());
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(QUrl(), u"image/jpeg"_s, image_data), CoverSearchStatistics());

  // The second file gets the result, the first file keeps its cover.
  const QString first_filename = songs.at(0).url().toLocalFile();
  const QString second_filename = songs.at(1).url().toLocalFile();
  EXPECT_TRUE(WaitFor([this, &second_filename]() { return HasEmbeddedCoverColor(second_filename, Qt::red); }));
  EXPECT_TRUE(WaitFor([this, &first_filename]() { return HasEmbeddedCoverColor(first_filename, Qt::blue); }));

}

// Regression test: the cover of a file which is not in the collection is saved to the cache file for the artist and album, which the late result of the automatic cover search for another file of the album overwrote.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultDoesNotOverwriteCoverFileOfFile) {

  // The cache is only redirected by the test main on Linux and BSD.
  QStandardPaths::setTestModeEnabled(true);
  const auto restore_test_mode = qScopeGuard([]() { QStandardPaths::setTestModeEnabled(false); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  SongList songs;
  for (int track = 1; track <= 2; ++track) {
    Song song(Song::Source::LocalFile);
    song.Init(u"Title %1"_s.arg(track), u"Cover File Artist"_s, u"Cover File Album"_s, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"%1.flac"_s.arg(track))));
    song.set_valid(true);
    songs << song;
  }

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  const quint64 id = controller.SearchCoverAutomatically(songs.at(0));
  ASSERT_EQ(id, controller.SearchCoverAutomatically(songs.at(1)));

  // The cover dropped on the first file is saved to the cache file of the album.
  Song song = songs.at(0);
  const QUrl cover_url = controller.SaveCoverAutomatic(&song, AlbumCoverImageResult(CreateImage(Qt::blue)));
  ASSERT_TRUE(cover_url.isLocalFile());
  const QString cover_filename = cover_url.toLocalFile();
  const auto remove_cover = qScopeGuard([&cover_filename]() { QFile::remove(cover_filename); });

  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  const QImage image(cover_filename);
  ASSERT_FALSE(image.isNull());
  const QColor pixel = image.pixelColor(image.width() / 2, image.height() / 2);
  EXPECT_LT(pixel.red(), 32);
  EXPECT_GT(pixel.blue(), 200);

}

// Regression test: saving the result of an automatic cover search stopped the search for the album in another controller, so the songs of the album in another directory didn't get their cover file.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultDoesNotStopOtherAutomaticSearches) {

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
  for (int disc = 1; disc <= 2; ++disc) {
    const QString dir = temp_dir.filePath(u"CD%1"_s.arg(disc));
    ASSERT_TRUE(QDir().mkpath(dir));
    Song song(Song::Source::Collection);
    song.Init(u"Title %1"_s.arg(disc), u"Artist"_s, u"Album"_s, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(dir + u"/1.flac"_s));
    song.set_valid(true);
    songs << song;
  }

  AlbumCoverChoiceController first_controller;
  first_controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *first_cover_fetcher = first_controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, first_cover_fetcher);
  AlbumCoverChoiceController second_controller;
  second_controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *second_cover_fetcher = second_controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, second_cover_fetcher);

  const quint64 first_id = first_controller.SearchCoverAutomatically(songs.at(0));
  const quint64 second_id = second_controller.SearchCoverAutomatically(songs.at(1));
  Q_EMIT first_cover_fetcher->AlbumCoverFetched(first_id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());
  Q_EMIT second_cover_fetcher->AlbumCoverFetched(second_id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  for (int disc = 1; disc <= 2; ++disc) {
    EXPECT_EQ(1, QDir(temp_dir.filePath(u"CD%1"_s.arg(disc))).entryList(QStringList() << u"*.jpg"_s, QDir::Files).count()) << disc;
  }

}

// Regression test: the cover set for a compilation in the album cover manager, which has no album artist, didn't stop the automatic cover search for a song of the compilation, which has an artist, the collection saves the cover for all the songs of the compilation.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultDoesNotReplaceCoverSetForCompilation) {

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
  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Artist"_s, u"Compilation"_s, 1'000'000'000LL);
  song.set_compilation(true);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"1.flac"_s)));
  song.set_valid(true);
  ASSERT_TRUE(song.is_compilation());
  const QString manual_cover_filename = temp_dir.filePath(u"manual.png"_s);
  ASSERT_TRUE(CreateImage(Qt::blue).save(manual_cover_filename));

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  // The search is shared with a song of the album which is not a compilation, it's searched for first.
  Song other_song(Song::Source::Collection);
  other_song.Init(u"Other title"_s, u"Artist"_s, u"Compilation"_s, 1'000'000'000LL);
  other_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"2.flac"_s)));
  other_song.set_valid(true);
  const quint64 id = controller.SearchCoverAutomatically(other_song);
  ASSERT_EQ(id, controller.SearchCoverAutomatically(song));

  // The album cover manager sets the cover for the album without an album artist.
  Song album_song(Song::Source::Collection);
  album_song.set_album(u"Compilation"_s);
  album_song.set_url(song.url());
  album_song.set_valid(true);
  controller.SaveArtManualToSong(&album_song, QUrl::fromLocalFile(manual_cover_filename));
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  EXPECT_TRUE(QDir(temp_dir.path()).entryList(QStringList() << u"*.jpg"_s, QDir::Files).isEmpty());

}

// Regression test: the cover set for a song of a compilation with an album artist didn't stop the automatic cover search for a song of the album without an album artist, the collection saves the cover for the album without an album artist to all the songs of the compilations of the album.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultWithoutAlbumArtistDoesNotReplaceCoverSetForCompilation) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song searched_song(Song::Source::Collection);
  searched_song.Init(u"Title"_s, QString(), u"Compilation"_s, 1'000'000'000LL);
  searched_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"1.flac"_s)));
  searched_song.set_valid(true);
  ASSERT_TRUE(searched_song.effective_albumartist().isEmpty());
  Song song(Song::Source::Collection);
  song.Init(u"Other title"_s, u"Artist"_s, u"Compilation"_s, 1'000'000'000LL);
  song.set_compilation(true);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"2.flac"_s)));
  song.set_valid(true);

  EXPECT_TRUE(CoverFilesSavedAfterSettingCover(searched_song, song, temp_dir.path()).isEmpty());

}

// Regression test: the cover set for a compilation in the album cover manager, which has no album artist, didn't stop the automatic cover search for a song of the album which is not a compilation, the collection saves the cover for the album artist to the songs of the compilations with that album artist too.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultForAlbumArtistDoesNotReplaceCoverSetForCompilation) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song searched_song(Song::Source::Collection);
  searched_song.Init(u"Title"_s, u"Artist"_s, u"Compilation"_s, 1'000'000'000LL);
  searched_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"1.flac"_s)));
  searched_song.set_valid(true);
  ASSERT_FALSE(searched_song.is_compilation());
  Song album_song(Song::Source::Collection);
  album_song.set_album(u"Compilation"_s);
  album_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"2.flac"_s)));
  album_song.set_valid(true);

  EXPECT_TRUE(CoverFilesSavedAfterSettingCover(searched_song, album_song, temp_dir.path()).isEmpty());

}

// Regression test: the cache file of the cover is the same for artists and albums which only differ in case, the late result of the automatic cover search for the other album overwrote the cover set for the album.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultDoesNotOverwriteCacheFileOfAlbumWithOtherCase) {

  // The cache is only redirected by the test main on Linux and BSD.
  QStandardPaths::setTestModeEnabled(true);
  const auto restore_test_mode = qScopeGuard([]() { QStandardPaths::setTestModeEnabled(false); });
  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Cache));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song searched_song(Song::Source::Collection);
  searched_song.Init(u"Title"_s, u"case artist"_s, u"case album"_s, 1'000'000'000LL);
  searched_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"1.flac"_s)));
  searched_song.set_valid(true);
  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Case Artist"_s, u"Case Album"_s, 1'000'000'000LL);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"2.flac"_s)));
  song.set_valid(true);

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  const quint64 id = controller.SearchCoverAutomatically(searched_song);
  const QUrl cover_url = controller.SaveCoverAutomatic(&song, AlbumCoverImageResult(CreateImage(Qt::blue)));
  ASSERT_TRUE(cover_url.isLocalFile());
  const QString cover_filename = cover_url.toLocalFile();
  const auto remove_cover = qScopeGuard([&cover_filename]() { QFile::remove(cover_filename); });
  ASSERT_TRUE(cover_filename.startsWith(Song::ImageCacheDir(Song::Source::Collection))) << cover_filename.toStdString();

  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  EXPECT_TRUE(HasImageColor(cover_filename, Qt::blue));

}

// Regression test: the cover file in the album directory with a fixed filename is the same for the albums in the directory, the late result of the automatic cover search for the other album overwrote the cover set for the album when overwriting is enabled.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultDoesNotOverwriteCoverFileOfOtherAlbumInDirectory) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Album));
    s.setValue(CoversSettings::kSaveFilename, static_cast<int>(CoverOptions::CoverFilename::Pattern));
    s.setValue(CoversSettings::kSavePattern, u"cover"_s);
    s.setValue(CoversSettings::kSaveOverwrite, true);
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song searched_song(Song::Source::Collection);
  searched_song.Init(u"Title"_s, u"Artist"_s, u"Other album"_s, 1'000'000'000LL);
  searched_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"1.flac"_s)));
  searched_song.set_valid(true);
  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 1'000'000'000LL);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"2.flac"_s)));
  song.set_valid(true);

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  const quint64 id = controller.SearchCoverAutomatically(searched_song);
  const QUrl cover_url = controller.SaveCoverAutomatic(&song, AlbumCoverImageResult(CreateImage(Qt::blue)));
  ASSERT_EQ(QUrl::fromLocalFile(temp_dir.filePath(u"cover.jpg"_s)), cover_url);

  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  EXPECT_TRUE(HasImageColor(cover_url.toLocalFile(), Qt::blue));

}

// Regression test: embedding the cover in a file of the collection opened from the files view didn't stop the automatic cover search of the collection song, which embedded its late result in all the files of the album.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultForCollectionDoesNotReplaceCoverEmbeddedInFile) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // The songs of the album are read in another thread, which has its own database with the in-memory database, so the database is in a file.
  collection_backend_.reset();
  database_.reset();
  database_ = make_shared<Database>(task_manager_, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  const QScopeGuard close_database([this]() { database_->Close(); });
  collection_backend_ = make_shared<CollectionBackend>();
  collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend_->AddDirectory(temp_dir.path());

  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  Song file_song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &file_song).success());
  ASSERT_TRUE(file_song.save_embedded_cover_supported());
  file_song.set_artist(u"Artist"_s);
  file_song.set_album(u"Album"_s);
  Song collection_song = file_song;
  collection_song.set_source(Song::Source::Collection);
  collection_song.set_directory_id(1);
  collection_backend_->AddOrUpdateSongs(SongList() << collection_song);
  ASSERT_EQ(1, collection_backend_->GetAllSongs().count());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  // The player searches for the cover of the collection song, and the cover is embedded in the file opened from the files view.
  const quint64 id = controller.SearchCoverAutomatically(collection_song);
  controller.SaveCoverEmbeddedToCollectionSongs(file_song, AlbumCoverImageResult(CreateImage(Qt::blue)));
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  EXPECT_TRUE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::blue); }));
  // The late result is embedded after the cover when it's not stopped.
  EXPECT_FALSE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::red); }, 3000));

}

// Regression test: the result of the automatic cover search for the collection is embedded in the files of the album after looking up the songs of the album in another thread, the cover embedded in a file meanwhile didn't stop it.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultLookingUpCollectionSongsDoesNotReplaceCoverEmbeddedInFile) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // The songs of the album are read in another thread, which has its own database with the in-memory database, so the database is in a file.
  collection_backend_.reset();
  database_.reset();
  database_ = make_shared<Database>(task_manager_, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  const QScopeGuard close_database([this]() { database_->Close(); });
  collection_backend_ = make_shared<CollectionBackend>();
  collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend_->AddDirectory(temp_dir.path());

  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  Song file_song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &file_song).success());
  ASSERT_TRUE(file_song.save_embedded_cover_supported());
  file_song.set_artist(u"Artist"_s);
  file_song.set_album(u"Album"_s);
  Song collection_song = file_song;
  collection_song.set_source(Song::Source::Collection);
  collection_song.set_directory_id(1);
  collection_backend_->AddOrUpdateSongs(SongList() << collection_song);
  ASSERT_EQ(1, collection_backend_->GetAllSongs().count());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  // The result is saved before the cover is embedded in the file, the songs of the album are still looked up then.
  const quint64 id = controller.SearchCoverAutomatically(collection_song);
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());
  controller.SaveCoverEmbeddedToCollectionSongs(file_song, AlbumCoverImageResult(CreateImage(Qt::blue)));

  EXPECT_TRUE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::blue); }));
  // The late result is embedded after the cover when it's not stopped.
  EXPECT_FALSE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::red); }, 3000));

}

// Regression test: setting the cover file of another album as the cover of the album didn't stop the automatic cover search of the other album, which overwrote the file.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultDoesNotOverwriteCoverFileSetForOtherAlbum) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Album));
    s.setValue(CoversSettings::kSaveFilename, static_cast<int>(CoverOptions::CoverFilename::Pattern));
    s.setValue(CoversSettings::kSavePattern, u"cover"_s);
    s.setValue(CoversSettings::kSaveOverwrite, true);
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir(temp_dir.path()).mkpath(u"album"_s));
  ASSERT_TRUE(QDir(temp_dir.path()).mkpath(u"other-album"_s));
  const QString other_album_cover = temp_dir.filePath(u"other-album/cover.jpg"_s);
  ASSERT_TRUE(CreateImage(Qt::blue).save(other_album_cover, "JPG"));

  Song searched_song(Song::Source::Collection);
  searched_song.Init(u"Title"_s, u"Artist"_s, u"Other album"_s, 1'000'000'000LL);
  searched_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"other-album/1.flac"_s)));
  searched_song.set_valid(true);
  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 1'000'000'000LL);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"album/1.flac"_s)));
  song.set_valid(true);

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  const quint64 id = controller.SearchCoverAutomatically(searched_song);
  controller.SaveArtManualToSong(&song, QUrl::fromLocalFile(other_album_cover));
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  EXPECT_TRUE(HasImageColor(other_album_cover, Qt::blue));

}

#ifndef Q_OS_WIN
// Regression test: embedding the cover in a file didn't stop the automatic cover search for the file opened through a symbolic link, which embedded its late result in the same file.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultForLinkDoesNotReplaceCoverEmbeddedInFile) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  const QString link_filename = temp_dir.filePath(u"link.mp3"_s);
  ASSERT_TRUE(QFile::link(filename, link_filename));

  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
  ASSERT_TRUE(song.save_embedded_cover_supported());
  Song link_song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(link_filename, &link_song).success());
  ASSERT_NE(song.url(), link_song.url());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  const quint64 id = controller.SearchCoverAutomatically(link_song);
  controller.SaveCoverEmbeddedToCollectionSongs(song, AlbumCoverImageResult(CreateImage(Qt::blue)));
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  EXPECT_TRUE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::blue); }));
  // The late result is embedded after the cover when it's not stopped.
  EXPECT_FALSE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::red); }, 3000));

}
#endif

// Regression test: dropping an image file on a file which is not in the collection removed the other files of the album from the automatic cover search, since the cache file of the album was protected, which wasn't set as the cover.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultIsSavedForOtherFileWhenImageFileIsSetForFile) {

  // The cache is only redirected by the test main on Linux and BSD.
  QStandardPaths::setTestModeEnabled(true);
  const auto restore_test_mode = qScopeGuard([]() { QStandardPaths::setTestModeEnabled(false); });
  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Cache));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  // The album is unique, so the cache file is only used by this run of the test.
  const QString album = u"Image File Album "_s + QUuid::createUuid().toString(QUuid::WithoutBraces);
  SongList songs;
  for (int track = 1; track <= 2; ++track) {
    Song song(Song::Source::LocalFile);
    song.Init(u"Title %1"_s.arg(track), u"Image File Artist"_s, album, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"%1.flac"_s.arg(track))));
    song.set_valid(true);
    songs << song;
  }
  const QString image_filename = temp_dir.filePath(u"image.png"_s);
  ASSERT_TRUE(CreateImage(Qt::blue).save(image_filename));

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  const quint64 id = controller.SearchCoverAutomatically(songs.at(0));
  ASSERT_EQ(id, controller.SearchCoverAutomatically(songs.at(1)));
  Song song = songs.at(0);
  controller.SaveArtManualToSong(&song, QUrl::fromLocalFile(image_filename));

  const QString cache_filename = CoverUtils::CoverFilePath(CoverOptions(), Song::Source::LocalFile, songs.at(1).effective_albumartist(), songs.at(1).effective_album(), QString(), temp_dir.path(), QUrl(), u"jpg"_s);
  ASSERT_FALSE(QFile::exists(cache_filename));
  const auto remove_cover = qScopeGuard([&cache_filename]() { QFile::remove(cache_filename); });
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  // The second file gets the result, the image file set for the first file is unchanged.
  EXPECT_TRUE(HasImageColor(cache_filename, Qt::red));
  EXPECT_TRUE(HasImageColor(image_filename, Qt::blue));

}

// Regression test: the cache file of a Tidal album with an album ID depends on the URL of the result, the cache file set as the cover of another album was overwritten, since the file was predicted without the URL.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultDoesNotOverwriteCacheFileOfResultURLSetForOtherAlbum) {

  // The cache is only redirected by the test main on Linux and BSD.
  QStandardPaths::setTestModeEnabled(true);
  const auto restore_test_mode = qScopeGuard([]() { QStandardPaths::setTestModeEnabled(false); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song searched_song(Song::Source::Tidal);
  searched_song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 1'000'000'000LL);
  // The album ID is unique, so the cache file is only used by this run of the test.
  searched_song.set_album_id(QUuid::createUuid().toString(QUuid::WithoutBraces));
  searched_song.set_url(QUrl(u"tidal://track/1"_s));
  searched_song.set_valid(true);
  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Other artist"_s, u"Other album"_s, 1'000'000'000LL);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"1.flac"_s)));
  song.set_valid(true);

  // The cache file of the result, which the user set as the cover of the other album.
  const QUrl result_url(u"https://resources.tidal.com/images/cover/640x640.jpg"_s);
  const QString cache_filename = CoverUtils::CoverFilePath(CoverOptions(), Song::Source::Tidal, searched_song.effective_albumartist(), searched_song.effective_album(), searched_song.album_id(), QString(), result_url, u"jpg"_s);
  ASSERT_NE(cache_filename, CoverUtils::CoverFilePath(CoverOptions(), Song::Source::Tidal, searched_song.effective_albumartist(), searched_song.effective_album(), searched_song.album_id(), QString(), QUrl(), u"jpg"_s));
  ASSERT_FALSE(QFile::exists(cache_filename));
  const auto remove_cover = qScopeGuard([&cache_filename]() { QFile::remove(cache_filename); });
  ASSERT_TRUE(CreateImage(Qt::blue).save(cache_filename, "JPG"));

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  const quint64 id = controller.SearchCoverAutomatically(searched_song);
  controller.SaveArtManualToSong(&song, QUrl::fromLocalFile(cache_filename));
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(result_url, QString(), QByteArray(), CreateImage(Qt::red)), CoverSearchStatistics());

  EXPECT_TRUE(HasImageColor(cache_filename, Qt::blue));

}

// Regression test: the result of the automatic cover search was still saved as the embedded cover of the collection songs when the cover was unset after looking up the songs of the album, but before the cover was saved in the files, so the cover was not unset anymore.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultSavedInFileAfterCoverIsUnsetKeepsCoverUnset) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // The songs of the album are read in another thread, which has its own database with the in-memory database, so the database is in a file.
  collection_backend_.reset();
  database_.reset();
  database_ = make_shared<Database>(task_manager_, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  const QScopeGuard close_database([this]() { database_->Close(); });
  collection_backend_ = make_shared<CollectionBackend>();
  collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend_->AddDirectory(temp_dir.path());

  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  Song collection_song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &collection_song).success());
  ASSERT_TRUE(collection_song.save_embedded_cover_supported());
  collection_song.set_source(Song::Source::Collection);
  collection_song.set_directory_id(1);
  collection_song.set_artist(u"Artist"_s);
  collection_song.set_album(u"Album"_s);
  collection_song.set_art_embedded(false);
  collection_backend_->AddOrUpdateSongs(SongList() << collection_song);
  ASSERT_EQ(1, collection_backend_->GetAllSongs().count());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  // The tagger thread is blocked, so the result is saved in the file after the cover is unset.
  TaggerBlock tagger_block(&*tagger_client_);
  QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);

  const quint64 id = controller.SearchCoverAutomatically(collection_song);
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());
  // The songs of the album are looked up, and the result is queued to be saved in the file.
  QThreadPool::globalInstance()->waitForDone();
  WaitFor([]() { return false; }, 500);

  Song song = collection_song;
  controller.UnsetAlbumCoverForSong(&song);
  ASSERT_TRUE(WaitFor([this]() { return collection_backend_->GetAllSongs().value(0).art_unset(); }));

  tagger_block.Release();
  // The result was queued to be saved in the file before the cover was unset, it's not queued after the cover is unset, and it's not saved.
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 1; }));
  EXPECT_FALSE(spy_embedded_cover_saved.first().at(1).toBool());
  EXPECT_FALSE(HasEmbeddedCoverColor(filename, Qt::red));

  // Saving the result doesn't set the cover again.
  EXPECT_FALSE(WaitFor([this]() { return !collection_backend_->GetAllSongs().value(0).art_unset(); }, 2000));
  EXPECT_FALSE(collection_backend_->GetAllSongs().value(0).art_embedded());

}

// Regression test: the result of the automatic cover search being embedded in the collection songs of the album was not stopped by setting the cover of a file of the album after the cover settings were changed to save the cover to a file, since the settings were checked when stopping it.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultBeingEmbeddedIsStoppedAfterSettingsChanged) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // The songs of the album are read in another thread, which has its own database with the in-memory database, so the database is in a file.
  collection_backend_.reset();
  database_.reset();
  database_ = make_shared<Database>(task_manager_, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  const QScopeGuard close_database([this]() { database_->Close(); });
  collection_backend_ = make_shared<CollectionBackend>();
  collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend_->AddDirectory(temp_dir.path());

  SongList collection_songs;
  for (int track = 1; track <= 2; ++track) {
    const QString filename = temp_dir.filePath(u"%1.mp3"_s.arg(track));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
    Song collection_song(Song::Source::LocalFile);
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &collection_song).success());
    ASSERT_TRUE(collection_song.save_embedded_cover_supported());
    collection_song.set_source(Song::Source::Collection);
    collection_song.set_directory_id(1);
    collection_song.set_title(u"Title %1"_s.arg(track));
    collection_song.set_artist(u"Artist"_s);
    collection_song.set_album(u"Album"_s);
    collection_song.set_art_embedded(false);
    collection_songs << collection_song;
  }
  collection_backend_->AddOrUpdateSongs(collection_songs);
  ASSERT_EQ(2, collection_backend_->GetAllSongs().count());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  // The result is saved while the songs of the album are looked up, then the settings are changed, and the cover of the second file of the album, opened from the files view, is set.
  const quint64 id = controller.SearchCoverAutomatically(collection_songs.at(0));
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());
  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Cache));
    s.endGroup();
  }
  controller.ReloadSettings();
  const QString image_filename = temp_dir.filePath(u"image.png"_s);
  ASSERT_TRUE(CreateImage(Qt::blue).save(image_filename));
  Song file_song = collection_songs.at(1);
  file_song.set_source(Song::Source::LocalFile);
  controller.SaveArtManualToSong(&file_song, QUrl::fromLocalFile(image_filename));

  // The late result is embedded in the files when it's not stopped.
  QThreadPool::globalInstance()->waitForDone();
  for (const Song &collection_song : std::as_const(collection_songs)) {
    const QString filename = collection_song.url().toLocalFile();
    EXPECT_FALSE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::red); }, 1500)) << filename.toStdString();
  }

}

// Regression test: the result of an earlier automatic cover search saved in the file was applied when a later result was saved in the file after the cover was unset, so the cover was not unset anymore.
TEST_F(AlbumCoverChoiceControllerTest, EarlierAutomaticSearchResultIsNotAppliedAfterCoverIsUnset) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // The songs of the album are read in another thread, which has its own database with the in-memory database, so the database is in a file.
  collection_backend_.reset();
  database_.reset();
  database_ = make_shared<Database>(task_manager_, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  const QScopeGuard close_database([this]() { database_->Close(); });
  collection_backend_ = make_shared<CollectionBackend>();
  collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend_->AddDirectory(temp_dir.path());

  SongList collection_songs;
  for (int track = 1; track <= 1; ++track) {
    const QString filename = temp_dir.filePath(u"%1.mp3"_s.arg(track));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
    Song collection_song(Song::Source::LocalFile);
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &collection_song).success());
    ASSERT_TRUE(collection_song.save_embedded_cover_supported());
    collection_song.set_source(Song::Source::Collection);
    collection_song.set_directory_id(1);
    collection_song.set_title(u"Title %1"_s.arg(track));
    collection_song.set_artist(u"Artist"_s);
    collection_song.set_album(u"Album"_s);
    collection_song.set_art_embedded(false);
    collection_songs << collection_song;
  }
  collection_backend_->AddOrUpdateSongs(collection_songs);
  ASSERT_EQ(1, collection_backend_->GetAllSongs().count());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  const Song &collection_song = collection_songs.at(0);
  const QString filename = collection_song.url().toLocalFile();

  // The tagger thread is blocked until both results are queued to be saved in the file, each result is queued after the songs of the album are looked up.
  TaggerBlock tagger_block(&*tagger_client_);
  const quint64 first_id = controller.SearchCoverAutomatically(collection_song);
  Q_EMIT cover_fetcher->AlbumCoverFetched(first_id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());
  QThreadPool::globalInstance()->waitForDone();
  WaitFor([]() { return false; }, 500);
  const quint64 second_id = controller.SearchCoverAutomatically(collection_song);
  ASSERT_NE(first_id, second_id);
  Q_EMIT cover_fetcher->AlbumCoverFetched(second_id, AlbumCoverImageResult(CreateImage(Qt::green)), CoverSearchStatistics());
  QThreadPool::globalInstance()->waitForDone();
  WaitFor([]() { return false; }, 500);

  // The cover is unset when the first result was saved in the file, it's not applied yet then, since the second result is still being saved.
  int saved = 0;
  QObject::connect(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved, &controller, [this, &controller, &collection_song, &saved](const Song &saved_song, const bool success) {
    Q_UNUSED(saved_song);
    Q_UNUSED(success);
    if (++saved != 1) return;
    EXPECT_FALSE(collection_backend_->GetAllSongs().value(0).art_embedded());
    Song song = collection_song;
    controller.UnsetAlbumCoverForSong(&song);
  });
  // Both results are saved in the file before the replies are handled, so the second result is stopped after it was saved.
  tagger_block.Release();
  ASSERT_TRUE(WaitForTagger(&*tagger_client_));
  ASSERT_TRUE(WaitFor([&saved]() { return saved == 2; }));
  ASSERT_TRUE(HasEmbeddedCoverColor(filename, Qt::green));
  ASSERT_TRUE(WaitFor([this]() { return collection_backend_->GetAllSongs().value(0).art_unset(); }));

  // Saving the results doesn't set the cover again.
  EXPECT_FALSE(WaitFor([this]() { return !collection_backend_->GetAllSongs().value(0).art_unset(); }, 2000));
  EXPECT_FALSE(collection_backend_->GetAllSongs().value(0).art_embedded());

}

// Regression test: setting the cover while the result of the automatic cover search was queued to be embedded in the file only stopped updating whether the song has an embedded cover, the result was still saved in the file, which is used when the file is read again.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultQueuedForFileIsNotSavedAfterCoverIsSet) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
  ASSERT_TRUE(song.save_embedded_cover_supported());
  const QString image_filename = temp_dir.filePath(u"image.png"_s);
  ASSERT_TRUE(CreateImage(Qt::blue).save(image_filename));

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);
  QSignalSpy spy_error(&controller, &AlbumCoverChoiceController::Error);
  QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);

  // The tagger thread is blocked, so the result is still queued to be saved in the file when the cover is set.
  TaggerBlock tagger_block(&*tagger_client_);

  const quint64 id = controller.SearchCoverAutomatically(song);
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());
  Song manual_song = song;
  controller.SaveArtManualToSong(&manual_song, QUrl::fromLocalFile(image_filename));

  tagger_block.Release();
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 1; }));
  EXPECT_FALSE(spy_embedded_cover_saved.first().at(1).toBool());
  EXPECT_FALSE(HasEmbeddedCoverColor(filename, Qt::red));
  Song read_song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &read_song).success());
  EXPECT_FALSE(read_song.art_embedded());
  // Not saving the stopped result is not an error.
  WaitFor([]() { return false; }, 200);
  EXPECT_EQ(0, spy_error.count());

}

#ifdef Q_OS_UNIX
// Regression test: embedding the cover in a file didn't stop the automatic cover search for the file opened through a hard link, which embedded its late result in the same file.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultForHardLinkDoesNotReplaceCoverEmbeddedInFile) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  const QString link_filename = temp_dir.filePath(u"link.mp3"_s);
  ASSERT_EQ(0, ::link(QFile::encodeName(filename).constData(), QFile::encodeName(link_filename).constData()));

  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
  ASSERT_TRUE(song.save_embedded_cover_supported());
  Song link_song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(link_filename, &link_song).success());
  ASSERT_NE(QFileInfo(filename).canonicalFilePath(), QFileInfo(link_filename).canonicalFilePath());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  const quint64 id = controller.SearchCoverAutomatically(link_song);
  controller.SaveCoverEmbeddedToCollectionSongs(song, AlbumCoverImageResult(CreateImage(Qt::blue)));
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  EXPECT_TRUE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::blue); }));
  // The late result is embedded after the cover when it's not stopped.
  EXPECT_FALSE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::red); }, 3000));

}
#endif

// Regression test: the result of the automatic cover search for the collection was embedded in all the files of the album when the settings were changed to embed the cover while searching, so a cover embedded in another file of the album, which didn't stop the search when the result was saved to a cover file, was replaced.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultIsSavedLikeWhenSearchStarted) {

  // The cover file is saved in the image cache, which is only redirected by the test main on Linux and BSD.
  QStandardPaths::setTestModeEnabled(true);
  const auto restore_test_mode = qScopeGuard([]() { QStandardPaths::setTestModeEnabled(false); });
  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Cache));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  UseDatabaseInDirectory(temp_dir.path());
  const QScopeGuard close_database([this]() { database_->Close(); });

  // The album is unique, so the cache file is only used by this run of the test.
  const QString album = u"Album "_s + QUuid::createUuid().toString(QUuid::WithoutBraces);
  const Song first_song = CollectionSongOfFile(temp_dir.filePath(u"1.mp3"_s), u"Title 1"_s, u"Artist"_s, album);
  const Song second_song = CollectionSongOfFile(temp_dir.filePath(u"2.mp3"_s), u"Title 2"_s, u"Artist"_s, album);
  ASSERT_TRUE(first_song.is_valid() && second_song.is_valid());
  collection_backend_->AddOrUpdateSongs(SongList() << first_song << second_song);
  const QString cache_filename = CoverUtils::CoverFilePath(CoverOptions(), Song::Source::Collection, first_song.effective_albumartist(), first_song.effective_album(), QString(), QString(), QUrl(), u"jpg"_s);
  ASSERT_FALSE(QFile::exists(cache_filename));
  const auto remove_cover = qScopeGuard([&cache_filename]() { QFile::remove(cache_filename); });

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  // The search saves the result to a cover file, so embedding the cover in the second file, opened from the files view, doesn't stop it.
  const quint64 id = controller.SearchCoverAutomatically(first_song);
  Song file_song = second_song;
  file_song.set_source(Song::Source::LocalFile);
  controller.SaveCoverEmbeddedToCollectionSongs(file_song, AlbumCoverImageResult(CreateImage(Qt::blue)));
  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  controller.ReloadSettings();
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());

  const QString second_filename = second_song.url().toLocalFile();
  EXPECT_TRUE(WaitFor([this, &second_filename]() { return HasEmbeddedCoverColor(second_filename, Qt::blue); }));
  // The result is embedded in the files of the album when it's saved like the settings when it's found.
  EXPECT_FALSE(WaitFor([this, &second_filename]() { return HasEmbeddedCoverColor(second_filename, Qt::red); }, 1500));
  EXPECT_TRUE(HasImageColor(cache_filename, Qt::red));

}

// Regression test: the result of the automatic cover search for a collection song without an album is embedded in the songs of the album with the title of the song, embedding the cover in one of those files while the songs were looked up didn't stop it, since the song without an album was compared.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultForSongWithoutAlbumIsStoppedForAlbumOfTitle) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  UseDatabaseInDirectory(temp_dir.path());
  const QScopeGuard close_database([this]() { database_->Close(); });

  // The song without an album, which has the title of the album of the other song, which is looked up.
  const Song album_song = CollectionSongOfFile(temp_dir.filePath(u"album.mp3"_s), u"Title"_s, u"Artist"_s, u"Live"_s);
  ASSERT_TRUE(album_song.is_valid());
  collection_backend_->AddOrUpdateSongs(SongList() << album_song);
  Song searched_song = album_song;
  searched_song.set_title(u"Live"_s);
  searched_song.set_album(QString());
  searched_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"live.mp3"_s)));
  ASSERT_EQ(u"Live"_s, searched_song.effective_album());

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  // The result is saved before the cover is embedded in the file of the album, the songs of the album are still looked up then.
  const quint64 id = controller.SearchCoverAutomatically(searched_song);
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());
  Song file_song = album_song;
  file_song.set_source(Song::Source::LocalFile);
  controller.SaveCoverEmbeddedToCollectionSongs(file_song, AlbumCoverImageResult(CreateImage(Qt::blue)));

  const QString filename = album_song.url().toLocalFile();
  EXPECT_TRUE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::blue); }));
  // The late result is embedded after the cover when it's not stopped.
  EXPECT_FALSE(WaitFor([this, &filename]() { return HasEmbeddedCoverColor(filename, Qt::red); }, 3000));

}

// Regression test: the result of the automatic cover search embedded in the files of the album was stopped for all the files when the cover of one of the files was set after the result was saved in the files, so the other files were not updated to have an embedded cover.
TEST_F(AlbumCoverChoiceControllerTest, AutomaticSearchResultSavedInOtherFileIsAppliedAfterCoverOfFileIsSet) {

  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Embedded));
    s.endGroup();
  }
  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  UseDatabaseInDirectory(temp_dir.path());
  const QScopeGuard close_database([this]() { database_->Close(); });

  const Song first_song = CollectionSongOfFile(temp_dir.filePath(u"1.mp3"_s), u"Title 1"_s, u"Artist"_s, u"Album"_s);
  const Song second_song = CollectionSongOfFile(temp_dir.filePath(u"2.mp3"_s), u"Title 2"_s, u"Artist"_s, u"Album"_s);
  ASSERT_TRUE(first_song.is_valid() && second_song.is_valid());
  collection_backend_->AddOrUpdateSongs(SongList() << first_song << second_song);
  const QString image_filename = temp_dir.filePath(u"image.png"_s);
  ASSERT_TRUE(CreateImage(Qt::blue).save(image_filename));

  AlbumCoverChoiceController controller;
  controller.Init(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader_, make_shared<CurrentAlbumCoverLoader>(albumcover_loader_), make_shared<CoverProviders>(), make_shared<StreamingServices>());
  AlbumCoverFetcher *cover_fetcher = controller.findChild<AlbumCoverFetcher*>();
  ASSERT_NE(nullptr, cover_fetcher);

  QSignalSpy spy_embedded_cover_saved(&controller, &AlbumCoverChoiceController::EmbeddedCoverSaved);

  // The tagger thread is blocked until the result is queued to be saved in both files, after the songs of the album are looked up.
  TaggerBlock tagger_block(&*tagger_client_);
  const quint64 id = controller.SearchCoverAutomatically(first_song);
  Q_EMIT cover_fetcher->AlbumCoverFetched(id, AlbumCoverImageResult(CreateImage(Qt::red)), CoverSearchStatistics());
  QThreadPool::globalInstance()->waitForDone();
  WaitFor([]() { return false; }, 500);

  // The result is saved in both files, then the cover of the first file is set before the replies are handled.
  tagger_block.Release();
  ASSERT_TRUE(WaitForTagger(&*tagger_client_));
  Song file_song = first_song;
  file_song.set_source(Song::Source::LocalFile);
  controller.SaveArtManualToSong(&file_song, QUrl::fromLocalFile(image_filename));
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 2; }));

  // The second file has the embedded cover, the first file has the cover which was set.
  EXPECT_TRUE(WaitFor([this, &second_song]() { return CollectionSongByUrl(second_song.url()).art_embedded(); }));
  EXPECT_FALSE(CollectionSongByUrl(first_song.url()).art_embedded());

}

// Regression test: a cover result with only an image, like an image dropped on the cover, was saved as empty cover data, which removed the embedded cover instead of replacing it.
TEST_F(AlbumCoverChoiceControllerTest, EmbeddingImageOnlyResultReplacesCover) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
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
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
    ASSERT_TRUE(song.save_embedded_cover_supported());
    song.set_source(Song::Source::Collection);
    song.set_directory_id(1);
    song.set_title(u"Title %1"_s.arg(i));
    song.set_artist(u"Artist %1"_s.arg(i));
    song.set_albumartist(u"Various Artists"_s);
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
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(song.url().toLocalFile(), &read_song).success()) << song.url().toLocalFile().toStdString();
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
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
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
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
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
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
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
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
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
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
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
  ASSERT_TRUE(controller.DeleteCover(&song, true));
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
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, &song).success());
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
  ASSERT_TRUE(controller.DeleteCover(&album_song, true));

  EXPECT_TRUE(current_albumcover_loader->last_song() == current_song);
  EXPECT_TRUE(current_albumcover_loader->last_song().art_unset());
  EXPECT_FALSE(current_albumcover_loader->last_song().art_embedded());

  // The embedded covers of both songs are removed after the cover is unset, and the current cover stays unset.
  ASSERT_TRUE(WaitFor([&spy_embedded_cover_saved]() { return spy_embedded_cover_saved.count() == 2; }));
  EXPECT_TRUE(current_albumcover_loader->last_song().art_unset());
  EXPECT_FALSE(current_albumcover_loader->last_song().art_embedded());

  database_->Close();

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
    EXPECT_EQ(confirmed, controller.DeleteCover(&song, false, confirmed ? ConfirmedCoverFiles(QStringList() << album_cover) : ConfirmedCoverFiles()));
    EXPECT_EQ(!confirmed, QFile::exists(album_cover));
    EXPECT_EQ(!confirmed, QFile::exists(cache_cover));
    EXPECT_EQ(!confirmed, song.art_automatic().isValid());
    EXPECT_EQ(!confirmed, song.art_manual().isValid());
  }
  QFile::remove(cache_cover);

  database_->Close();

  QStandardPaths::setTestModeEnabled(false);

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
    EXPECT_EQ(!change.cover_changed, controller.DeleteCover(&song, false, *confirmed_files));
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
  EXPECT_FALSE(controller.DeleteCover(&song, false, *confirmed_files));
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

}  // namespace
