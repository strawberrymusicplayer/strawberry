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

#include "gtest_include.h"

#include <gst/gst.h>

#include <atomic>
#include <memory>
#include <functional>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QDateTime>
#include <QEventLoop>
#include <QList>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QThread>
#include <QString>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QBuffer>
#include <QSize>
#include <QIODevice>
#include <QTemporaryDir>
#include <QStringList>
#include <QUrl>
#include <QSignalSpy>
#include <QTest>
#include <QImage>
#include <QImageReader>
#include <QByteArray>
#include <QScopeGuard>
#include <QProcess>
#include <QProcessEnvironment>

#include "includes/shared_ptr.h"
#include "core/musicstorage.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "tagger/taggerclient.h"
#include "tagger/savetagcoverdata.h"
#include "organize/organize.h"
#include "organize/organizeformat.h"
#include "organize/organizedialog.h"
#include "utilities/fileutils.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static

namespace {

// A device, which records the threads the device model would be used from.
class DeviceModelThreadStorage : public MusicStorage {
 public:
  Song::Source source() const override { return Song::Source::Device; }
  TranscodeMode GetTranscodeMode() const override {
    RecordThread();
    return TranscodeMode::Transcode_Never;
  }
  Song::FileType GetTranscodeFormat() const override {
    RecordThread();
    return Song::FileType::Unknown;
  }
  bool CopyToStorage(const CopyJob &job, QString &error_text) override {
    Q_UNUSED(error_text)
    QMutexLocker l(&mutex_);
    copied_cover_source_ = job.cover_source_;
    copied = true;
    return true;
  }
  bool DeleteFromStorage(const DeleteJob &job) override {
    Q_UNUSED(job)
    return true;
  }
  void Eject() override { eject_thread = QThread::currentThread(); }

  QString copied_cover_source() const {
    QMutexLocker l(&mutex_);
    return copied_cover_source_;
  }

  QList<QThread*> transcode_settings_threads() const {
    QMutexLocker l(&mutex_);
    return transcode_settings_threads_;
  }

  std::atomic<bool> copied = false;
  std::atomic<QThread*> eject_thread = nullptr;

 private:
  void RecordThread() const {
    QMutexLocker l(&mutex_);
    transcode_settings_threads_ << QThread::currentThread();
  }

  mutable QMutex mutex_;
  mutable QList<QThread*> transcode_settings_threads_;
  QString copied_cover_source_;
};

// Storage in the collection, which records the files copied to it.
class CopyRecordingStorage : public MusicStorage {
 public:
  Song::Source source() const override { return Song::Source::Collection; }
  TranscodeMode GetTranscodeMode() const override { return TranscodeMode::Transcode_Never; }
  Song::FileType GetTranscodeFormat() const override { return Song::FileType::Unknown; }
  bool CopyToStorage(const CopyJob &job, QString &error_text) override {
    Q_UNUSED(error_text)
    QMutexLocker l(&mutex_);
    copied_sources_ << job.source_;
    return true;
  }
  bool DeleteFromStorage(const DeleteJob &job) override {
    Q_UNUSED(job)
    return true;
  }

  QStringList copied_sources() const {
    QMutexLocker l(&mutex_);
    return copied_sources_;
  }

 private:
  mutable QMutex mutex_;
  QStringList copied_sources_;
};

// Regression test: the transcode settings and ejecting used the device model of the GUI thread from the thread the songs are organized in.
TEST(OrganizeTest, UsesDeviceModelOnOriginalThread) {

  // Songs without a cover image file have the embedded cover loaded with the tag reader, which this test doesn't have.
  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString cover_filename = temp_dir.filePath(u"cover.jpg"_s);
  QFile cover_file(cover_filename);
  ASSERT_TRUE(cover_file.open(QIODevice::WriteOnly));
  cover_file.close();

  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_filetype(Song::FileType::FLAC);
  song.set_url(QUrl::fromLocalFile(u"/nonexistent/song.flac"_s));
  song.set_art_manual(QUrl::fromLocalFile(cover_filename));

  const SharedPtr<DeviceModelThreadStorage> storage = make_shared<DeviceModelThreadStorage>();
  Organize *organize = new Organize(make_shared<TaskManager>(), nullptr, storage, OrganizeFormat(), true, true, false, Organize::NewSongInfoList() << Organize::NewSongInfo(song, u"song.flac"_s, false), QStringList(), true, QString());
  organize->Start();

  QElapsedTimer timer;
  timer.start();
  while (!storage->eject_thread && timer.elapsed() < 10000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }

  ASSERT_NE(nullptr, storage->eject_thread.load()) << "Timed out waiting for the device to be ejected";
  EXPECT_TRUE(storage->copied);
  EXPECT_EQ(cover_filename, storage->copied_cover_source());
  EXPECT_EQ(QThread::currentThread(), storage->eject_thread.load());
  const QList<QThread*> threads = storage->transcode_settings_threads();
  ASSERT_FALSE(threads.isEmpty());
  for (const QThread *thread : threads) {
    EXPECT_EQ(QThread::currentThread(), thread);
  }

}

// Waits for the organizer to finish.
// Finished is received with a queued connection on the test thread, so it's also handled when it was emitted before waiting.
class OrganizeFinishedWaiter : public QObject {
 public:
  explicit OrganizeFinishedWaiter(::Organize *organize) {
    QObject::connect(organize, &::Organize::Finished, this, [this](const QStringList &files_with_errors, const QStringList &log, const bool success) {
      files_with_errors_ = files_with_errors;
      log_ = log;
      success_ = success;
      done_ = true;
    }, Qt::QueuedConnection);
  }
  bool Wait(const int timeout) { return QTest::qWaitFor([this]() { return done_; }, timeout); }
  QStringList files_with_errors() const { return files_with_errors_; }
  QStringList log() const { return log_; }

 private:
  bool done_ = false;
  bool success_ = false;
  QStringList files_with_errors_;
  QStringList log_;
};

// A device with a directory, which copies the files and cover files to it.
class AlbumCoverStorage : public MusicStorage {
 public:
  explicit AlbumCoverStorage(const QString &root, const AlbumCoverOptions &albumcover_options) : root_(root), albumcover_options_(albumcover_options) {}
  Song::Source source() const override { return storage_source_; }
  void set_storage_source(const Song::Source storage_source) { storage_source_ = storage_source; }
  QString LocalPath() const override { return without_directory_ ? QString() : root_; }
  bool UsesAlbumCoverFiles() const override { return uses_album_cover_files_ || MusicStorage::UsesAlbumCoverFiles(); }
  // Like iPods, which use the cover file without a directory.
  void set_uses_album_cover_files(const bool uses_album_cover_files) { uses_album_cover_files_ = uses_album_cover_files; }
  AlbumCoverOptions GetAlbumCoverOptions() const override { return albumcover_options_; }
  // Like MTP devices, which can't have cover files.
  void set_without_directory(const bool without_directory) { without_directory_ = without_directory; }
  // The songs are transcoded to the format when it's set.
  TranscodeMode GetTranscodeMode() const override { return transcode_format_ == Song::FileType::Unknown ? TranscodeMode::Transcode_Never : TranscodeMode::Transcode_Always; }
  Song::FileType GetTranscodeFormat() const override { return transcode_format_; }
  void set_transcode_format(const Song::FileType transcode_format) { transcode_format_ = transcode_format; }
  // Called after each song is copied, before the next song is prepared.
  void set_copied_callback(const std::function<void()> &copied_callback) { copied_callback_ = copied_callback; }
  // The first song is copied with its cover, but an error is reported, like when the original can't be removed after the song is moved.
  void set_fail_first_song_after_copy(const bool fail_first_song_after_copy) { fail_first_song_after_copy_ = fail_first_song_after_copy; }
  bool CopyToStorage(const CopyJob &job, QString &error_text) override {
    const bool success = CopySong(job, error_text);
    if (success && copied_callback_) copied_callback_();
    if (success && fail_first_song_after_copy_) {
      fail_first_song_after_copy_ = false;
      if (job.song_installed_) job.song_installed_();
      return false;
    }
    return success;
  }
  bool CopySong(const CopyJob &job, QString &error_text) {
    Q_UNUSED(error_text)
    QMutexLocker l(&mutex_);
    source_ = job.source_;
    cover_sources_ << job.cover_source_;
    // The size is read now, since a scaled cover is a temporary file, which is removed when organizing is finished.
    cover_source_sizes_ << QImageReader(job.cover_source_).size();
    albumcover_ = job.albumcover_;
    cover_required_ = job.cover_required_;
    cover_embedded_ = job.cover_embedded_;
    cover_dest_ = job.cover_dest_;
    // Like FilesystemMusicStorage, a song which is copied to itself is left as it is, also when the path only differs in case on a case-insensitive filesystem.
    const QString destination = root_ + u'/' + job.destination_;
    const bool destination_is_source = QFileInfo(job.source_) == QFileInfo(destination) || Utilities::CompareFiles(job.source_, destination) == Utilities::FileIdentity::Same;
    if (!destination_is_source) {
      if (!QFile::copy(job.source_, destination)) return false;
      // QFile::copy() sets the permissions for the current user as the permissions of the owner, which makes the copy of a read-only song writable as root, the copy gets the permissions like in FilesystemMusicStorage.
      const std::optional<QFileDevice::Permissions> permissions = Utilities::FilePermissions(job.source_);
      if (permissions.has_value()) QFile::setPermissions(destination, permissions.value());
    }
    // Storage without a directory only gets the song file, like MTP devices, the cover file is not written.
    if (job.albumcover_ && !job.cover_source_.isEmpty() && !job.cover_dest_.isEmpty() && !without_directory_) {
      // An existing cover is kept, like in FilesystemMusicStorage when not overwriting.
      if (QFile::exists(root_ + u'/' + job.cover_dest_)) return true;
      return QFile::copy(job.cover_source_, root_ + u'/' + job.cover_dest_);
    }
    return true;
  }
  bool DeleteFromStorage(const DeleteJob &job) override {
    Q_UNUSED(job)
    return true;
  }

  QString source() {
    QMutexLocker l(&mutex_);
    return source_;
  }
  bool albumcover() {
    QMutexLocker l(&mutex_);
    return albumcover_;
  }
  bool cover_required() {
    QMutexLocker l(&mutex_);
    return cover_required_;
  }
  bool cover_embedded() {
    QMutexLocker l(&mutex_);
    return cover_embedded_;
  }
  QStringList cover_sources() {
    QMutexLocker l(&mutex_);
    return cover_sources_;
  }
  QList<QSize> cover_source_sizes() {
    QMutexLocker l(&mutex_);
    return cover_source_sizes_;
  }
  QString cover_dest() {
    QMutexLocker l(&mutex_);
    return cover_dest_;
  }

 private:
  const QString root_;
  const AlbumCoverOptions albumcover_options_;
  QMutex mutex_;
  QString source_;
  bool albumcover_ = false;
  bool cover_required_ = false;
  bool cover_embedded_ = false;
  QString cover_dest_;
  QStringList cover_sources_;
  QList<QSize> cover_source_sizes_;
  std::function<void()> copied_callback_;
  bool without_directory_ = false;
  bool uses_album_cover_files_ = false;
  bool fail_first_song_after_copy_ = false;
  Song::Source storage_source_ = Song::Source::Device;
  Song::FileType transcode_format_ = Song::FileType::Unknown;
};

class OrganizeAlbumCoverTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(source_dir_.isValid());
    ASSERT_TRUE(destination_dir_.isValid());
    tagger_client_ = make_shared<TaggerClient>();
    song_filename_ = source_dir_.filePath(u"song.flac"_s);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, song_filename_));
    ASSERT_TRUE(QFile::setPermissions(song_filename_, QFile::permissions(song_filename_) | QFileDevice::WriteOwner));
    song_.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
    song_.set_filetype(Song::FileType::FLAC);
    song_.set_url(QUrl::fromLocalFile(song_filename_));
    song_.set_basefilename(u"song.flac"_s);
  }

  static QByteArray CreateImageData(const int width, const int height, const char *format = "JPEG") {
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(Qt::red);
    QByteArray data;
    QBuffer buffer(&data);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, format);
    return data;
  }

  void EmbedCover(const int width, const int height, const char *format = "JPEG") {
    ASSERT_TRUE(tagger_client_->SaveCoverBlocking(song_filename_, SaveTagCoverData(CreateImageData(width, height, format))).success());
    song_.set_art_embedded(true);
  }

  void AddCoverFile(const int width, const int height) {
    const QString cover_filename = source_dir_.filePath(u"cover.png"_s);
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(Qt::blue);
    ASSERT_TRUE(image.save(cover_filename, "PNG"));
    song_.set_art_manual(QUrl::fromLocalFile(cover_filename));
  }

  // A truncated JPEG, which has a valid header, but can't be loaded.
  void AddDamagedCoverFile() {
    const QString cover_filename = source_dir_.filePath(u"cover.jpg"_s);
    QFile cover_file(cover_filename);
    ASSERT_TRUE(cover_file.open(QIODevice::WriteOnly));
    ASSERT_EQ(300, cover_file.write(CreateImageData(1000, 800, "JPEG").left(300)));
    cover_file.close();
    song_.set_art_manual(QUrl::fromLocalFile(cover_filename));
  }

  QImage EmbeddedCover(const QString &filename) const {
    QImage image;
    tagger_client_->LoadCoverImageBlocking(filename, image);
    return image;
  }

  QString DestinationFilename(const QString &filename) const { return destination_dir_.filePath(filename); }

  // Organizes the song, the files which could not be organized are in files_with_errors_.
  SharedPtr<AlbumCoverStorage> Organize(const MusicStorage::AlbumCoverOptions &albumcover_options, const bool expect_errors = false, const QString &root = QString(), const bool overwrite = false, const QString &new_filename = u"song.flac"_s, const bool without_directory = false, const Song::Source storage_source = Song::Source::Device) {
    SharedPtr<AlbumCoverStorage> storage = make_shared<AlbumCoverStorage>(root.isEmpty() ? destination_dir_.path() : root, albumcover_options);
    storage->set_without_directory(without_directory);
    storage->set_storage_source(storage_source);
    storage->set_transcode_format(transcode_format_);
    ::Organize *organize = new ::Organize(make_shared<TaskManager>(), tagger_client_, storage, OrganizeFormat(), true, overwrite, true, ::Organize::NewSongInfoList() << ::Organize::NewSongInfo(song_, new_filename, false), QStringList(), false, QString());
    OrganizeFinishedWaiter waiter(organize);
    organize->Start();
    const bool finished = waiter.Wait(30000);
    EXPECT_TRUE(finished) << "Timed out waiting for organizing to finish";
    if (finished) {
      files_with_errors_ = waiter.files_with_errors();
      if (!expect_errors) {
        EXPECT_TRUE(files_with_errors_.isEmpty()) << waiter.log().join(u'\n').toStdString();
      }
    }
    return storage;
  }

  // Transcodes the song to Ogg Vorbis when it's organized, returns false when GStreamer can't encode it, then the test is skipped.
  // The FLAC decoder for the song is checked too, it's in another plugin than the encoder and the muxer, transcode_missing_element_ is the element which is missing.
  bool TranscodeToOggVorbis() {
    gst_init(nullptr, nullptr);
    for (const char *name : { "flacparse", "flacdec", "vorbisenc", "oggmux" }) {
      GstElementFactory *factory = gst_element_factory_find(name);
      if (!factory) {
        transcode_missing_element_ = name;
        return false;
      }
      gst_object_unref(factory);
    }
    transcode_format_ = Song::FileType::OggVorbis;
    return true;
  }

  static QByteArray ReadFile(const QString &filename) {
    QFile file(filename);
    if (!file.open(QIODevice::ReadOnly)) return QByteArray();
    return file.readAll();
  }

  QTemporaryDir source_dir_;
  QTemporaryDir destination_dir_;
  SharedPtr<TaggerClient> tagger_client_;
  QString song_filename_;
  Song song_;
  QStringList files_with_errors_;
  Song::FileType transcode_format_ = Song::FileType::Unknown;
  const char *transcode_missing_element_ = "";
};

// The embedded cover is saved in the transcoded file, since it isn't always kept when transcoding, the original song is not changed.
TEST_F(OrganizeAlbumCoverTest, TranscodedSongKeepsEmbeddedCover) {

  if (!TranscodeToOggVorbis()) GTEST_SKIP() << "GStreamer can't transcode FLAC to Ogg Vorbis, missing element " << transcode_missing_element_;
  EmbedCover(400, 300);
  const QByteArray song_data = ReadFile(song_filename_);
  ASSERT_FALSE(song_data.isEmpty());

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::PreserveAsIs;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_NE(song_filename_, storage->source());
  EXPECT_EQ(QSize(400, 300), EmbeddedCover(DestinationFilename(u"song.ogg"_s)).size());
  EXPECT_EQ(song_data, ReadFile(song_filename_));

}

// The embedded cover is scaled to the maximum size in the transcoded file, the original song is not changed.
TEST_F(OrganizeAlbumCoverTest, TranscodedSongScalesEmbeddedCover) {

  if (!TranscodeToOggVorbis()) GTEST_SKIP() << "GStreamer can't transcode FLAC to Ogg Vorbis, missing element " << transcode_missing_element_;
  EmbedCover(1000, 800);
  const QByteArray song_data = ReadFile(song_filename_);
  ASSERT_FALSE(song_data.isEmpty());

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::PreserveAsIs;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_NE(song_filename_, storage->source());
  EXPECT_EQ(QSize(500, 400), EmbeddedCover(DestinationFilename(u"song.ogg"_s)).size());
  EXPECT_EQ(QSize(1000, 800), EmbeddedCover(song_filename_).size());
  EXPECT_EQ(song_data, ReadFile(song_filename_));

}

// The embedded cover is removed from the transcoded file when album covers are not copied, the original song keeps it.
TEST_F(OrganizeAlbumCoverTest, TranscodedSongRemovesEmbeddedCoverWhenCopyIsDisabled) {

  if (!TranscodeToOggVorbis()) GTEST_SKIP() << "GStreamer can't transcode FLAC to Ogg Vorbis, missing element " << transcode_missing_element_;
  EmbedCover(400, 300);
  const QByteArray song_data = ReadFile(song_filename_);
  ASSERT_FALSE(song_data.isEmpty());

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.copy = false;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_NE(song_filename_, storage->source());
  EXPECT_TRUE(QFile::exists(DestinationFilename(u"song.ogg"_s)));
  EXPECT_TRUE(EmbeddedCover(DestinationFilename(u"song.ogg"_s)).isNull());
  EXPECT_EQ(QSize(400, 300), EmbeddedCover(song_filename_).size());
  EXPECT_EQ(song_data, ReadFile(song_filename_));

}

TEST_F(OrganizeAlbumCoverTest, CopyDisabledRemovesEmbeddedCover) {

  EmbedCover(1000, 800);
  AddCoverFile(1000, 800);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.copy = false;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_FALSE(storage->albumcover());
  // A missing file has no embedded cover either.
  ASSERT_TRUE(QFile::exists(DestinationFilename(u"song.flac"_s)));
  EXPECT_TRUE(EmbeddedCover(DestinationFilename(u"song.flac"_s)).isNull());
  EXPECT_FALSE(QFile::exists(DestinationFilename(u"cover.png"_s)));
  // The original file is not changed.
  EXPECT_EQ(QSize(1000, 800), EmbeddedCover(song_filename_).size());

}

// Regression test: a song copied to itself was replaced with the temporary copy with the changed album cover.
TEST_F(OrganizeAlbumCoverTest, SongCopiedToItselfIsNotChanged) {

  EmbedCover(1000, 800);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.copy = false;
  // Without overwriting, the song is skipped since it exists.
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options, false, source_dir_.path(), true);

  EXPECT_EQ(song_filename_, storage->source());
  EXPECT_EQ(QSize(1000, 800), EmbeddedCover(song_filename_).size());

}

// The tests of case-insensitive filesystems run in a case-insensitive directory given by this environment variable.
// OrganizeAlbumCoverTest.CaseInsensitiveFilesystem runs them on a case-insensitive tmpfs, mounted in a user and mount namespace, so it doesn't need root.
constexpr char kCaseInsensitiveDirEnv[] = "STRAWBERRY_TEST_CASE_INSENSITIVE_DIR";
#ifdef Q_OS_LINUX
// Printed by the script which sets up the case-insensitive filesystem, before it runs the tests.
constexpr char kCaseInsensitiveSetupMarker[] = "STRAWBERRY_TEST_CASE_INSENSITIVE_SETUP_COMPLETE";
#endif

class OrganizeAlbumCoverCaseInsensitiveTest : public OrganizeAlbumCoverTest {
 protected:
  void SetUp() override {
    const QString case_insensitive_path = qEnvironmentVariable(kCaseInsensitiveDirEnv);
    if (case_insensitive_path.isEmpty()) {
      GTEST_SKIP() << "Runs on a case-insensitive filesystem from OrganizeAlbumCoverTest.CaseInsensitiveFilesystem.";
    }
    OrganizeAlbumCoverTest::SetUp();
    // The files are created in a directory of their own, which is removed afterwards, so nothing else in the directory is changed.
    case_insensitive_temp_dir_ = std::make_unique<QTemporaryDir>(case_insensitive_path + u"/strawberry_test-XXXXXX"_s);
    ASSERT_TRUE(case_insensitive_temp_dir_->isValid());
    const QString filename = case_insensitive_temp_dir_->filePath(u"song.flac"_s);
    ASSERT_TRUE(QFile::copy(song_filename_, filename));
    song_filename_ = filename;
    song_.set_url(QUrl::fromLocalFile(song_filename_));
    // Make sure the directory really is case-insensitive.
    ASSERT_TRUE(QFile::exists(case_insensitive_temp_dir_->filePath(u"SONG.FLAC"_s)));
  }

  std::unique_ptr<QTemporaryDir> case_insensitive_temp_dir_;
};

// Regression test: a song copied to the same path in another case on a case-insensitive filesystem was not found to be the song itself with Qt before 6.13, so it was replaced with the temporary copy with the changed album cover.
TEST_F(OrganizeAlbumCoverCaseInsensitiveTest, SongCopiedToItselfWithOtherCaseIsNotChanged) {

  EmbedCover(1000, 800);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.copy = false;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options, false, case_insensitive_temp_dir_->path(), true, u"SONG.flac"_s);

  EXPECT_EQ(song_filename_, storage->source());
  EXPECT_EQ(QSize(1000, 800), EmbeddedCover(song_filename_).size());

}

TEST_F(OrganizeAlbumCoverTest, CaseInsensitiveFilesystem) {

#ifdef Q_OS_LINUX
  const QString mount_path = destination_dir_.filePath(u"case-insensitive"_s);
  ASSERT_TRUE(QDir().mkpath(mount_path));
  // The tmpfs is only mounted in the namespace, so it's gone when the process in it exits.
  // A directory is case-insensitive when it's empty and the casefold flag is set on it.
  // The marker is printed when the case-insensitive filesystem is set up, after that, a failure or a crash of the tests fails this test instead of skipping it.
  const QString script = u"mount -t tmpfs -o casefold tmpfs \"$1\" && mkdir \"$1/music\" && chattr +F \"$1/music\" || exit 77\n"_s
                         u"echo %2\n"_s
                         u"%1=\"$1/music\" exec \"$2\" --gtest_color=no --gtest_repeat=1 --gtest_filter=OrganizeAlbumCoverCaseInsensitiveTest.*"_s.arg(QLatin1String(kCaseInsensitiveDirEnv), QLatin1String(kCaseInsensitiveSetupMarker));
  QProcess process;
  process.setProcessChannelMode(QProcess::MergedChannels);
  // The tests are run in one process, also when this test is run in shards.
  QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
  environment.remove(u"GTEST_TOTAL_SHARDS"_s);
  environment.remove(u"GTEST_SHARD_INDEX"_s);
  environment.remove(u"GTEST_SHARD_STATUS_FILE"_s);
  process.setProcessEnvironment(environment);
  process.start(u"unshare"_s, QStringList() << u"--user"_s << u"--map-root-user"_s << u"--mount"_s << u"sh"_s << u"-c"_s << script << u"sh"_s << mount_path << QCoreApplication::applicationFilePath());
  if (!process.waitForStarted()) {
    GTEST_SKIP() << "unshare is not available.";
  }
  ASSERT_TRUE(process.waitForFinished(60000));
  const QByteArray output = process.readAll();
  // unshare fails when user namespaces are not allowed, and the script exits with 77 before printing the marker when a case-insensitive tmpfs is not supported.
  if (!output.contains(kCaseInsensitiveSetupMarker)) {
    GTEST_SKIP() << "No case-insensitive filesystem: " << output.toStdString();
  }
  // The exit code is not defined when the process crashed.
  ASSERT_EQ(QProcess::NormalExit, process.exitStatus()) << output.toStdString();
  EXPECT_EQ(0, process.exitCode()) << output.toStdString();
  EXPECT_TRUE(output.contains("[  PASSED  ] 1 test.")) << output.toStdString();
#else
  GTEST_SKIP() << "Case-insensitive tmpfs is only supported on Linux.";
#endif

}

TEST_F(OrganizeAlbumCoverTest, PreserveAsIsScalesLargerCovers) {

  EmbedCover(1000, 800);
  AddCoverFile(1000, 800);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_TRUE(storage->albumcover());
  EXPECT_EQ(QSize(500, 400), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  // The scaled cover is a JPEG image, so it gets the extension of one.
  EXPECT_EQ(u"cover.jpg"_s, QFileInfo(storage->cover_dest()).fileName());
  EXPECT_EQ(QSize(500, 400), QImage(DestinationFilename(u"cover.jpg"_s)).size());
  EXPECT_EQ(QSize(1000, 800), EmbeddedCover(song_filename_).size());
  EXPECT_EQ(QSize(1000, 800), QImage(source_dir_.filePath(u"cover.png"_s)).size());

}

TEST_F(OrganizeAlbumCoverTest, PreserveAsIsKeepsSmallerCovers) {

  EmbedCover(300, 200);
  AddCoverFile(300, 200);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  // The file is copied as it is, without a temporary copy.
  EXPECT_EQ(song_filename_, storage->source());
  EXPECT_EQ(u"cover.png"_s, QFileInfo(storage->cover_dest()).fileName());
  EXPECT_EQ(QSize(300, 200), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  // The cover file is copied as it is too.
  QFile source_cover(source_dir_.filePath(u"cover.png"_s));
  QFile destination_cover(DestinationFilename(u"cover.png"_s));
  ASSERT_TRUE(source_cover.open(QIODevice::ReadOnly));
  ASSERT_TRUE(destination_cover.open(QIODevice::ReadOnly));
  EXPECT_EQ(source_cover.readAll(), destination_cover.readAll());

}

TEST_F(OrganizeAlbumCoverTest, EmbeddedEmbedsCoverFile) {

  AddCoverFile(1000, 800);
  const QByteArray song_data = ReadFile(song_filename_);
  ASSERT_FALSE(song_data.isEmpty());

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::Embedded;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_TRUE(storage->cover_dest().isEmpty());
  // The original cover file is removed with the last song when moving.
  EXPECT_TRUE(storage->cover_embedded());
  EXPECT_FALSE(QFile::exists(DestinationFilename(u"cover.png"_s)));
  EXPECT_FALSE(QFile::exists(DestinationFilename(u"cover.jpg"_s)));
  EXPECT_EQ(QSize(500, 400), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  // The original song is not changed, the cover is embedded in a copy.
  EXPECT_EQ(song_data, ReadFile(song_filename_));

}

// Regression test: a read-only song was copied with write permission when its album cover was changed, since the temporary copy was made writable for changing it.
TEST_F(OrganizeAlbumCoverTest, EmbeddedKeepsPermissionsOfReadOnlySong) {

  AddCoverFile(400, 300);
  ASSERT_TRUE(QFile::setPermissions(song_filename_, QFileDevice::ReadOwner));
  const auto restore_permissions = qScopeGuard([this]() { QFile::setPermissions(song_filename_, QFileDevice::ReadOwner | QFileDevice::WriteOwner); });

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::Embedded;
  Organize(albumcover_options);

  EXPECT_EQ(QSize(400, 300), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  EXPECT_FALSE(QFile::permissions(DestinationFilename(u"song.flac"_s)).testFlag(QFileDevice::WriteOwner));
  QFile::setPermissions(DestinationFilename(u"song.flac"_s), QFileDevice::ReadOwner | QFileDevice::WriteOwner);

}

TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryWritesEmbeddedCoverToFile) {

  EmbedCover(1000, 800);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_EQ(u"cover.jpg"_s, QFileInfo(storage->cover_dest()).fileName());
  EXPECT_EQ(QSize(1000, 800), QImage(DestinationFilename(u"cover.jpg"_s)).size());
  // A missing file has no embedded cover either.
  ASSERT_TRUE(QFile::exists(DestinationFilename(u"song.flac"_s)));
  EXPECT_TRUE(EmbeddedCover(DestinationFilename(u"song.flac"_s)).isNull());
  EXPECT_EQ(QSize(1000, 800), EmbeddedCover(song_filename_).size());
  // The song has no cover without the cover file.
  EXPECT_TRUE(storage->cover_required());

}

// Regression test: an embedded PNG cover which didn't need to be scaled was written as it is to cover.jpg.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryWritesEmbeddedPngCoverAsJpeg) {

  EmbedCover(300, 200, "PNG");

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  ASSERT_EQ(u"cover.jpg"_s, QFileInfo(storage->cover_dest()).fileName());
  QImageReader reader(DestinationFilename(u"cover.jpg"_s));
  reader.setDecideFormatFromContent(true);
  EXPECT_EQ(QByteArray("jpeg"), reader.format());
  // The image is decoded, a file which is not a usable image can have the format and the size of one.
  EXPECT_EQ(QSize(300, 200), reader.read().size());

}

// Regression test: an empty cover file was embedded as empty data, which removed the embedded cover.
TEST_F(OrganizeAlbumCoverTest, EmbeddedKeepsEmbeddedCoverWhenCoverFileIsEmpty) {

  EmbedCover(1000, 800);
  const QString cover_filename = source_dir_.filePath(u"cover.jpg"_s);
  QFile cover_file(cover_filename);
  ASSERT_TRUE(cover_file.open(QIODevice::WriteOnly));
  cover_file.close();
  song_.set_art_manual(QUrl::fromLocalFile(cover_filename));

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::Embedded;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_EQ(QSize(1000, 800), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  // The cover file which could not be embedded is not copied as a file either, it's not an image.
  EXPECT_TRUE(storage->cover_dest().isEmpty());
  EXPECT_FALSE(QFile::exists(DestinationFilename(u"cover.jpg"_s)));

}

// Regression test: the embedded cover was removed for a cover file which is not an image, so the song had no usable cover.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryKeepsEmbeddedCoverWhenCoverFileIsNotAnImage) {

  EmbedCover(1000, 800);
  const QString cover_filename = source_dir_.filePath(u"cover.jpg"_s);
  QFile cover_file(cover_filename);
  ASSERT_TRUE(cover_file.open(QIODevice::WriteOnly));
  ASSERT_EQ(12, cover_file.write("not an image"));
  cover_file.close();
  song_.set_art_manual(QUrl::fromLocalFile(cover_filename));

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_EQ(QSize(1000, 800), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  EXPECT_FALSE(storage->cover_required());
  // The cover file which is not an image is not copied, it could replace the cover of another song.
  EXPECT_TRUE(storage->cover_dest().isEmpty());
  EXPECT_FALSE(QFile::exists(DestinationFilename(u"cover.jpg"_s)));

}

// Regression test: a damaged cover file with a valid header was taken as an image, so the embedded cover was removed for it.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryKeepsAndScalesEmbeddedCoverWhenCoverFileIsDamaged) {

  EmbedCover(1000, 800);
  const QString cover_filename = source_dir_.filePath(u"cover.jpg"_s);
  QFile cover_file(cover_filename);
  ASSERT_TRUE(cover_file.open(QIODevice::WriteOnly));
  ASSERT_EQ(300, cover_file.write(CreateImageData(1000, 800, "JPEG").left(300)));
  cover_file.close();
  ASSERT_TRUE(QImageReader(cover_filename).canRead());
  song_.set_art_manual(QUrl::fromLocalFile(cover_filename));

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  // The embedded cover which is kept is scaled like it would be without the cover file.
  EXPECT_EQ(QSize(500, 400), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  EXPECT_FALSE(storage->cover_required());

}

// Regression test: when the cover file could not be read, the embedded cover which was kept instead was not scaled.
TEST_F(OrganizeAlbumCoverTest, EmbeddedScalesEmbeddedCoverWhenCoverFileIsEmpty) {

  EmbedCover(1000, 800);
  const QString cover_filename = source_dir_.filePath(u"cover.jpg"_s);
  QFile cover_file(cover_filename);
  ASSERT_TRUE(cover_file.open(QIODevice::WriteOnly));
  cover_file.close();
  song_.set_art_manual(QUrl::fromLocalFile(cover_filename));

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::Embedded;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_EQ(QSize(500, 400), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  // Regression test: the cover file was taken as embedded, when the embedded cover was scaled instead.
  EXPECT_FALSE(storage->cover_embedded());
  // The cover file can't be loaded for scaling it, so it's not copied either, it could be larger than the maximum size.
  EXPECT_TRUE(storage->cover_dest().isEmpty());
  EXPECT_FALSE(QFile::exists(DestinationFilename(u"cover.jpg"_s)));

}

// Regression test: an existing cover at the destination, which is not overwritten, was used for the song instead of the embedded cover, also when it was larger than the maximum size.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryKeepsEmbeddedCoverWhenExistingCoverIsTooLarge) {

  EmbedCover(1000, 800);
  QImage existing_cover(1000, 1000, QImage::Format_RGB32);
  existing_cover.fill(Qt::green);
  ASSERT_TRUE(existing_cover.save(DestinationFilename(u"cover.jpg"_s), "JPEG"));

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_EQ(QSize(500, 400), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  EXPECT_FALSE(storage->cover_required());
  EXPECT_EQ(QSize(1000, 1000), QImageReader(DestinationFilename(u"cover.jpg"_s)).size());

}

// An existing cover at the destination within the maximum size is used for the song.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryUsesExistingCoverOfAlbum) {

  EmbedCover(1000, 800);
  AddCoverFile(400, 300);
  // The cover was copied with another song of the album.
  ASSERT_TRUE(QFile::copy(source_dir_.filePath(u"cover.png"_s), DestinationFilename(u"cover.png"_s)));

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  // A missing file has no embedded cover either.
  ASSERT_TRUE(QFile::exists(DestinationFilename(u"song.flac"_s)));
  EXPECT_TRUE(EmbeddedCover(DestinationFilename(u"song.flac"_s)).isNull());
  EXPECT_TRUE(storage->cover_required());

}

// Regression test: an existing cover at the destination, which is not overwritten, was used for the song instead of the embedded cover, also when it was the cover of another album in the same directory.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryKeepsEmbeddedCoverWhenExistingCoverIsOfOtherAlbum) {

  EmbedCover(1000, 800);
  QImage existing_cover(400, 400, QImage::Format_RGB32);
  existing_cover.fill(Qt::green);
  ASSERT_TRUE(existing_cover.save(DestinationFilename(u"cover.jpg"_s), "JPEG"));
  const QByteArray existing_cover_data = [this]() {
    QFile file(DestinationFilename(u"cover.jpg"_s));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
  }();

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_EQ(QSize(500, 400), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  EXPECT_FALSE(storage->cover_required());
  QFile file(DestinationFilename(u"cover.jpg"_s));
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  EXPECT_EQ(existing_cover_data, file.readAll());

}

// Regression test: a cover file which was not an image was embedded, which the tag reader rejected, so the song was not copied.
TEST_F(OrganizeAlbumCoverTest, EmbeddedKeepsEmbeddedCoverWhenCoverFileIsNotAnImage) {

  EmbedCover(1000, 800);
  const QString cover_filename = source_dir_.filePath(u"cover.jpg"_s);
  QFile cover_file(cover_filename);
  ASSERT_TRUE(cover_file.open(QIODevice::WriteOnly));
  ASSERT_GT(cover_file.write("not an image"), 0);
  cover_file.close();
  song_.set_art_manual(QUrl::fromLocalFile(cover_filename));

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::Embedded;
  Organize(albumcover_options);

  EXPECT_EQ(QSize(1000, 800), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());

}

// Regression test: the scaled copy of a cover file was cached by its filename, so a cover file which was replaced while organizing was not used for the next songs, and moving the last song removed the new cover file.
TEST_F(OrganizeAlbumCoverTest, ReplacedCoverFileIsScaledAgain) {

  AddCoverFile(1000, 800);
  const QString cover_filename = source_dir_.filePath(u"cover.png"_s);
  const QString song2_filename = source_dir_.filePath(u"song2.flac"_s);
  ASSERT_TRUE(QFile::copy(song_filename_, song2_filename));
  Song song2 = song_;
  song2.set_url(QUrl::fromLocalFile(song2_filename));
  song2.set_basefilename(u"song2.flac"_s);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.max_size = 500;
  SharedPtr<AlbumCoverStorage> storage = make_shared<AlbumCoverStorage>(destination_dir_.path(), albumcover_options);
  // The cover file is replaced after the first song is copied.
  // The callback owns what it uses, it's called from the organizer, which can still run when the test ends.
  storage->set_copied_callback([cover_filename, cover_replaced = false]() mutable {
    if (cover_replaced) return;
    cover_replaced = true;
    QImage image(800, 1000, QImage::Format_RGB32);
    image.fill(Qt::green);
    image.save(cover_filename, "PNG");
  });

  ::Organize *organize = new ::Organize(make_shared<TaskManager>(), tagger_client_, storage, OrganizeFormat(), true, false, true, ::Organize::NewSongInfoList() << ::Organize::NewSongInfo(song_, u"song.flac"_s, false) << ::Organize::NewSongInfo(song2, u"song2.flac"_s, false), QStringList(), false, QString());
  OrganizeFinishedWaiter waiter(organize);
  organize->Start();
  ASSERT_TRUE(waiter.Wait(30000));
  ASSERT_TRUE(waiter.files_with_errors().isEmpty()) << waiter.log().join(u'\n').toStdString();

  const QStringList cover_sources = storage->cover_sources();
  ASSERT_EQ(2, cover_sources.count());
  EXPECT_NE(cover_sources.at(0), cover_sources.at(1));
  EXPECT_EQ(QList<QSize>() << QSize(500, 400) << QSize(400, 500), storage->cover_source_sizes());

}

// Regression test: the scaled cover was cached with the size and modification time of the cover file, so a cover file replaced by another cover with the same size and modification time was not scaled again.
TEST_F(OrganizeAlbumCoverTest, ReplacedCoverFileWithSameSizeAndTimeIsScaledAgain) {

  const QString cover_filename = source_dir_.filePath(u"cover.bmp"_s);
  QImage image(1000, 800, QImage::Format_RGB32);
  image.fill(Qt::blue);
  ASSERT_TRUE(image.save(cover_filename, "BMP"));
  song_.set_art_manual(QUrl::fromLocalFile(cover_filename));
  const QString song2_filename = source_dir_.filePath(u"song2.flac"_s);
  ASSERT_TRUE(QFile::copy(song_filename_, song2_filename));
  Song song2 = song_;
  song2.set_url(QUrl::fromLocalFile(song2_filename));
  song2.set_basefilename(u"song2.flac"_s);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.max_size = 500;
  SharedPtr<AlbumCoverStorage> storage = make_shared<AlbumCoverStorage>(destination_dir_.path(), albumcover_options);
  // The cover file is replaced by another cover with the same size and modification time after the first song is copied.
  // Without the same size and modification time, the test would also pass with a cache which only compares them.
  // The result is shared with the callback, which can still be called after the test has failed when waiting for the organizer times out.
  const SharedPtr<bool> cover_has_same_size_and_time = make_shared<bool>(false);
  storage->set_copied_callback([cover_filename, cover_has_same_size_and_time, cover_replaced = false]() mutable {
    if (cover_replaced) return;
    cover_replaced = true;
    const qint64 size = QFileInfo(cover_filename).size();
    const QDateTime modification_time = QFileInfo(cover_filename).lastModified();
    QImage new_image(1000, 800, QImage::Format_RGB32);
    new_image.fill(Qt::green);
    if (!new_image.save(cover_filename, "BMP")) return;
    QFile cover_file(cover_filename);
    if (!cover_file.open(QIODevice::ReadWrite) || !cover_file.setFileTime(modification_time, QFileDevice::FileModificationTime)) return;
    cover_file.close();
    const QFileInfo cover_info(cover_filename);
    *cover_has_same_size_and_time = cover_info.size() == size && cover_info.lastModified() == modification_time;
  });

  ::Organize *organize = new ::Organize(make_shared<TaskManager>(), tagger_client_, storage, OrganizeFormat(), true, false, true, ::Organize::NewSongInfoList() << ::Organize::NewSongInfo(song_, u"song.flac"_s, false) << ::Organize::NewSongInfo(song2, u"song2.flac"_s, false), QStringList(), false, QString());
  OrganizeFinishedWaiter waiter(organize);
  organize->Start();
  ASSERT_TRUE(waiter.Wait(30000));
  ASSERT_TRUE(waiter.files_with_errors().isEmpty()) << waiter.log().join(u'\n').toStdString();
  ASSERT_TRUE(*cover_has_same_size_and_time);

  const QStringList cover_sources = storage->cover_sources();
  ASSERT_EQ(2, cover_sources.count());
  EXPECT_NE(cover_sources.at(0), cover_sources.at(1));

  // The second song has the new cover, which is green, and embedded since the destination has the old cover, not another scaled copy of the old cover, which is blue.
  const QImage embedded_cover = EmbeddedCover(DestinationFilename(u"song2.flac"_s));
  ASSERT_EQ(QSize(500, 400), embedded_cover.size());
  const QRgb embedded_cover_pixel = embedded_cover.pixel(250, 200);
  EXPECT_GT(qGreen(embedded_cover_pixel), 200);
  EXPECT_LT(qBlue(embedded_cover_pixel), 60);

}

// Regression test: a cover file which could not be loaded for scaling it was copied as it is, also when it could be larger than the maximum size.
// The song keeps its embedded cover instead.
TEST_F(OrganizeAlbumCoverTest, PreserveAsIsDoesNotCopyCoverWhichCantBeScaled) {

  EmbedCover(300, 200);
  AddDamagedCoverFile();

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  ASSERT_TRUE(QFile::exists(DestinationFilename(u"song.flac"_s)));
  EXPECT_EQ(QSize(300, 200), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  EXPECT_TRUE(storage->cover_dest().isEmpty());
  EXPECT_FALSE(QFile::exists(DestinationFilename(u"cover.jpg"_s)));

}

// Regression test: a cover file which could not be loaded for scaling it, and was the only cover of the song, was dropped, and the song was copied without a cover.
TEST_F(OrganizeAlbumCoverTest, OnlyCoverWhichCantBeScaledIsReported) {

  AddDamagedCoverFile();

  for (const MusicStorage::AlbumCoverType type : {MusicStorage::AlbumCoverType::PreserveAsIs, MusicStorage::AlbumCoverType::Embedded, MusicStorage::AlbumCoverType::AlbumDirectory}) {
    SCOPED_TRACE(static_cast<int>(type));
    MusicStorage::AlbumCoverOptions albumcover_options;
    albumcover_options.type = type;
    albumcover_options.max_size = 500;
    Organize(albumcover_options, true);
    EXPECT_EQ(QStringList() << u"song.flac"_s, files_with_errors_);
    EXPECT_FALSE(QFile::exists(DestinationFilename(u"song.flac"_s)));
    EXPECT_FALSE(QFile::exists(DestinationFilename(u"cover.jpg"_s)));
  }

}

// Regression test: a song without an embedded cover was copied with the cover of another album, which was in the destination directory and not overwritten.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryEmbedsCoverFileWhenExistingCoverIsOfOtherAlbum) {

  AddCoverFile(400, 300);
  QImage existing_cover(400, 400, QImage::Format_RGB32);
  existing_cover.fill(Qt::green);
  ASSERT_TRUE(existing_cover.save(DestinationFilename(u"cover.png"_s), "PNG"));

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_EQ(QSize(400, 300), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  EXPECT_FALSE(storage->cover_required());
  EXPECT_TRUE(storage->cover_dest().isEmpty());
  EXPECT_EQ(QSize(400, 400), QImageReader(DestinationFilename(u"cover.png"_s)).size());

}

// Regression test: when a song was copied to another filename in its own directory, the embedded cover was removed for a scaled copy of the cover file, but the storage doesn't replace the original cover file, which was larger than the maximum size.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryKeepsEmbeddedCoverWhenOriginalCoverIsKept) {

  EmbedCover(1000, 800);
  const QString cover_filename = source_dir_.filePath(u"cover.jpg"_s);
  QImage cover(1000, 800, QImage::Format_RGB32);
  cover.fill(Qt::blue);
  ASSERT_TRUE(cover.save(cover_filename, "JPEG"));
  song_.set_art_manual(QUrl::fromLocalFile(cover_filename));

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options, false, source_dir_.path(), true, u"song2.flac"_s);

  EXPECT_EQ(QSize(500, 400), EmbeddedCover(source_dir_.filePath(u"song2.flac"_s)).size());
  EXPECT_FALSE(storage->cover_required());
  EXPECT_EQ(QSize(1000, 800), QImageReader(cover_filename).size());

}

// Regression test: the scaled cover was renamed to JPEG, and with the name of another cover at the destination, which was not overwritten, the song had no cover.
TEST_F(OrganizeAlbumCoverTest, PreserveAsIsEmbedsScaledCoverWhenJpegNameIsOtherCover) {

  AddCoverFile(1000, 800);
  QImage existing_cover(400, 400, QImage::Format_RGB32);
  existing_cover.fill(Qt::green);
  ASSERT_TRUE(existing_cover.save(DestinationFilename(u"cover.jpg"_s), "JPEG"));

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_EQ(QSize(500, 400), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  EXPECT_TRUE(storage->cover_dest().isEmpty());
  EXPECT_EQ(QSize(400, 400), QImageReader(DestinationFilename(u"cover.jpg"_s)).size());

}

// Regression test: when overwriting, the cover file of an album, which a song organized before used instead of its embedded cover, was replaced by the cover of another album in the same directory.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryDoesNotReplaceCoverOfSongOrganizedBefore) {

  EmbedCover(300, 200);
  const QString song2_filename = source_dir_.filePath(u"song2.flac"_s);
  ASSERT_TRUE(QFile::copy(song_filename_, song2_filename));
  ASSERT_TRUE(tagger_client_->SaveCoverBlocking(song2_filename, SaveTagCoverData(CreateImageData(200, 300))).success());
  Song song2 = song_;
  song2.set_url(QUrl::fromLocalFile(song2_filename));
  song2.set_basefilename(u"song2.flac"_s);
  song2.set_album(u"Other album"_s);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  SharedPtr<AlbumCoverStorage> storage = make_shared<AlbumCoverStorage>(destination_dir_.path(), albumcover_options);
  ::Organize *organize = new ::Organize(make_shared<TaskManager>(), tagger_client_, storage, OrganizeFormat(), true, true, true, ::Organize::NewSongInfoList() << ::Organize::NewSongInfo(song_, u"song.flac"_s, false) << ::Organize::NewSongInfo(song2, u"song2.flac"_s, false), QStringList(), false, QString());
  OrganizeFinishedWaiter waiter(organize);
  organize->Start();
  ASSERT_TRUE(waiter.Wait(30000));
  EXPECT_TRUE(waiter.files_with_errors().isEmpty()) << waiter.log().join(u'\n').toStdString();

  // The first song uses the cover file instead of its embedded cover.
  ASSERT_TRUE(QFileInfo(DestinationFilename(u"song.flac"_s)).isFile());
  EXPECT_TRUE(EmbeddedCover(DestinationFilename(u"song.flac"_s)).isNull());
  EXPECT_EQ(QSize(300, 200), QImageReader(DestinationFilename(u"cover.jpg"_s)).size());
  // The second song keeps its embedded cover.
  EXPECT_EQ(QSize(200, 300), EmbeddedCover(DestinationFilename(u"song2.flac"_s)).size());
  EXPECT_FALSE(storage->cover_required());
  EXPECT_TRUE(storage->cover_dest().isEmpty());

}

// Regression test: a cover file which didn't need to be scaled replaced the scaled cover of another album with the same filename, which a song organized before used.
TEST_F(OrganizeAlbumCoverTest, PreserveAsIsDoesNotReplaceScaledCoverOfSongOrganizedBefore) {

  AddCoverFile(1000, 800);
  ASSERT_TRUE(QDir(source_dir_.path()).mkpath(u"Other"_s));
  const QString song2_filename = source_dir_.filePath(u"Other/song2.flac"_s);
  ASSERT_TRUE(QFile::copy(song_filename_, song2_filename));
  const QString cover2_filename = source_dir_.filePath(u"Other/cover.jpg"_s);
  QImage cover2(300, 300, QImage::Format_RGB32);
  cover2.fill(Qt::green);
  ASSERT_TRUE(cover2.save(cover2_filename, "JPEG"));
  Song song2 = song_;
  song2.set_url(QUrl::fromLocalFile(song2_filename));
  song2.set_basefilename(u"song2.flac"_s);
  song2.set_album(u"Other album"_s);
  song2.set_art_manual(QUrl::fromLocalFile(cover2_filename));

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.max_size = 500;
  SharedPtr<AlbumCoverStorage> storage = make_shared<AlbumCoverStorage>(destination_dir_.path(), albumcover_options);
  ::Organize *organize = new ::Organize(make_shared<TaskManager>(), tagger_client_, storage, OrganizeFormat(), true, true, true, ::Organize::NewSongInfoList() << ::Organize::NewSongInfo(song_, u"song.flac"_s, false) << ::Organize::NewSongInfo(song2, u"song2.flac"_s, false), QStringList(), false, QString());
  OrganizeFinishedWaiter waiter(organize);
  organize->Start();
  ASSERT_TRUE(waiter.Wait(30000));
  EXPECT_TRUE(waiter.files_with_errors().isEmpty()) << waiter.log().join(u'\n').toStdString();

  EXPECT_EQ(QSize(500, 400), QImageReader(DestinationFilename(u"cover.jpg"_s)).size());
  // The second song gets its cover file embedded instead.
  EXPECT_EQ(QSize(300, 300), EmbeddedCover(DestinationFilename(u"song2.flac"_s)).size());
  EXPECT_TRUE(storage->cover_dest().isEmpty());

}

// Regression test: the cover of a song which was copied, but reported with an error, like when the original could not be removed after moving, was replaced by the cover of another album.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryDoesNotReplaceCoverOfSongCopiedWithError) {

  EmbedCover(300, 200);
  const QString song2_filename = source_dir_.filePath(u"song2.flac"_s);
  ASSERT_TRUE(QFile::copy(song_filename_, song2_filename));
  ASSERT_TRUE(tagger_client_->SaveCoverBlocking(song2_filename, SaveTagCoverData(CreateImageData(200, 300))).success());
  Song song2 = song_;
  song2.set_url(QUrl::fromLocalFile(song2_filename));
  song2.set_basefilename(u"song2.flac"_s);
  song2.set_album(u"Other album"_s);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  SharedPtr<AlbumCoverStorage> storage = make_shared<AlbumCoverStorage>(destination_dir_.path(), albumcover_options);
  storage->set_fail_first_song_after_copy(true);
  ::Organize *organize = new ::Organize(make_shared<TaskManager>(), tagger_client_, storage, OrganizeFormat(), true, true, true, ::Organize::NewSongInfoList() << ::Organize::NewSongInfo(song_, u"song.flac"_s, false) << ::Organize::NewSongInfo(song2, u"song2.flac"_s, false), QStringList(), false, QString());
  OrganizeFinishedWaiter waiter(organize);
  organize->Start();
  ASSERT_TRUE(waiter.Wait(30000));
  EXPECT_EQ(QStringList() << u"song.flac"_s, waiter.files_with_errors());

  // The first song is at the destination, and uses the cover file instead of its embedded cover.
  // The embedded cover of a file which doesn't exist is also empty, so the song must be a file.
  ASSERT_TRUE(QFileInfo(DestinationFilename(u"song.flac"_s)).isFile());
  EXPECT_TRUE(EmbeddedCover(DestinationFilename(u"song.flac"_s)).isNull());
  EXPECT_EQ(QSize(300, 200), QImageReader(DestinationFilename(u"cover.jpg"_s)).size());
  // The second song keeps its embedded cover.
  EXPECT_EQ(QSize(200, 300), EmbeddedCover(DestinationFilename(u"song2.flac"_s)).size());
  EXPECT_FALSE(storage->cover_required());
  EXPECT_TRUE(storage->cover_dest().isEmpty());

}

// Regression test: a scaled cover file which was the only cover of the song was not required, so the song was copied without a cover when the cover could not be copied.
TEST_F(OrganizeAlbumCoverTest, PreserveAsIsRequiresScaledCoverWhichIsOnlyCover) {

  AddCoverFile(1000, 800);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.max_size = 500;
  SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_TRUE(storage->cover_required());
  EXPECT_EQ(u"cover.jpg"_s, QFileInfo(storage->cover_dest()).fileName());

  // A song with an embedded cover doesn't need the cover file.
  EmbedCover(300, 200);
  storage = Organize(albumcover_options, false, QString(), false, u"song2.flac"_s);
  EXPECT_FALSE(storage->cover_required());

}

// Regression test: the covers used by songs organized before were compared by their paths, so the cover could be replaced through a link to its directory.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryDoesNotReplaceCoverOfSongOrganizedBeforeThroughLink) {

  EmbedCover(300, 200);
  const QString song2_filename = source_dir_.filePath(u"song2.flac"_s);
  ASSERT_TRUE(QFile::copy(song_filename_, song2_filename));
  ASSERT_TRUE(tagger_client_->SaveCoverBlocking(song2_filename, SaveTagCoverData(CreateImageData(200, 300))).success());
  Song song2 = song_;
  song2.set_url(QUrl::fromLocalFile(song2_filename));
  song2.set_basefilename(u"song2.flac"_s);
  song2.set_album(u"Other album"_s);
  ASSERT_TRUE(QDir(destination_dir_.path()).mkpath(u"Album"_s));
  // The link must be a directory which the song can be copied through, on Windows QFile::link() creates a shortcut, which is not.
  if (!QFile::link(DestinationFilename(u"Album"_s), DestinationFilename(u"Alias"_s)) || !QFileInfo(DestinationFilename(u"Alias"_s)).isDir()) {
    GTEST_SKIP() << "Links to directories are not supported";
  }

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  SharedPtr<AlbumCoverStorage> storage = make_shared<AlbumCoverStorage>(destination_dir_.path(), albumcover_options);
  ::Organize *organize = new ::Organize(make_shared<TaskManager>(), tagger_client_, storage, OrganizeFormat(), true, true, true, ::Organize::NewSongInfoList() << ::Organize::NewSongInfo(song_, u"Album/song.flac"_s, false) << ::Organize::NewSongInfo(song2, u"Alias/song2.flac"_s, false), QStringList(), false, QString());
  OrganizeFinishedWaiter waiter(organize);
  organize->Start();
  ASSERT_TRUE(waiter.Wait(30000));
  EXPECT_TRUE(waiter.files_with_errors().isEmpty()) << waiter.log().join(u'\n').toStdString();

  EXPECT_EQ(QSize(300, 200), QImageReader(DestinationFilename(u"Album/cover.jpg"_s)).size());
  // The second song keeps its embedded cover.
  EXPECT_EQ(QSize(200, 300), EmbeddedCover(DestinationFilename(u"Album/song2.flac"_s)).size());
  EXPECT_FALSE(storage->cover_required());
  EXPECT_TRUE(storage->cover_dest().isEmpty());

}

// Regression test: a cover file which was the only cover of the song was not required, so the song was copied without a cover when the cover could not be copied.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryRequiresOnlyCoverFile) {

  AddCoverFile(400, 300);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options);

  EXPECT_TRUE(storage->cover_required());
  EXPECT_EQ(u"cover.png"_s, QFileInfo(storage->cover_dest()).fileName());
  // The cover file is at the destination, the song has no other cover.
  EXPECT_EQ(QSize(400, 300), QImageReader(DestinationFilename(u"cover.png"_s)).read().size());

}

// Regression test: on storage without a directory, like MTP devices, the cover file was not copied, so a song with only a cover file had no cover.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryEmbedsCoverOnStorageWithoutDirectory) {

  AddCoverFile(400, 300);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  Organize(albumcover_options, false, QString(), false, u"song.flac"_s, true);

  EXPECT_EQ(QSize(400, 300), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  EXPECT_FALSE(QFile::exists(DestinationFilename(u"cover.png"_s)));

}

// Regression test: the cover file was embedded for storage without a directory which uses the cover file itself, like iPods, so the song needed a temporary copy, and was not copied when that failed.
TEST_F(OrganizeAlbumCoverTest, AlbumDirectoryUsesCoverFileOnStorageWithoutDirectoryWhichUsesCoverFiles) {

  AddCoverFile(400, 300);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  SharedPtr<AlbumCoverStorage> storage = make_shared<AlbumCoverStorage>(destination_dir_.path(), albumcover_options);
  storage->set_without_directory(true);
  storage->set_uses_album_cover_files(true);
  ::Organize *organize = new ::Organize(make_shared<TaskManager>(), tagger_client_, storage, OrganizeFormat(), true, false, true, ::Organize::NewSongInfoList() << ::Organize::NewSongInfo(song_, u"song.flac"_s, false), QStringList(), false, QString());
  OrganizeFinishedWaiter waiter(organize);
  organize->Start();
  ASSERT_TRUE(waiter.Wait(30000));
  EXPECT_TRUE(waiter.files_with_errors().isEmpty()) << waiter.log().join(u'\n').toStdString();

  // The song is copied as it is, with the cover file for the storage.
  // The storage only uses the cover file when copying the album cover is enabled for the job.
  EXPECT_TRUE(storage->albumcover());
  EXPECT_EQ(song_filename_, storage->source());
  EXPECT_EQ(QStringList() << source_dir_.filePath(u"cover.png"_s), storage->cover_sources());
  EXPECT_FALSE(storage->cover_embedded());
  EXPECT_TRUE(EmbeddedCover(DestinationFilename(u"song.flac"_s)).isNull());

}

// Regression test: a song with only a cover file was copied without a cover to storage which only gets the song file, like MTP devices, when the cover was preserved as it is.
TEST_F(OrganizeAlbumCoverTest, PreserveAsIsEmbedsOnlyCoverFileOnStorageWithoutDirectory) {

  AddCoverFile(1000, 800);
  const QByteArray song_data = ReadFile(song_filename_);
  ASSERT_FALSE(song_data.isEmpty());

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options, false, QString(), false, u"song.flac"_s, true);

  EXPECT_EQ(QSize(500, 400), EmbeddedCover(DestinationFilename(u"song.flac"_s)).size());
  EXPECT_TRUE(storage->cover_embedded());
  EXPECT_TRUE(storage->cover_dest().isEmpty());
  // The original song is not changed.
  EXPECT_EQ(song_data, ReadFile(song_filename_));

}

// Regression test: when the scaled cover could not be written, the cover was copied without being scaled, and without an error.
TEST_F(OrganizeAlbumCoverTest, ScaledCoverWriteFailureIsReported) {

  AddCoverFile(1000, 800);

  // The temporary directory for the scaled cover can't be created inside a file, a directory which doesn't exist could be replaced with the root directory.
  const QString temp_filename = source_dir_.filePath(u"temp"_s);
  QFile temp_file(temp_filename);
  ASSERT_TRUE(temp_file.open(QIODevice::WriteOnly));
  temp_file.close();
  const QList<const char*> temp_variables = { "TMPDIR", "TMP", "TEMP" };
  QList<QByteArray> temp_values;
  for (const char *variable : temp_variables) {
    temp_values << qgetenv(variable);
    qputenv(variable, QFile::encodeName(temp_filename));
  }
  const auto restore_temp = qScopeGuard([&temp_variables, &temp_values]() {
    for (qsizetype i = 0; i < temp_variables.count(); ++i) {
      if (temp_values.at(i).isEmpty()) {
        qunsetenv(temp_variables.at(i));
      }
      else {
        qputenv(temp_variables.at(i), temp_values.at(i));
      }
    }
  });

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.max_size = 500;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options, true);

  EXPECT_EQ(QStringList() << u"song.flac"_s, files_with_errors_);
  EXPECT_FALSE(QFile::exists(DestinationFilename(u"song.flac"_s)));
  EXPECT_FALSE(QFile::exists(DestinationFilename(u"cover.png"_s)));

}

// Regression test: when the cover could not be embedded, the song was copied without it, and without an error.
TEST_F(OrganizeAlbumCoverTest, EmbeddingFailureIsReportedAndSongIsNotCopied) {

  // The tag reader can't save a cover in a file which isn't a FLAC file.
  QFile song_file(song_filename_);
  ASSERT_TRUE(song_file.open(QIODevice::WriteOnly | QIODevice::Truncate));
  song_file.write("not a FLAC file");
  song_file.close();
  AddCoverFile(1000, 800);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::Embedded;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options, true);

  EXPECT_EQ(QStringList() << u"song.flac"_s, files_with_errors_);
  EXPECT_TRUE(storage->source().isEmpty());
  EXPECT_FALSE(QFile::exists(DestinationFilename(u"song.flac"_s)));

}

// Regression test: a song in a format which the tag reader can't save album covers in was not copied when the album cover options needed the embedded cover changed.
TEST_F(OrganizeAlbumCoverTest, EmbeddedCopiesCoverFileWhenFormatDoesNotSupportEmbeddedCovers) {

  song_filename_ = source_dir_.filePath(u"song.wv"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.wv"_s, song_filename_));
  song_.set_filetype(Song::FileType::WavPack);
  song_.set_url(QUrl::fromLocalFile(song_filename_));
  song_.set_basefilename(u"song.wv"_s);
  AddCoverFile(400, 300);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::Embedded;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options, false, QString(), false, u"song.wv"_s);

  EXPECT_TRUE(files_with_errors_.isEmpty());
  EXPECT_EQ(song_filename_, storage->source());
  EXPECT_FALSE(storage->cover_embedded());
  EXPECT_EQ(u"cover.png"_s, QFileInfo(storage->cover_dest()).fileName());
  EXPECT_TRUE(QFile::exists(DestinationFilename(u"song.wv"_s)));
  EXPECT_EQ(QSize(400, 300), QImageReader(DestinationFilename(u"cover.png"_s)).size());

}

// A song with only a cover file, in a format which the tag reader can't save album covers in, is copied without a cover to storage which only gets the song file, like MTP devices, the album cover options don't prevent copying it.
TEST_F(OrganizeAlbumCoverTest, EmbeddedCopiesSongWithoutCoverWhenCoverFileCanNotBeEmbeddedOnStorageWithoutDirectory) {

  song_filename_ = source_dir_.filePath(u"song.wv"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.wv"_s, song_filename_));
  song_.set_filetype(Song::FileType::WavPack);
  song_.set_url(QUrl::fromLocalFile(song_filename_));
  song_.set_basefilename(u"song.wv"_s);
  AddCoverFile(400, 300);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  const SharedPtr<AlbumCoverStorage> storage = Organize(albumcover_options, false, QString(), false, u"song.wv"_s, true);

  EXPECT_TRUE(files_with_errors_.isEmpty());
  EXPECT_EQ(song_filename_, storage->source());
  EXPECT_FALSE(storage->cover_required());
  EXPECT_TRUE(QFile::exists(DestinationFilename(u"song.wv"_s)));
  // The device gets the song without a cover, neither as a file nor embedded.
  EXPECT_FALSE(QFile::exists(DestinationFilename(u"cover.png"_s)));
  EXPECT_TRUE(EmbeddedCover(DestinationFilename(u"song.wv"_s)).isNull());

}

// Regression test: a song organized in the collection had the cover file embedded when the destination had another cover with the same filename, so the file in the collection was changed.
TEST_F(OrganizeAlbumCoverTest, PreserveAsIsDoesNotEmbedCoverFileInCollection) {

  AddCoverFile(400, 300);
  QImage existing_cover(400, 400, QImage::Format_RGB32);
  existing_cover.fill(Qt::green);
  ASSERT_TRUE(existing_cover.save(DestinationFilename(u"cover.png"_s), "PNG"));

  const SharedPtr<AlbumCoverStorage> storage = Organize(MusicStorage::AlbumCoverOptions(), false, QString(), false, u"song.flac"_s, false, Song::Source::Collection);

  EXPECT_TRUE(files_with_errors_.isEmpty());
  EXPECT_EQ(song_filename_, storage->source());
  EXPECT_FALSE(storage->cover_embedded());
  EXPECT_TRUE(storage->cover_dest().isEmpty());
  EXPECT_TRUE(EmbeddedCover(DestinationFilename(u"song.flac"_s)).isNull());
  EXPECT_EQ(QSize(400, 400), QImageReader(DestinationFilename(u"cover.png"_s)).size());

}

TEST(OrganizeTest, UniqueFilenames) {

  Organize::UniqueFilenames unique_filenames;
  EXPECT_EQ(u"Artist/Song.mp3"_s, unique_filenames.Make(u"Artist/Song.mp3"_s));
  EXPECT_EQ(u"Artist/Song(2).mp3"_s, unique_filenames.Make(u"Artist/Song.mp3"_s));
  EXPECT_EQ(u"Artist/Song(3).mp3"_s, unique_filenames.Make(u"Artist/Song.mp3"_s));

}

// Filenames which only differ in case are the same file on case-insensitive filesystems.
TEST(OrganizeTest, UniqueFilenamesIgnoresCase) {

  Organize::UniqueFilenames unique_filenames;
  EXPECT_EQ(u"Artist/Song.mp3"_s, unique_filenames.Make(u"Artist/Song.mp3"_s));
  EXPECT_EQ(u"artist/song(2).mp3"_s, unique_filenames.Make(u"artist/song.mp3"_s));
  EXPECT_EQ(u"ARTIST/SONG(3).MP3"_s, unique_filenames.Make(u"ARTIST/SONG.MP3"_s));

}

// Composed and decomposed characters are the same file on filesystems which normalize them.
TEST(OrganizeTest, UniqueFilenamesIgnoresUnicodeNormalization) {

  Organize::UniqueFilenames unique_filenames;
  EXPECT_EQ(u"Caf\u00e9.mp3"_s, unique_filenames.Make(u"Caf\u00e9.mp3"_s));
  EXPECT_EQ(u"Cafe\u0301(2).mp3"_s, unique_filenames.Make(u"Cafe\u0301.mp3"_s));

}

// A number added to a filename can be the filename of another song, which is not used again.
TEST(OrganizeTest, UniqueFilenamesSkipsUsedNumbers) {

  Organize::UniqueFilenames unique_filenames;
  EXPECT_EQ(u"Song(2).mp3"_s, unique_filenames.Make(u"Song(2).mp3"_s));
  EXPECT_EQ(u"Song.mp3"_s, unique_filenames.Make(u"Song.mp3"_s));
  EXPECT_EQ(u"Song(3).mp3"_s, unique_filenames.Make(u"Song.mp3"_s));

}

TEST(OrganizeTest, UniqueFilenamesWithoutExtension) {

  Organize::UniqueFilenames unique_filenames;
  EXPECT_EQ(u"Song"_s, unique_filenames.Make(u"Song"_s));
  EXPECT_EQ(u"Song(2)"_s, unique_filenames.Make(u"Song"_s));

}

// Many songs with the same filename continue with the next number instead of trying all numbers again.
TEST(OrganizeTest, UniqueFilenamesManyDuplicates) {

  Organize::UniqueFilenames unique_filenames;
  EXPECT_EQ(u"01.mp3"_s, unique_filenames.Make(u"01.mp3"_s));
  for (int i = 2; i <= 2000; ++i) {
    ASSERT_EQ(u"01(%1).mp3"_s.arg(i), unique_filenames.Make(u"01.mp3"_s));
  }

}

// When organizing in place, the current files of the songs which are not organized yet are not given to other songs, which would overwrite them.
TEST(OrganizeTest, UniqueFilenamesKeepsFilesOfOtherSongs) {

  const QStringList filenames = QStringList() << u"Song.mp3"_s << u"song.mp3"_s << u"song(2).mp3"_s;
  SongList songs;
  for (const QString &filename : filenames) {
    Song song;
    song.set_url(QUrl::fromLocalFile(u"/music/"_s + filename));
    songs << song;
  }

  Organize::UniqueFilenames unique_filenames(u"/music"_s, songs);
  // Each song can keep its own file.
  EXPECT_EQ(u"Song.mp3"_s, unique_filenames.Make(u"Song.mp3"_s, u"/music/Song.mp3"_s));
  // The second song gets a number, but not the one of the file of the third song.
  EXPECT_EQ(u"song(3).mp3"_s, unique_filenames.Make(u"song.mp3"_s, u"/music/song.mp3"_s));
  EXPECT_EQ(u"song(2).mp3"_s, unique_filenames.Make(u"song(2).mp3"_s, u"/music/song(2).mp3"_s));

}

// The current file of a song stays reserved until it's moved, also after the song got its filename, for example while it's being transcoded.
TEST(OrganizeTest, UniqueFilenamesKeepsFilesUntilReleased) {

  SongList songs;
  for (const QString &filename : QStringList{u"/music/song(2).ogg"_s, u"/other/a.ogg"_s, u"/other/b.ogg"_s}) {
    Song song;
    song.set_url(QUrl::fromLocalFile(filename));
    songs << song;
  }

  Organize::UniqueFilenames unique_filenames(u"/music"_s, songs);
  EXPECT_EQ(u"Other.ogg"_s, unique_filenames.Make(u"Other.ogg"_s, u"/music/song(2).ogg"_s));
  EXPECT_EQ(u"song.ogg"_s, unique_filenames.Make(u"song.ogg"_s, u"/other/a.ogg"_s));
  // The first song is not moved yet, so its file is not used.
  EXPECT_EQ(u"song(3).ogg"_s, unique_filenames.Make(u"song.ogg"_s, u"/other/b.ogg"_s));

  // After it's moved, its filename can be used.
  unique_filenames.Release(u"/music/song(2).ogg"_s);
  EXPECT_EQ(u"song(2).ogg"_s, unique_filenames.Make(u"song(2).ogg"_s));

}

// A song can only keep its own file with the exact same path, a path which only matches ignoring case is the file of another song on case-sensitive filesystems.
TEST(OrganizeTest, UniqueFilenamesOwnFileIsCaseSensitive) {

  SongList songs;
  for (const QString &filename : QStringList{u"/music/Song.mp3"_s, u"/music/song.mp3"_s}) {
    Song song;
    song.set_url(QUrl::fromLocalFile(filename));
    songs << song;
  }

  Organize::UniqueFilenames unique_filenames(u"/music"_s, songs);
  // The first song asks for the file of the second song.
  EXPECT_EQ(u"song(2).mp3"_s, unique_filenames.Make(u"song.mp3"_s, u"/music/Song.mp3"_s));
  // The second song keeps its own file.
  EXPECT_EQ(u"song.mp3"_s, unique_filenames.Make(u"song.mp3"_s, u"/music/song.mp3"_s));

}

// Only changing the case of the filename of a song is allowed when no other song has a file with the same filename ignoring case.
TEST(OrganizeTest, UniqueFilenamesCaseOnlyRename) {

  Song song;
  song.set_url(QUrl::fromLocalFile(u"/music/song.mp3"_s));

  Organize::UniqueFilenames unique_filenames(u"/music"_s, SongList() << song);
  EXPECT_EQ(u"Song.mp3"_s, unique_filenames.Make(u"Song.mp3"_s, u"/music/song.mp3"_s));

}

// Songs which were organized before with numbered filenames keep them, instead of getting another number every time they are organized.
TEST(OrganizeTest, UniqueFilenamesKeepsOwnNumberedFile) {

  SongList songs;
  for (const QString &filename : QStringList{u"/music/Song.mp3"_s, u"/music/Song(2).mp3"_s}) {
    Song song;
    song.set_url(QUrl::fromLocalFile(filename));
    songs << song;
  }

  Organize::UniqueFilenames unique_filenames(u"/music"_s, songs);
  EXPECT_EQ(u"Song.mp3"_s, unique_filenames.Make(u"Song.mp3"_s, u"/music/Song.mp3"_s));
  EXPECT_EQ(u"Song(2).mp3"_s, unique_filenames.Make(u"Song.mp3"_s, u"/music/Song(2).mp3"_s));

}

// A song keeps its own numbered file also when a song with a higher number is organized first.
TEST(OrganizeTest, UniqueFilenamesKeepsOwnNumberedFileInAnyOrder) {

  SongList songs;
  for (const QString &filename : QStringList{u"/music/Song.mp3"_s, u"/music/Song(3).mp3"_s, u"/music/Song(2).mp3"_s}) {
    Song song;
    song.set_url(QUrl::fromLocalFile(filename));
    songs << song;
  }

  Organize::UniqueFilenames unique_filenames(u"/music"_s, songs);
  EXPECT_EQ(u"Song.mp3"_s, unique_filenames.Make(u"Song.mp3"_s, u"/music/Song.mp3"_s));
  EXPECT_EQ(u"Song(3).mp3"_s, unique_filenames.Make(u"Song.mp3"_s, u"/music/Song(3).mp3"_s));
  EXPECT_EQ(u"Song(2).mp3"_s, unique_filenames.Make(u"Song.mp3"_s, u"/music/Song(2).mp3"_s));
  // A new song with the same filename gets the next free number.
  EXPECT_EQ(u"Song(4).mp3"_s, unique_filenames.Make(u"Song.mp3"_s));

}

// Files outside of the destination are not reserved.
TEST(OrganizeTest, UniqueFilenamesIgnoresFilesOutsideRoot) {

  Song song;
  song.set_url(QUrl::fromLocalFile(u"/other/Song.mp3"_s));

  Organize::UniqueFilenames unique_filenames(u"/music"_s, SongList() << song);
  EXPECT_EQ(u"Song.mp3"_s, unique_filenames.Make(u"Song.mp3"_s));

}

// Songs with titles that only differ in case get different filenames.
TEST(OrganizeTest, ComputeNewSongsFilenamesIgnoresCase) {

  OrganizeFormat format;
  format.set_format(u"%title.%extension"_s);

  const QStringList titles = QStringList() << u"Song"_s << u"song"_s;
  SongList songs;
  for (const QString &title : titles) {
    Song song;
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"file:///tmp/"_s + title + u".mp3"_s));
    song.set_basefilename(title + u".mp3"_s);
    songs << song;
  }

  const Organize::NewSongInfoList new_songs_info = OrganizeDialog::ComputeNewSongsFilenames(songs, format, u"mp3"_s);
  ASSERT_EQ(2, new_songs_info.count());
  EXPECT_EQ(u"Song.mp3"_s, new_songs_info[0].new_filename_);
  EXPECT_EQ(u"song(2).mp3"_s, new_songs_info[1].new_filename_);

}

// The innermost collection directory containing the file is used, and none for files outside them.
TEST(OrganizeTest, OriginalRootIsInnermostDirectory) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString root_path = QFileInfo(temp_dir.path()).canonicalFilePath();
  const QString outer_root = root_path + u"/Music"_s;
  const QString inner_root = root_path + u"/Music/Archive"_s;
  ASSERT_TRUE(QDir().mkpath(inner_root + u"/Album"_s));
  ASSERT_TRUE(QDir().mkpath(outer_root + u"/Album"_s));
  ASSERT_TRUE(QDir().mkpath(root_path + u"/Downloads/Album"_s));
  const QStringList filenames = QStringList() << inner_root + u"/Album/01.flac"_s << outer_root + u"/Album/01.flac"_s << root_path + u"/Downloads/Album/01.flac"_s;
  for (const QString &filename : filenames) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.close();
  }

  const QStringList roots = QStringList() << outer_root << inner_root;
  EXPECT_EQ(inner_root, Organize::OriginalRoot(roots, inner_root + u"/Album/01.flac"_s));
  EXPECT_EQ(outer_root, Organize::OriginalRoot(roots, outer_root + u"/Album/01.flac"_s));
  EXPECT_TRUE(Organize::OriginalRoot(roots, root_path + u"/Downloads/Album/01.flac"_s).isEmpty());

}

#ifndef Q_OS_WIN32
// A collection directory linked from inside another collection directory is used for the files in it, not the directory containing the link, which would allow removing the linked directory.
TEST(OrganizeTest, OriginalRootResolvesLinks) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString root_path = QFileInfo(temp_dir.path()).canonicalFilePath();
  const QString library_root = root_path + u"/library"_s;
  const QString external_root = root_path + u"/external/collection"_s;
  ASSERT_TRUE(QDir().mkpath(library_root));
  ASSERT_TRUE(QDir().mkpath(external_root + u"/Album"_s));
  ASSERT_TRUE(QFile::link(root_path + u"/external"_s, library_root + u"/linked"_s));
  QFile file(external_root + u"/Album/01.flac"_s);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.close();

  const QStringList roots = QStringList() << library_root << external_root;
  EXPECT_EQ(external_root, Organize::OriginalRoot(roots, library_root + u"/linked/collection/Album/01.flac"_s));

}
#endif

#ifndef Q_OS_WIN32
// A song which is a link to a file in the outer collection directory gets the root of the link, otherwise moving it could remove the inner collection directory.
TEST(OrganizeTest, OriginalRootOfLinkedSongIsDirectoryOfLink) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString root_path = QFileInfo(temp_dir.path()).canonicalFilePath();
  const QString outer_root = root_path + u"/Music"_s;
  const QString inner_root = root_path + u"/Music/Archive"_s;
  ASSERT_TRUE(QDir().mkpath(inner_root));
  QFile file(outer_root + u"/original.flac"_s);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.close();
  ASSERT_TRUE(QFile::link(outer_root + u"/original.flac"_s, inner_root + u"/01.flac"_s));

  const QStringList roots = QStringList() << outer_root << inner_root;
  EXPECT_EQ(inner_root, Organize::OriginalRoot(roots, inner_root + u"/01.flac"_s));

}
#endif

// Directories which only differ in case are different directories on case-sensitive filesystems.
TEST(OrganizeTest, OriginalRootRespectsCaseSensitiveFilesystem) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString root_path = QFileInfo(temp_dir.path()).canonicalFilePath();
  ASSERT_TRUE(QDir().mkpath(root_path + u"/Music"_s));
  if (QFileInfo::exists(root_path + u"/music"_s)) {
    GTEST_SKIP() << "The filesystem is case-insensitive";
  }
  ASSERT_TRUE(QDir().mkpath(root_path + u"/music/Album"_s));
  QFile file(root_path + u"/music/Album/01.flac"_s);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.close();

  EXPECT_TRUE(Organize::OriginalRoot(QStringList() << root_path + u"/Music"_s, root_path + u"/music/Album/01.flac"_s).isEmpty());

}

}  // namespace

// Regression test: the tracks of a CUE sheet are in one audio file, organizing them copied the whole file for each track, or moved it after the first track, so the other tracks failed and the CUE sheet pointed at nothing.
// They are skipped, and reported once for the audio file.
TEST(OrganizeTest, SkipsTracksOfCueSheet) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString cover_filename = temp_dir.filePath(u"cover.jpg"_s);
  QFile cover_file(cover_filename);
  ASSERT_TRUE(cover_file.open(QIODevice::WriteOnly));
  cover_file.close();

  Organize::NewSongInfoList songs_info;
  for (int track = 1; track <= 2; ++track) {
    Song song;
    song.Init(u"Title %1"_s.arg(track), u"Artist"_s, u"Album"_s, 123);
    song.set_filetype(Song::FileType::FLAC);
    song.set_url(QUrl::fromLocalFile(u"/nonexistent/album.flac"_s));
    song.set_cue_path(u"/nonexistent/album.cue"_s);
    song.set_track(track);
    song.set_art_manual(QUrl::fromLocalFile(cover_filename));
    songs_info << Organize::NewSongInfo(song, u"%1.flac"_s.arg(track), false);
  }
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Other album"_s, 123);
  song.set_filetype(Song::FileType::FLAC);
  song.set_url(QUrl::fromLocalFile(u"/nonexistent/song.flac"_s));
  song.set_art_manual(QUrl::fromLocalFile(cover_filename));
  songs_info << Organize::NewSongInfo(song, u"song.flac"_s, false);

  const SharedPtr<CopyRecordingStorage> storage = make_shared<CopyRecordingStorage>();
  Organize *organize = new Organize(make_shared<TaskManager>(), nullptr, storage, OrganizeFormat(), true, true, false, songs_info, QStringList(), false, QString());
  OrganizeFinishedWaiter waiter(organize);
  organize->Start();

  ASSERT_TRUE(waiter.Wait(10000)) << "Timed out waiting for organizing to finish";
  EXPECT_EQ(QStringList() << u"/nonexistent/song.flac"_s, storage->copied_sources());
  EXPECT_EQ(QStringList() << u"/nonexistent/album.flac"_s, waiter.files_with_errors());
  const QStringList log = waiter.log();
  ASSERT_EQ(1, log.count());
  EXPECT_TRUE(log.first().contains(QDir::toNativeSeparators(u"/nonexistent/album.cue"_s))) << log.first().toStdString();

}
