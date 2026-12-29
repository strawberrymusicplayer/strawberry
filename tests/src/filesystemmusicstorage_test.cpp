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

#include <QtGlobal>

#ifdef Q_OS_UNIX
#  include <sys/stat.h>
#  include <unistd.h>
#endif

#include "gtest_include.h"

#include <QByteArray>
#include <QString>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QUrl>
#include <QTemporaryDir>
#include <QStorageInfo>
#include <QScopeGuard>
#include <QCoreApplication>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStringList>
#include <QImage>
#include <QImageReader>

#include "core/song.h"
#include "core/musicstorage.h"
#include "core/filesystemmusicstorage.h"
#include "utilities/fileutils.h"

using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static,returning-void-expression

namespace {

class FilesystemMusicStorageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(temp_dir_.isValid());
    source_path_ = temp_dir_.filePath(u"source"_s);
    root_path_ = temp_dir_.filePath(u"collection"_s);
    ASSERT_TRUE(QDir().mkpath(source_path_ + u"/Album"_s));
    ASSERT_TRUE(QDir().mkpath(root_path_));
  }

  static bool CreateFile(const QString &filename, const QByteArray &data = QByteArray("data")) {
    QFile file(filename);
    if (!file.open(QIODevice::WriteOnly)) return false;
    const bool success = file.write(data) == data.size();
    file.close();
    return success;
  }

  // Creates a JPEG image, a required cover must be an image.
  static bool CreateImageFile(const QString &filename, const Qt::GlobalColor color = Qt::red) {
    QImage image(10, 10, QImage::Format_RGB32);
    image.fill(color);
    return image.save(filename, "JPEG");
  }

  static QByteArray ReadFile(const QString &filename) {
    QFile file(filename);
    if (!file.open(QIODevice::ReadOnly)) return QByteArray();
    return file.readAll();
  }

  // Moves a song from the source album directory to Artist/Album in the collection, with the given cover.
  bool MoveSong(const QString &filename, const QString &cover_filename, const bool cover_required = false, const bool overwrite = false, const QString &cover_original = QString(), const QByteArray &cover_original_hash = QByteArray()) {
    MusicStorage::CopyJob job;
    job.cover_original_ = cover_original;
    job.cover_original_hash_ = cover_original_hash;
    job.cover_required_ = cover_required;
    job.overwrite_ = overwrite;
    job.source_ = source_path_ + u"/Album/"_s + filename;
    job.original_root_ = source_path_;
    job.destination_ = u"Artist/Album/"_s + filename;
    job.remove_original_ = true;
    job.albumcover_ = true;
    job.cover_source_ = cover_filename;
    job.cover_dest_ = u"Artist/Album/"_s + QFileInfo(cover_filename).fileName();
    FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
    error_text_.clear();
    return storage.CopyToStorage(job, error_text_);
  }

  // The error of the last song moved with MoveSong().
  QString error_text_;
  QTemporaryDir temp_dir_;
  QString source_path_;
  QString root_path_;
};

// Regression test: on Windows, files could not be renamed when the path was longer than 260 characters, so songs could not be copied, replaced or moved to it.
// A dot at the end of a directory name is removed on Windows, so the directory is found with and without it.
TEST_F(FilesystemMusicStorageTest, LongPathAndDirectoryEndingWithDot) {

  const QString long_directory = QString(120, u'a') + u'/' + QString(120, u'b') + u'/' + QString(60, u'c');
  const QStringList directories = QStringList() << long_directory << u"R.E.M./Album."_s << u"R.E.M./"_s + long_directory;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);

  for (const QString &directory : directories) {
    SCOPED_TRACE(directory.toStdString());

    MusicStorage::CopyJob job;
    job.source_ = source_path_ + u"/Album/song.mp3"_s;
    job.destination_ = directory + u"/song.mp3"_s;
    const QString destination = root_path_ + u'/' + job.destination_;
    QString error_text;

    ASSERT_TRUE(CreateFile(job.source_, "copied"));
    EXPECT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();
    EXPECT_EQ(QByteArray("copied"), ReadFile(destination));

    ASSERT_TRUE(CreateFile(job.source_, "replaced"));
    job.overwrite_ = true;
    EXPECT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();
    EXPECT_EQ(QByteArray("replaced"), ReadFile(destination));

    ASSERT_TRUE(CreateFile(job.source_, "moved"));
    job.destination_ = directory + u"/moved.mp3"_s;
    job.overwrite_ = false;
    job.remove_original_ = true;
    EXPECT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();
    EXPECT_EQ(QByteArray("moved"), ReadFile(root_path_ + u'/' + job.destination_));
    EXPECT_FALSE(QFile::exists(job.source_));
  }

}

// Regression test: on Windows, a read-only file was only deleted when it was in a directory which was deleted, not when the file itself was deleted.
TEST_F(FilesystemMusicStorageTest, DeleteRemovesReadOnlyFile) {

  const QString filename = source_path_ + u"/Album/01.flac"_s;
  ASSERT_TRUE(CreateFile(filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFileDevice::ReadOwner | QFileDevice::ReadUser));

  Song song;
  song.set_url(QUrl::fromLocalFile(filename));
  MusicStorage::DeleteJob job;
  job.metadata_ = song;
  job.use_trash_ = false;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  EXPECT_TRUE(storage.DeleteFromStorage(job));
  EXPECT_FALSE(QFileInfo::exists(filename));

}

TEST_F(FilesystemMusicStorageTest, MoveKeepsCoverSharedWithOtherSongs) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/02.flac"_s));
  ASSERT_TRUE(CreateFile(cover_filename));

  ASSERT_TRUE(MoveSong(u"01.flac"_s, cover_filename));

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_FALSE(QFile::exists(source_path_ + u"/Album/01.flac"_s));
  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/cover.jpg"_s));
  // The song left behind still has its cover.
  EXPECT_TRUE(QFile::exists(cover_filename));

}

// Regression test: a song which doesn't exist was found to be the same file as the destination, which doesn't exist either, so it was reported as copied without doing anything, and the song in the collection was changed to the path of a file which never existed.
TEST_F(FilesystemMusicStorageTest, MissingSongFails) {

  for (const bool remove_original : {false, true}) {
    SCOPED_TRACE(remove_original ? "Move" : "Copy");
    bool song_installed = false;
    MusicStorage::CopyJob job;
    job.source_ = source_path_ + u"/Album/missing.flac"_s;
    job.original_root_ = source_path_;
    job.destination_ = u"Artist/Album/missing.flac"_s;
    job.remove_original_ = remove_original;
    job.song_installed_ = [&song_installed]() { song_installed = true; };
    FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
    QString error_text;
    EXPECT_FALSE(storage.CopyToStorage(job, error_text));
    EXPECT_TRUE(error_text.contains(job.source_));
    EXPECT_FALSE(song_installed);
    // No directories are created for it, and the empty directory of the song is not removed.
    EXPECT_FALSE(QFileInfo::exists(root_path_ + u"/Artist"_s));
    EXPECT_TRUE(QFileInfo::exists(source_path_ + u"/Album"_s));
  }

}

TEST_F(FilesystemMusicStorageTest, MoveLastSongRemovesCoverAndDirectory) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateFile(cover_filename));

  ASSERT_TRUE(MoveSong(u"01.flac"_s, cover_filename));

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_FALSE(QFile::exists(cover_filename));
  EXPECT_FALSE(QDir(source_path_ + u"/Album"_s).exists());

}

TEST_F(FilesystemMusicStorageTest, MoveWithRequiredCoverCopiesCover) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateImageFile(cover_filename));

  ASSERT_TRUE(MoveSong(u"01.flac"_s, cover_filename, true));

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/cover.jpg"_s));
  // The cover is still removed with the last song of the directory.
  EXPECT_FALSE(QFile::exists(cover_filename));
  EXPECT_FALSE(QDir(source_path_ + u"/Album"_s).exists());

}

// Regression test: the cover was copied after the song was moved, and copying it could fail, then a song which had its embedded cover removed for the cover file had no cover anymore.
TEST_F(FilesystemMusicStorageTest, MoveWithRequiredCoverWhichCantBeCopiedKeepsOriginal) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  // The cover is an image, so the copy fails because of the missing directory, not because it's not an image.
  ASSERT_TRUE(CreateImageFile(cover_filename));

  MusicStorage::CopyJob job;
  job.source_ = source_path_ + u"/Album/01.flac"_s;
  job.original_root_ = source_path_;
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.remove_original_ = true;
  job.albumcover_ = true;
  job.cover_required_ = true;
  job.cover_source_ = cover_filename;
  // The cover can't be copied to a directory which doesn't exist.
  job.cover_dest_ = u"Artist/Album/Missing/cover.jpg"_s;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;

  EXPECT_FALSE(storage.CopyToStorage(job, error_text));
  EXPECT_FALSE(error_text.isEmpty());
  EXPECT_TRUE(QFile::exists(source_path_ + u"/Album/01.flac"_s));
  EXPECT_FALSE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));

}

// Regression test: the required cover replaced the existing cover before the song was copied, and it was kept when copying the song failed, so the other songs using the cover had another cover.
TEST_F(FilesystemMusicStorageTest, OverwriteWithRequiredCoverRestoresCoverWhenSongCantBeCopied) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s, "new"));
  ASSERT_TRUE(CreateImageFile(cover_filename, Qt::green));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateImageFile(root_path_ + u"/Artist/Album/cover.jpg"_s));
  const QByteArray existing_cover = ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s);
  // A directory in place of the song can't be overwritten with the song.
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album/01.flac/Directory"_s));

  EXPECT_FALSE(MoveSong(u"01.flac"_s, cover_filename, true, true));

  // The song could not be moved, after the cover was replaced, so the cover was restored, and not kept because the cover was rejected.
  EXPECT_TRUE(error_text_.contains(u"Could not move file"_s)) << error_text_.toStdString();
  EXPECT_EQ(QByteArray("new"), ReadFile(source_path_ + u"/Album/01.flac"_s));
  EXPECT_EQ(existing_cover, ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_EQ(QStringList() << u"cover.jpg"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name));

  // A cover which didn't exist is removed again.
  ASSERT_TRUE(QFile::remove(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_FALSE(MoveSong(u"01.flac"_s, cover_filename, true, true));
  EXPECT_TRUE(error_text_.contains(u"Could not move file"_s)) << error_text_.toStdString();
  EXPECT_EQ(QByteArray("new"), ReadFile(source_path_ + u"/Album/01.flac"_s));
  EXPECT_TRUE(QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name).isEmpty());

}

#ifdef Q_OS_UNIX
// Regression test: the song which is overwritten was removed before the new song was copied, so it was lost when copying the song failed, for example when the storage was full.
TEST_F(FilesystemMusicStorageTest, CopyWithOverwriteKeepsDestinationWhenSongCantBeCopied) {

  if (::geteuid() == 0) {
    GTEST_SKIP() << "Files can always be read as root.";
  }

  const QString source_filename = source_path_ + u"/Album/01.flac"_s;
  const QString destination_filename = root_path_ + u"/Artist/Album/01.flac"_s;
  ASSERT_TRUE(CreateFile(source_filename, "new"));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateFile(destination_filename, "old"));
  // A song which can't be read can't be copied.
  ASSERT_TRUE(QFile::setPermissions(source_filename, QFileDevice::Permissions()));
  const auto restore_permissions = qScopeGuard([source_filename]() { QFile::setPermissions(source_filename, QFileDevice::ReadOwner | QFileDevice::WriteOwner); });

  MusicStorage::CopyJob job;
  job.overwrite_ = true;
  job.source_ = source_filename;
  job.destination_ = u"Artist/Album/01.flac"_s;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_FALSE(storage.CopyToStorage(job, error_text));

  EXPECT_EQ(QByteArray("old"), ReadFile(destination_filename));
  EXPECT_EQ(QStringList() << u"01.flac"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name));

}
#endif

// Regression test: an existing cover which was a link was restored as a regular file with the contents of the link target when the song could not be copied.
TEST_F(FilesystemMusicStorageTest, OverwriteWithRequiredCoverRestoresLinkedCoverWhenSongCantBeCopied) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  const QString existing_cover_filename = root_path_ + u"/Artist/Album/cover.jpg"_s;
  const QString link_target_filename = root_path_ + u"/Artist/shared-cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s, "new"));
  ASSERT_TRUE(CreateImageFile(cover_filename, Qt::green));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateImageFile(link_target_filename));
  const QByteArray existing_cover = ReadFile(link_target_filename);
  if (!QFile::link(link_target_filename, existing_cover_filename) || !QFileInfo(existing_cover_filename).isSymbolicLink()) {
    GTEST_SKIP() << "Symbolic links can't be created on the filesystem.";
  }
  // A directory in place of the song can't be overwritten with the song.
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album/01.flac/Directory"_s));

  EXPECT_FALSE(MoveSong(u"01.flac"_s, cover_filename, true, true));

  // The song could not be moved, after the cover was replaced, so the link was restored, and not kept because the cover was rejected.
  EXPECT_TRUE(error_text_.contains(u"Could not move file"_s)) << error_text_.toStdString();
  EXPECT_EQ(QByteArray("new"), ReadFile(source_path_ + u"/Album/01.flac"_s));
  EXPECT_TRUE(QFileInfo(existing_cover_filename).isSymbolicLink());
  EXPECT_EQ(QFileInfo(link_target_filename).canonicalFilePath(), QFileInfo(existing_cover_filename).canonicalFilePath());
  EXPECT_EQ(existing_cover, ReadFile(link_target_filename));
  // The copy of the cover and the temporary link are removed.
  EXPECT_EQ(QStringList() << u"cover.jpg"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name));

}

// Regression test: the existing song was removed for overwriting it before the required cover was copied, so it was lost when copying the cover failed.
TEST_F(FilesystemMusicStorageTest, OverwriteWithRequiredCoverWhichCantBeCopiedKeepsDestination) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s, "new"));
  // The cover is an image, so the copy fails because of the directory in place of the cover, not because it's not an image.
  ASSERT_TRUE(CreateImageFile(cover_filename));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/01.flac"_s, "old"));
  // A directory in place of the cover can't be overwritten with the cover.
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album/cover.jpg/Directory"_s));

  EXPECT_FALSE(MoveSong(u"01.flac"_s, cover_filename, true, true));

  EXPECT_EQ(QByteArray("old"), ReadFile(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_EQ(QByteArray("new"), ReadFile(source_path_ + u"/Album/01.flac"_s));

}

// Regression test: the existing cover was removed before the new cover was copied, so it was lost when copying failed.
TEST_F(FilesystemMusicStorageTest, OverwriteWithRequiredCoverWhichCantBeCopiedKeepsExistingCover) {

  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s, "new"));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/01.flac"_s, "old"));
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/cover.jpg"_s, "old cover"));

  // The cover which doesn't exist can't be copied.
  EXPECT_FALSE(MoveSong(u"01.flac"_s, source_path_ + u"/Album/cover.jpg"_s, true, true));

  EXPECT_EQ(QByteArray("old cover"), ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_EQ(QByteArray("old"), ReadFile(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_EQ(QByteArray("new"), ReadFile(source_path_ + u"/Album/01.flac"_s));
  EXPECT_EQ(QStringList() << u"01.flac"_s << u"cover.jpg"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name));

}

// Regression test: the required cover was copied without checking that it's still an image, it can change after it was checked when preparing it.
TEST_F(FilesystemMusicStorageTest, MoveWithRequiredCoverWhichIsNotAnImageKeepsOriginal) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s, "new"));
  ASSERT_TRUE(CreateFile(cover_filename, "not an image"));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/01.flac"_s, "old"));
  ASSERT_TRUE(CreateImageFile(root_path_ + u"/Artist/Album/cover.jpg"_s));
  const QByteArray existing_cover = ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s);

  EXPECT_FALSE(MoveSong(u"01.flac"_s, cover_filename, true, true));

  EXPECT_EQ(QByteArray("new"), ReadFile(source_path_ + u"/Album/01.flac"_s));
  EXPECT_EQ(QByteArray("old"), ReadFile(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_EQ(existing_cover, ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_EQ(QStringList() << u"01.flac"_s << u"cover.jpg"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name));

  // Also without an existing cover.
  ASSERT_TRUE(QFile::remove(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_FALSE(MoveSong(u"01.flac"_s, cover_filename, true, true));
  EXPECT_EQ(QByteArray("new"), ReadFile(source_path_ + u"/Album/01.flac"_s));
  EXPECT_EQ(QStringList() << u"01.flac"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name));

}

TEST_F(FilesystemMusicStorageTest, OverwriteWithRequiredCoverReplacesExistingCover) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s, "new"));
  ASSERT_TRUE(CreateImageFile(cover_filename, Qt::green));
  const QByteArray new_cover = ReadFile(cover_filename);
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/01.flac"_s, "old"));
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/cover.jpg"_s, "old cover"));

  EXPECT_TRUE(MoveSong(u"01.flac"_s, cover_filename, true, true));

  EXPECT_EQ(new_cover, ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_EQ(QByteArray("new"), ReadFile(root_path_ + u"/Artist/Album/01.flac"_s));
  // The backup of the old cover and the temporary copy are removed.
  EXPECT_EQ(QStringList() << u"01.flac"_s << u"cover.jpg"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name));

}

// Regression test: an existing file which was not an image counted as the required cover.
TEST_F(FilesystemMusicStorageTest, MoveWithRequiredCoverRejectsExistingCoverWhichIsNotAnImage) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  // The cover which is copied is an image, so the song is only rejected for the existing cover.
  ASSERT_TRUE(CreateImageFile(cover_filename));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/cover.jpg"_s, QByteArray()));

  EXPECT_FALSE(MoveSong(u"01.flac"_s, cover_filename, true));

  EXPECT_TRUE(QFile::exists(source_path_ + u"/Album/01.flac"_s));
  EXPECT_FALSE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));

}

// Regression test: a damaged image with a valid header counted as the required cover.
TEST_F(FilesystemMusicStorageTest, MoveWithRequiredCoverRejectsExistingCoverWhichIsDamaged) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  const QString existing_cover_filename = root_path_ + u"/Artist/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  // The cover which is copied is an image, so the song is only rejected for the existing cover.
  ASSERT_TRUE(CreateImageFile(cover_filename));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  QImage image(1000, 800, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(image.save(existing_cover_filename, "JPEG"));
  ASSERT_TRUE(CreateFile(existing_cover_filename, ReadFile(existing_cover_filename).left(300)));
  ASSERT_TRUE(QImageReader(existing_cover_filename).canRead());

  EXPECT_FALSE(MoveSong(u"01.flac"_s, cover_filename, true));

  EXPECT_TRUE(QFile::exists(source_path_ + u"/Album/01.flac"_s));
  EXPECT_FALSE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));

}

// The cover copied with another song of the album is used for the required cover.
TEST_F(FilesystemMusicStorageTest, MoveWithRequiredCoverUsesExistingCover) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/02.flac"_s));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  QImage image(10, 10, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(image.save(root_path_ + u"/Artist/Album/cover.jpg"_s, "JPEG"));
  const QByteArray existing_cover = ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s);
  // The existing cover is the cover of the song, like when it was copied with another song of the album.
  ASSERT_TRUE(CreateFile(cover_filename, existing_cover));

  EXPECT_TRUE(MoveSong(u"01.flac"_s, cover_filename, true));

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_EQ(existing_cover, ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s));

}

// Regression test: an existing cover which was an image counted as the required cover, also when it was another cover, for example one which replaced the cover of the song after the song was prepared for it.
TEST_F(FilesystemMusicStorageTest, MoveWithRequiredCoverRejectsExistingCoverWhichIsOtherCover) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateImageFile(cover_filename, Qt::green));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateImageFile(root_path_ + u"/Artist/Album/cover.jpg"_s));
  const QByteArray existing_cover = ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s);

  EXPECT_FALSE(MoveSong(u"01.flac"_s, cover_filename, true));

  EXPECT_TRUE(error_text_.contains(u"another cover"_s)) << error_text_.toStdString();
  EXPECT_TRUE(QFile::exists(source_path_ + u"/Album/01.flac"_s));
  EXPECT_FALSE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_EQ(existing_cover, ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s));

}

TEST_F(FilesystemMusicStorageTest, MoveLastSongRemovesCoverCopiedByPreviousSong) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/02.flac"_s));
  ASSERT_TRUE(CreateFile(cover_filename));

  // The first song copies the cover, the last song finds the same cover in the destination.
  ASSERT_TRUE(MoveSong(u"01.flac"_s, cover_filename));
  ASSERT_TRUE(MoveSong(u"02.flac"_s, cover_filename));

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_FALSE(QFile::exists(cover_filename));
  EXPECT_FALSE(QDir(source_path_ + u"/Album"_s).exists());

}

// Regression test: when a scaled copy of the cover was copied, the original cover was not removed with the last song, so the directory was not removed.
TEST_F(FilesystemMusicStorageTest, MoveLastSongWithScaledCoverRemovesOriginalCover) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  const QString scaled_cover_filename = temp_dir_.path() + u"/scaled/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateFile(cover_filename, "original cover"));
  ASSERT_TRUE(QDir().mkpath(temp_dir_.path() + u"/scaled"_s));
  ASSERT_TRUE(CreateFile(scaled_cover_filename, "scaled cover"));

  ASSERT_TRUE(MoveSong(u"01.flac"_s, scaled_cover_filename, false, false, cover_filename));

  EXPECT_EQ(QByteArray("scaled cover"), ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_FALSE(QFile::exists(cover_filename));
  EXPECT_FALSE(QDir(source_path_ + u"/Album"_s).exists());
  EXPECT_TRUE(QFile::exists(scaled_cover_filename));

}

// Regression test: the original cover was removed with the last song when a scaled copy of it was copied, also when it was replaced by another cover after it was scaled.
TEST_F(FilesystemMusicStorageTest, MoveLastSongWithScaledCoverKeepsReplacedOriginalCover) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  const QString scaled_cover_filename = temp_dir_.path() + u"/scaled/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateFile(cover_filename, "original cover"));
  const QByteArray cover_original_hash = Utilities::FileSha1(cover_filename);
  ASSERT_FALSE(cover_original_hash.isEmpty());
  ASSERT_TRUE(QDir().mkpath(temp_dir_.path() + u"/scaled"_s));
  ASSERT_TRUE(CreateFile(scaled_cover_filename, "scaled cover"));
  ASSERT_TRUE(CreateFile(cover_filename, "new cover"));

  ASSERT_TRUE(MoveSong(u"01.flac"_s, scaled_cover_filename, false, false, cover_filename, cover_original_hash));

  EXPECT_EQ(QByteArray("scaled cover"), ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_EQ(QByteArray("new cover"), ReadFile(cover_filename));

  // The original cover which is not replaced is removed.
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(MoveSong(u"01.flac"_s, scaled_cover_filename, false, true, cover_filename, Utilities::FileSha1(cover_filename)));
  EXPECT_FALSE(QFile::exists(cover_filename));
  EXPECT_FALSE(QDir(source_path_ + u"/Album"_s).exists());

}

#ifdef Q_OS_UNIX
// Regression test: when overwriting, a required cover was copied again when the destination already had it, which needs space for the copies, and could fail when the storage was nearly full.
TEST_F(FilesystemMusicStorageTest, OverwriteWithRequiredCoverKeepsSameCover) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  const QString existing_cover_filename = root_path_ + u"/Artist/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s, "new"));
  ASSERT_TRUE(CreateImageFile(cover_filename));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/01.flac"_s, "old"));
  ASSERT_TRUE(QFile::copy(cover_filename, existing_cover_filename));
  struct stat cover_stat_before {};
  ASSERT_EQ(0, ::stat(QFile::encodeName(existing_cover_filename).constData(), &cover_stat_before));

  EXPECT_TRUE(MoveSong(u"01.flac"_s, cover_filename, true, true));

  EXPECT_EQ(QByteArray("new"), ReadFile(root_path_ + u"/Artist/Album/01.flac"_s));
  // The cover is the same file, it was not replaced by a copy.
  struct stat cover_stat_after {};
  ASSERT_EQ(0, ::stat(QFile::encodeName(existing_cover_filename).constData(), &cover_stat_after));
  EXPECT_EQ(cover_stat_before.st_ino, cover_stat_after.st_ino);
  EXPECT_EQ(QStringList() << u"01.flac"_s << u"cover.jpg"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name));

}
#endif

// Regression test: the cover embedded in the song instead of copied as a file was not removed with the last song, so the directory was not removed.
TEST_F(FilesystemMusicStorageTest, MoveLastSongWithEmbeddedCoverRemovesOriginalCover) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateFile(cover_filename));

  MusicStorage::CopyJob job;
  job.source_ = source_path_ + u"/Album/01.flac"_s;
  job.original_root_ = source_path_;
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.remove_original_ = true;
  job.albumcover_ = true;
  job.cover_source_ = cover_filename;
  job.cover_embedded_ = true;
  job.cover_embedded_hash_ = Utilities::FileSha1(cover_filename);
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  ASSERT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_FALSE(QFile::exists(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_FALSE(QFile::exists(cover_filename));
  EXPECT_FALSE(QDir(source_path_ + u"/Album"_s).exists());

}

// Regression test: the original cover was removed with the last song when it was embedded, also when it was replaced by another cover after it was embedded.
TEST_F(FilesystemMusicStorageTest, MoveLastSongWithEmbeddedCoverKeepsReplacedCover) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateFile(cover_filename, "embedded cover"));

  MusicStorage::CopyJob job;
  job.source_ = source_path_ + u"/Album/01.flac"_s;
  job.original_root_ = source_path_;
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.remove_original_ = true;
  job.albumcover_ = true;
  job.cover_source_ = cover_filename;
  job.cover_embedded_ = true;
  job.cover_embedded_hash_ = Utilities::FileSha1(cover_filename);
  ASSERT_FALSE(job.cover_embedded_hash_.isEmpty());
  ASSERT_TRUE(CreateFile(cover_filename, "new cover"));
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  ASSERT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_FALSE(QFile::exists(source_path_ + u"/Album/01.flac"_s));
  EXPECT_EQ(QByteArray("new cover"), ReadFile(cover_filename));

}

// Regression test: when the cover source was a scaled copy, copying a song to another filename in its own directory replaced the original cover with the scaled copy.
TEST_F(FilesystemMusicStorageTest, CopyWithScaledCoverDoesNotReplaceOriginalCover) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  const QString scaled_cover_filename = temp_dir_.path() + u"/scaled/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateFile(cover_filename, "original cover"));
  ASSERT_TRUE(QDir().mkpath(temp_dir_.path() + u"/scaled"_s));
  ASSERT_TRUE(CreateFile(scaled_cover_filename, "scaled cover"));

  MusicStorage::CopyJob job;
  job.source_ = source_path_ + u"/Album/01.flac"_s;
  job.destination_ = u"Album/02.flac"_s;
  job.overwrite_ = true;
  job.albumcover_ = true;
  job.cover_source_ = scaled_cover_filename;
  job.cover_original_ = cover_filename;
  job.cover_dest_ = u"Album/cover.jpg"_s;
  FilesystemMusicStorage storage(Song::Source::Collection, source_path_);
  QString error_text;
  ASSERT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  EXPECT_TRUE(QFile::exists(source_path_ + u"/Album/02.flac"_s));
  EXPECT_EQ(QByteArray("original cover"), ReadFile(cover_filename));

}

TEST_F(FilesystemMusicStorageTest, MoveLastSongKeepsCoverWhenDestinationHasOtherCover) {

  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateFile(cover_filename, QByteArray("source cover")));

  // The destination already has another cover with the same filename, which is not overwritten.
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/cover.jpg"_s, QByteArray("destination cover")));

  ASSERT_TRUE(MoveSong(u"01.flac"_s, cover_filename));

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_EQ(QByteArray("destination cover"), ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s));
  // The cover was not copied, so it's kept.
  EXPECT_EQ(QByteArray("source cover"), ReadFile(cover_filename));

}

TEST_F(FilesystemMusicStorageTest, MoveTranscodedRemovesOriginal) {

  // The source is the transcoded temporary file, the original is removed instead of it.
  const QString transcode_path = temp_dir_.filePath(u"cache/organize"_s);
  ASSERT_TRUE(QDir().mkpath(transcode_path));
  const QString transcoded_filename = transcode_path + u"/01.mp3"_s;
  const QString original_filename = source_path_ + u"/Album/01.flac"_s;
  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(transcoded_filename, QByteArray("transcoded")));
  ASSERT_TRUE(CreateFile(original_filename, QByteArray("original")));
  ASSERT_TRUE(CreateFile(cover_filename));

  MusicStorage::CopyJob job;
  job.source_ = transcoded_filename;
  job.original_source_ = original_filename;
  job.original_root_ = source_path_;
  job.destination_ = u"Artist/Album/01.mp3"_s;
  job.remove_original_ = true;
  job.albumcover_ = true;
  job.cover_source_ = cover_filename;
  job.cover_dest_ = u"Artist/Album/cover.jpg"_s;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  ASSERT_TRUE(storage.CopyToStorage(job, error_text));

  EXPECT_EQ(QByteArray("transcoded"), ReadFile(root_path_ + u"/Artist/Album/01.mp3"_s));
  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_FALSE(QFile::exists(original_filename));
  // The directory of the original is removed, not the directory of the transcoded file.
  EXPECT_FALSE(QDir(source_path_ + u"/Album"_s).exists());
  EXPECT_TRUE(QDir(transcode_path).exists());

}

TEST_F(FilesystemMusicStorageTest, MoveKeepsCoverOutsideSongDirectory) {

  // A cover in the cache is shared with all the songs of the album.
  const QString cache_path = temp_dir_.filePath(u"cache"_s);
  ASSERT_TRUE(QDir().mkpath(cache_path));
  const QString cover_filename = cache_path + u"/0123456789abcdef.jpg"_s;
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s));
  ASSERT_TRUE(CreateFile(cover_filename));

  ASSERT_TRUE(MoveSong(u"01.flac"_s, cover_filename));

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/0123456789abcdef.jpg"_s));
  EXPECT_TRUE(QFile::exists(cover_filename));

}

TEST_F(FilesystemMusicStorageTest, MoveInSameDirectoryWithOverwriteKeepsCover) {

  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  const QString cover_filename = root_path_ + u"/Artist/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/01.flac"_s));
  ASSERT_TRUE(CreateFile(cover_filename));

  // The cover is already the cover in the destination directory, overwriting it would remove it.
  MusicStorage::CopyJob job;
  job.source_ = root_path_ + u"/Artist/Album/01.flac"_s;
  job.destination_ = u"Artist/Album/01 Title.flac"_s;
  job.remove_original_ = true;
  job.overwrite_ = true;
  job.albumcover_ = true;
  job.cover_source_ = cover_filename;
  job.cover_dest_ = u"Artist/Album/cover.jpg"_s;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  ASSERT_TRUE(storage.CopyToStorage(job, error_text));

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/01 Title.flac"_s));
  EXPECT_TRUE(QFile::exists(cover_filename));

}

TEST_F(FilesystemMusicStorageTest, MoveRemovesEmptyDirectoriesUpToOriginalRoot) {

  // Reorganizing inside the collection directory removes the old empty directories, but not the collection directory itself, or the empty directories above it.
  ASSERT_TRUE(QDir(source_path_).removeRecursively());
  const QString original_filename = root_path_ + u"/Old Artist/Old Album/01.flac"_s;
  ASSERT_TRUE(QDir().mkpath(QFileInfo(original_filename).path()));
  ASSERT_TRUE(CreateFile(original_filename));

  MusicStorage::CopyJob job;
  job.source_ = original_filename;
  job.original_root_ = root_path_;
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.remove_original_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  ASSERT_TRUE(storage.CopyToStorage(job, error_text));

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_FALSE(QDir(root_path_ + u"/Old Artist"_s).exists());
  EXPECT_TRUE(QDir(root_path_).exists());

  // Moving the last song out of the collection directory leaves the collection directory and the empty directories above it.
  const QString destination_path = temp_dir_.filePath(u"destination"_s);
  ASSERT_TRUE(QDir().mkpath(destination_path));
  MusicStorage::CopyJob job_out;
  job_out.source_ = root_path_ + u"/Artist/Album/01.flac"_s;
  job_out.original_root_ = root_path_;
  job_out.destination_ = u"01.flac"_s;
  job_out.remove_original_ = true;
  FilesystemMusicStorage storage_out(Song::Source::Collection, destination_path);
  ASSERT_TRUE(storage_out.CopyToStorage(job_out, error_text));

  EXPECT_TRUE(QFile::exists(destination_path + u"/01.flac"_s));
  EXPECT_FALSE(QDir(root_path_ + u"/Artist"_s).exists());
  EXPECT_TRUE(QDir(root_path_).exists());
  EXPECT_TRUE(QDir(temp_dir_.path()).exists());

}

TEST_F(FilesystemMusicStorageTest, MoveWithoutOriginalRootKeepsDirectories) {

  // A file outside the collection and device directories, like one in the downloads directory, doesn't remove any directories.
  const QString original_filename = source_path_ + u"/Album/01.flac"_s;
  ASSERT_TRUE(CreateFile(original_filename));

  MusicStorage::CopyJob job;
  job.source_ = original_filename;
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.remove_original_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  ASSERT_TRUE(storage.CopyToStorage(job, error_text));

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_FALSE(QFile::exists(original_filename));
  EXPECT_TRUE(QDir(source_path_ + u"/Album"_s).exists());

}

#ifndef Q_OS_WIN32
TEST_F(FilesystemMusicStorageTest, MoveKeepsDirectoryOutsideOriginalRootLinkedFromInside) {

  // The album directory is outside the source root, but linked from inside it, so it's not removed.
  const QString external_path = temp_dir_.filePath(u"external"_s);
  ASSERT_TRUE(QDir().mkpath(external_path + u"/Album"_s));
  ASSERT_TRUE(QFile::link(external_path, source_path_ + u"/linked"_s));
  const QString original_filename = source_path_ + u"/linked/Album/01.flac"_s;
  ASSERT_TRUE(CreateFile(original_filename));

  MusicStorage::CopyJob job;
  job.source_ = original_filename;
  job.original_root_ = source_path_;
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.remove_original_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  ASSERT_TRUE(storage.CopyToStorage(job, error_text));

  EXPECT_TRUE(QFile::exists(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_FALSE(QFile::exists(external_path + u"/Album/01.flac"_s));
  EXPECT_TRUE(QDir(external_path + u"/Album"_s).exists());

}
#endif

// A song moved to another filesystem is copied, then the original is removed.
TEST_F(FilesystemMusicStorageTest, MoveToOtherFilesystem) {

  QTemporaryDir other_temp_dir(u"/dev/shm/strawberry_test-XXXXXX"_s);
  if (!other_temp_dir.isValid() || QStorageInfo(other_temp_dir.path()).rootPath() == QStorageInfo(root_path_).rootPath()) {
    GTEST_SKIP() << "No other filesystem for the source.";
  }

  const QString source_path = other_temp_dir.filePath(u"Album"_s);
  ASSERT_TRUE(QDir().mkpath(source_path));
  ASSERT_TRUE(CreateFile(source_path + u"/01.flac"_s, QByteArray("song data")));
  const QFile::Permissions permissions = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser | QFile::ReadGroup;
  ASSERT_TRUE(QFile::setPermissions(source_path + u"/01.flac"_s, permissions));
  // Not all permissions are supported on all platforms, so compare with the permissions the source has.
  const QFile::Permissions source_permissions = QFile::permissions(source_path + u"/01.flac"_s);

  MusicStorage::CopyJob job;
  job.source_ = source_path + u"/01.flac"_s;
  job.original_root_ = other_temp_dir.path();
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.remove_original_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  ASSERT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  EXPECT_EQ(QByteArray("song data"), ReadFile(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_EQ(source_permissions, QFile::permissions(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_FALSE(QFile::exists(source_path + u"/01.flac"_s));
  EXPECT_FALSE(QFileInfo::exists(source_path));
  // No temporary file of the copy is left.
  EXPECT_EQ(QStringList() << u"01.flac"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot));

}

// A link on the same filesystem as the destination is renamed, also when the file it links to is on another filesystem, it's not replaced with a copy of the file.
TEST_F(FilesystemMusicStorageTest, MoveLinkToFileOnOtherFilesystem) {

  QTemporaryDir other_temp_dir(u"/dev/shm/strawberry_test-XXXXXX"_s);
  if (!other_temp_dir.isValid() || QStorageInfo(other_temp_dir.path()).rootPath() == QStorageInfo(root_path_).rootPath()) {
    GTEST_SKIP() << "No other filesystem for the linked file.";
  }

  const QString target_filename = other_temp_dir.filePath(u"01.flac"_s);
  ASSERT_TRUE(CreateFile(target_filename, QByteArray("song data")));
  ASSERT_TRUE(QFile::link(target_filename, source_path_ + u"/Album/01.flac"_s));

  MusicStorage::CopyJob job;
  job.source_ = source_path_ + u"/Album/01.flac"_s;
  job.original_root_ = source_path_;
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.remove_original_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  ASSERT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  const QFileInfo dest_fileinfo(root_path_ + u"/Artist/Album/01.flac"_s);
  EXPECT_TRUE(dest_fileinfo.isSymLink());
  EXPECT_EQ(target_filename, dest_fileinfo.symLinkTarget());
  EXPECT_TRUE(QFile::exists(target_filename));
  EXPECT_FALSE(QFileInfo(source_path_ + u"/Album/01.flac"_s).isSymLink());

}

// A copied song and its cover are copied to temporary files which are renamed, the source is kept, and no temporary file is left.
TEST_F(FilesystemMusicStorageTest, CopyKeepsSourceAndPermissions) {

  const QString filename = source_path_ + u"/Album/01.flac"_s;
  const QString cover_filename = source_path_ + u"/Album/cover.jpg"_s;
  ASSERT_TRUE(CreateFile(filename, QByteArray("song data")));
  ASSERT_TRUE(CreateFile(cover_filename, QByteArray("cover data")));
  const QFile::Permissions permissions = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser | QFile::ReadGroup;
  ASSERT_TRUE(QFile::setPermissions(filename, permissions));
  // Not all permissions are supported on all platforms, so compare with the permissions the source has.
  const QFile::Permissions source_permissions = QFile::permissions(filename);

  MusicStorage::CopyJob job;
  job.source_ = filename;
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.albumcover_ = true;
  job.cover_source_ = cover_filename;
  job.cover_dest_ = u"Artist/Album/cover.jpg"_s;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  ASSERT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  EXPECT_EQ(QByteArray("song data"), ReadFile(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_EQ(source_permissions, QFile::permissions(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_EQ(QByteArray("cover data"), ReadFile(root_path_ + u"/Artist/Album/cover.jpg"_s));
  EXPECT_TRUE(QFile::exists(filename));
  EXPECT_TRUE(QFile::exists(cover_filename));
  EXPECT_EQ(QStringList() << u"01.flac"_s << u"cover.jpg"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name));

  // Copying again doesn't replace the copy.
  ASSERT_TRUE(CreateFile(filename, QByteArray("other song data")));
  EXPECT_FALSE(storage.CopyToStorage(job, error_text));
  EXPECT_EQ(QByteArray("song data"), ReadFile(root_path_ + u"/Artist/Album/01.flac"_s));

}

// The filename is made from the tags, so it can be as long as the filesystem allows, the temporary file for copying it must not have a longer name.
TEST_F(FilesystemMusicStorageTest, CopyLongFilename) {

  const QString filename = source_path_ + u"/Album/01.flac"_s;
  ASSERT_TRUE(CreateFile(filename, QByteArray("song data")));
  // 250 bytes, the names are limited to 255 bytes on most filesystems.
  const QString long_filename = QString(80, QChar(0x97F3)) + u"long.flac"_s + QString(1, u'x');
  ASSERT_EQ(250, long_filename.toUtf8().size());

  MusicStorage::CopyJob job;
  job.source_ = filename;
  job.destination_ = u"Artist/Album/"_s + long_filename;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  ASSERT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  EXPECT_EQ(QByteArray("song data"), ReadFile(root_path_ + u"/Artist/Album/"_s + long_filename));
  EXPECT_EQ(QStringList() << long_filename, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot));

}

// When the song can't be renamed, and it's copied instead, but the original can't be removed, the copy is removed, and the original is kept.
TEST_F(FilesystemMusicStorageTest, MoveFromReadOnlyDirectoryKeepsOriginal) {

  const QString filename = source_path_ + u"/Album/01.flac"_s;
  ASSERT_TRUE(CreateFile(filename, QByteArray("song data")));
  const QString album_path = source_path_ + u"/Album"_s;
  const QFile::Permissions album_permissions = QFile::permissions(album_path);
  ASSERT_TRUE(QFile::setPermissions(album_path, QFile::ReadOwner | QFile::ExeOwner | QFile::ReadUser | QFile::ExeUser));
  const auto restore_permissions = qScopeGuard([&album_path, album_permissions]() { QFile::setPermissions(album_path, album_permissions); });
  {
    QFile file(album_path + u"/test"_s);
    if (file.open(QIODevice::WriteOnly)) {
      file.remove();
      GTEST_SKIP() << "The directory is still writable, the test is running as root.";
    }
  }

  MusicStorage::CopyJob job;
  job.source_ = filename;
  job.original_root_ = source_path_;
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.remove_original_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_FALSE(storage.CopyToStorage(job, error_text));

  EXPECT_EQ(QByteArray("song data"), ReadFile(filename));
  EXPECT_EQ(QStringList(), QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot));

}

// Regression test: the song which is overwritten was replaced by the copy of the song before the original was removed, so it was lost when the original could not be removed, and the copy was removed again.
TEST_F(FilesystemMusicStorageTest, MoveWithOverwriteFromReadOnlyDirectoryKeepsDestination) {

  const QString filename = source_path_ + u"/Album/01.flac"_s;
  const QString destination_filename = root_path_ + u"/Artist/Album/01.flac"_s;
  ASSERT_TRUE(CreateFile(filename, QByteArray("new")));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateFile(destination_filename, QByteArray("old")));
  const QString album_path = source_path_ + u"/Album"_s;
  const QFile::Permissions album_permissions = QFile::permissions(album_path);
  ASSERT_TRUE(QFile::setPermissions(album_path, QFile::ReadOwner | QFile::ExeOwner | QFile::ReadUser | QFile::ExeUser));
  const auto restore_permissions = qScopeGuard([&album_path, album_permissions]() { QFile::setPermissions(album_path, album_permissions); });
  {
    QFile file(album_path + u"/test"_s);
    if (file.open(QIODevice::WriteOnly)) {
      file.remove();
      GTEST_SKIP() << "The directory is still writable, the test is running as root.";
    }
  }

  MusicStorage::CopyJob job;
  job.source_ = filename;
  job.original_root_ = source_path_;
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.remove_original_ = true;
  job.overwrite_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_FALSE(storage.CopyToStorage(job, error_text));

  EXPECT_EQ(QByteArray("new"), ReadFile(filename));
  EXPECT_EQ(QByteArray("old"), ReadFile(destination_filename));
  EXPECT_EQ(QStringList() << u"01.flac"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot));

}

// A song is never moved over an existing file, also not over a link to a file which doesn't exist, which is not seen as an existing destination before moving.
TEST_F(FilesystemMusicStorageTest, MoveDoesNotReplaceExistingLink) {

#ifdef Q_OS_WIN
  GTEST_SKIP() << "QFile::link() creates a shortcut with the .lnk suffix on Windows, not a link at the destination.";
#endif

  const QString filename = source_path_ + u"/Album/01.flac"_s;
  ASSERT_TRUE(CreateFile(filename, QByteArray("song data")));
  const QString dest_filename = root_path_ + u"/Artist/Album/01.flac"_s;
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(QFile::link(temp_dir_.filePath(u"missing.flac"_s), dest_filename));

  MusicStorage::CopyJob job;
  job.source_ = filename;
  job.original_root_ = source_path_;
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.remove_original_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_FALSE(storage.CopyToStorage(job, error_text));

  EXPECT_EQ(QByteArray("song data"), ReadFile(filename));
  EXPECT_TRUE(QFileInfo(dest_filename).isSymLink());
  EXPECT_EQ(QStringList() << u"01.flac"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot));

}

// On a case-sensitive filesystem, a destination which only differs in case is another file, which is overwritten.
TEST_F(FilesystemMusicStorageTest, MoveWithOverwriteReplacesFileWithOtherCase) {

  // Only the case of a file in the collection directory is changed, since directories above it can be on other filesystems.
  ASSERT_TRUE(CreateFile(root_path_ + u"/case"_s));
  if (QFile::exists(root_path_ + u"/CASE"_s)) {
    GTEST_SKIP() << "The filesystem is not case-sensitive.";
  }
  ASSERT_TRUE(QFile::remove(root_path_ + u"/case"_s));

  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/Song.flac"_s, QByteArray("new data")));
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/song.flac"_s, QByteArray("old data")));

  MusicStorage::CopyJob job;
  job.source_ = root_path_ + u"/Artist/Album/Song.flac"_s;
  job.original_root_ = root_path_;
  job.destination_ = u"Artist/Album/song.flac"_s;
  job.overwrite_ = true;
  job.remove_original_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  EXPECT_EQ(QByteArray("new data"), ReadFile(root_path_ + u"/Artist/Album/song.flac"_s));
  EXPECT_EQ(QStringList() << u"song.flac"_s, QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot));

}

// A destination which is a link to the same file under another name is overwritten.
TEST_F(FilesystemMusicStorageTest, MoveWithOverwriteReplacesHardLinkToSameFile) {

#ifndef Q_OS_UNIX
  GTEST_SKIP() << "Hard links are created with link().";
#else
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/01.flac"_s, QByteArray("song data")));
  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_EQ(0, ::link(QFile::encodeName(source_path_ + u"/Album/01.flac"_s).constData(), QFile::encodeName(root_path_ + u"/Artist/Album/01.flac"_s).constData()));

  MusicStorage::CopyJob job;
  job.source_ = source_path_ + u"/Album/01.flac"_s;
  job.original_root_ = source_path_;
  job.destination_ = u"Artist/Album/01.flac"_s;
  job.overwrite_ = true;
  job.remove_original_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  EXPECT_EQ(QByteArray("song data"), ReadFile(root_path_ + u"/Artist/Album/01.flac"_s));
  EXPECT_FALSE(QFile::exists(source_path_ + u"/Album/01.flac"_s));
#endif

}

#ifdef Q_OS_UNIX
// The source is a link to the destination, so the destination is the file itself, it's not removed for overwriting.
TEST_F(FilesystemMusicStorageTest, MoveLinkToItsTargetKeepsFile) {

  ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
  ASSERT_TRUE(CreateFile(root_path_ + u"/Artist/Album/song.flac"_s, QByteArray("song data")));
  ASSERT_TRUE(QFile::link(root_path_ + u"/Artist/Album/song.flac"_s, root_path_ + u"/Artist/Album/link.flac"_s));

  MusicStorage::CopyJob job;
  job.source_ = root_path_ + u"/Artist/Album/link.flac"_s;
  job.original_root_ = root_path_;
  job.destination_ = u"Artist/Album/song.flac"_s;
  job.overwrite_ = true;
  job.remove_original_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_TRUE(storage.CopyToStorage(job, error_text));

  EXPECT_EQ(QByteArray("song data"), ReadFile(root_path_ + u"/Artist/Album/song.flac"_s));
  EXPECT_FALSE(QFileInfo(root_path_ + u"/Artist/Album/song.flac"_s).isSymLink());

}
#endif

#ifdef Q_OS_UNIX
// Hard links which only differ in case on a case-sensitive filesystem, Song.flac is the source and song.flac the destination.
class FilesystemMusicStorageHardLinkWithOtherCaseTest : public FilesystemMusicStorageTest {
 protected:
  void SetUp() override {
    FilesystemMusicStorageTest::SetUp();
    // Only the case of a file in the collection directory is changed, since directories above it can be on other filesystems.
    ASSERT_TRUE(CreateFile(root_path_ + u"/case"_s));
    if (QFile::exists(root_path_ + u"/CASE"_s)) {
      GTEST_SKIP() << "The filesystem is not case-sensitive.";
    }
    ASSERT_TRUE(QFile::remove(root_path_ + u"/case"_s));
    ASSERT_TRUE(QDir().mkpath(root_path_ + u"/Artist/Album"_s));
    ASSERT_TRUE(CreateFile(SourceFilename(), QByteArray("song data")));
    ASSERT_EQ(0, ::link(QFile::encodeName(SourceFilename()).constData(), QFile::encodeName(DestinationFilename()).constData()));
  }

  QString SourceFilename() const { return root_path_ + u"/Artist/Album/Song.flac"_s; }
  QString DestinationFilename() const { return root_path_ + u"/Artist/Album/song.flac"_s; }

  bool CopySong(const bool remove_original, const bool overwrite) {
    MusicStorage::CopyJob job;
    job.source_ = SourceFilename();
    job.original_root_ = root_path_;
    job.destination_ = u"Artist/Album/song.flac"_s;
    job.overwrite_ = overwrite;
    job.remove_original_ = remove_original;
    FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
    QString error_text;
    return storage.CopyToStorage(job, error_text);
  }

  static ino_t Inode(const QString &filename) {
    struct stat file_stat {};
    if (::stat(QFile::encodeName(filename).constData(), &file_stat) != 0) return 0;
    return file_stat.st_ino;
  }

  QStringList AlbumEntries() const {
    return QDir(root_path_ + u"/Artist/Album"_s).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
  }
};

// Regression test: the hard links were taken as the same directory entry, so copying reported success without copying.
TEST_F(FilesystemMusicStorageHardLinkWithOtherCaseTest, CopyWithoutOverwriteFails) {

  EXPECT_FALSE(CopySong(false, false));

}

// Regression test: the hard links were taken as the same directory entry, so the destination was left linked to the source.
TEST_F(FilesystemMusicStorageHardLinkWithOtherCaseTest, CopyWithOverwriteReplacesDestination) {

  EXPECT_TRUE(CopySong(false, true));

  EXPECT_EQ(QByteArray("song data"), ReadFile(DestinationFilename()));
  EXPECT_NE(Inode(SourceFilename()), Inode(DestinationFilename()));

}

// Regression test: the hard links were taken as the same directory entry, so the source was not moved.
TEST_F(FilesystemMusicStorageHardLinkWithOtherCaseTest, MoveWithOverwriteReplacesDestination) {

  EXPECT_TRUE(CopySong(true, true));

  EXPECT_EQ(QByteArray("song data"), ReadFile(DestinationFilename()));
  EXPECT_EQ(QStringList() << u"song.flac"_s, AlbumEntries());

}

// Regression test: the directory can be searched but not read, so it was not found that the hard links are separate entries, and copying reported success without copying.
TEST_F(FilesystemMusicStorageHardLinkWithOtherCaseTest, CopyFailsWhenDirectoryCanNotBeRead) {

  if (::geteuid() == 0) {
    GTEST_SKIP() << "Root can read the directory.";
  }

  const QString album_path = root_path_ + u"/Artist/Album"_s;
  ASSERT_EQ(0, ::chmod(QFile::encodeName(album_path).constData(), S_IWUSR | S_IXUSR));
  const auto restore_permissions = qScopeGuard([album_path]() { ::chmod(QFile::encodeName(album_path).constData(), S_IRWXU); });

  EXPECT_FALSE(CopySong(false, true));

  EXPECT_EQ(Inode(SourceFilename()), Inode(DestinationFilename()));

}

// The cover is not removed for overwriting when it can't be found whether the destination is the cover itself.
TEST_F(FilesystemMusicStorageHardLinkWithOtherCaseTest, CopyFailsWhenCoverDirectoryCanNotBeRead) {

  if (::geteuid() == 0) {
    GTEST_SKIP() << "Root can read the directory.";
  }

  const QString album_path = root_path_ + u"/Artist/Album"_s;
  ASSERT_TRUE(CreateFile(album_path + u"/Cover.jpg"_s, QByteArray("cover data")));
  ASSERT_EQ(0, ::link(QFile::encodeName(album_path + u"/Cover.jpg"_s).constData(), QFile::encodeName(album_path + u"/cover.jpg"_s).constData()));
  ASSERT_TRUE(CreateFile(source_path_ + u"/Album/other.flac"_s));
  ASSERT_EQ(0, ::chmod(QFile::encodeName(album_path).constData(), S_IWUSR | S_IXUSR));
  const auto restore_permissions = qScopeGuard([album_path]() { ::chmod(QFile::encodeName(album_path).constData(), S_IRWXU); });

  MusicStorage::CopyJob job;
  job.source_ = source_path_ + u"/Album/other.flac"_s;
  job.destination_ = u"Artist/Album/other.flac"_s;
  job.overwrite_ = true;
  job.albumcover_ = true;
  job.cover_source_ = album_path + u"/Cover.jpg"_s;
  job.cover_dest_ = u"Artist/Album/cover.jpg"_s;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_FALSE(storage.CopyToStorage(job, error_text));

  EXPECT_EQ(Inode(album_path + u"/Cover.jpg"_s), Inode(album_path + u"/cover.jpg"_s));

}

// Hard links in directories which only differ in case are separate entries, also when the filenames are the same.
TEST_F(FilesystemMusicStorageHardLinkWithOtherCaseTest, CopyWithOverwriteReplacesHardLinkInDirectoryWithOtherCase) {

  const QString other_album_path = root_path_ + u"/artist/album"_s;
  ASSERT_TRUE(QDir().mkpath(other_album_path));
  ASSERT_EQ(0, ::link(QFile::encodeName(SourceFilename()).constData(), QFile::encodeName(other_album_path + u"/Song.flac"_s).constData()));

  MusicStorage::CopyJob job;
  job.source_ = SourceFilename();
  job.destination_ = u"artist/album/Song.flac"_s;
  job.overwrite_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  EXPECT_EQ(QByteArray("song data"), ReadFile(other_album_path + u"/Song.flac"_s));
  EXPECT_NE(Inode(SourceFilename()), Inode(other_album_path + u"/Song.flac"_s));

}
#endif

// The tests of case-insensitive filesystems run in a case-insensitive directory given by this environment variable.
// FilesystemMusicStorageTest.CaseInsensitiveFilesystem runs them on a case-insensitive tmpfs, mounted in a user and mount namespace, so it doesn't need root.
constexpr char kCaseInsensitiveDirEnv[] = "STRAWBERRY_TEST_CASE_INSENSITIVE_DIR";
#ifdef Q_OS_LINUX
// Printed by the script which sets up the case-insensitive filesystem, before it runs the tests.
constexpr char kCaseInsensitiveSetupMarker[] = "STRAWBERRY_TEST_CASE_INSENSITIVE_SETUP_COMPLETE";
#endif

class FilesystemMusicStorageCaseInsensitiveTest : public FilesystemMusicStorageTest {
 protected:
  void SetUp() override {
    const QString case_insensitive_path = qEnvironmentVariable(kCaseInsensitiveDirEnv);
    if (case_insensitive_path.isEmpty()) {
      GTEST_SKIP() << "Runs on a case-insensitive filesystem from FilesystemMusicStorageTest.CaseInsensitiveFilesystem.";
    }
    // The files are created in a directory of their own, which is removed afterwards, so nothing else in the directory is changed.
    case_insensitive_temp_dir_ = std::make_unique<QTemporaryDir>(case_insensitive_path + u"/strawberry_test-XXXXXX"_s);
    ASSERT_TRUE(case_insensitive_temp_dir_->isValid());
    root_path_ = case_insensitive_temp_dir_->path();
    ASSERT_TRUE(QDir().mkpath(root_path_ + u"/the artist/the album"_s));
    ASSERT_TRUE(CreateFile(root_path_ + u"/the artist/the album/01 song.flac"_s, QByteArray("song data")));
    ASSERT_TRUE(CreateFile(root_path_ + u"/the artist/the album/cover.jpg"_s, QByteArray("cover data")));
    // Make sure the directory really is case-insensitive.
    ASSERT_TRUE(QFile::exists(root_path_ + u"/THE ARTIST/THE ALBUM/01 SONG.FLAC"_s));
  }

  // Organizes the song to the same path, where only the case is changed.
  bool OrganizeWithOtherCase(const bool remove_original, const bool overwrite = true, const QString &destination = u"The Artist/The Album/01 Song.flac"_s, const QString &source = u"the artist/the album/01 song.flac"_s, const QString &cover_destination = u"The Artist/The Album/Cover.jpg"_s) {
    MusicStorage::CopyJob job;
    job.source_ = root_path_ + u'/' + source;
    job.original_root_ = root_path_;
    job.destination_ = destination;
    job.overwrite_ = overwrite;
    job.remove_original_ = remove_original;
    job.albumcover_ = true;
    job.cover_source_ = root_path_ + u"/the artist/the album/cover.jpg"_s;
    job.cover_dest_ = cover_destination;
    FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
    QString error_text;
    const bool success = storage.CopyToStorage(job, error_text);
    EXPECT_TRUE(error_text.isEmpty()) << error_text.toStdString();
    return success;
  }

  QStringList AlbumEntries() const {
    return QDir(root_path_ + u"/the artist/the album"_s).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
  }

#ifdef Q_OS_UNIX
  // Returns true when hard links can be created in the directory, which is not possible on all case-insensitive filesystems, for example FAT.
  bool CanCreateHardLinks() const {
    const QString probe_filename = root_path_ + u"/hard-link-probe"_s;
    const QString probe_link_filename = root_path_ + u"/hard-link-probe-link"_s;
    if (!CreateFile(probe_filename)) return false;
    const bool success = ::link(QFile::encodeName(probe_filename).constData(), QFile::encodeName(probe_link_filename).constData()) == 0;
    QFile::remove(probe_link_filename);
    QFile::remove(probe_filename);
    return success;
  }

  // Returns true when symbolic links can be created in the directory, which is not possible on all case-insensitive filesystems, for example FAT.
  bool CanCreateSymbolicLinks() const {
    const QString probe_link_filename = root_path_ + u"/symbolic-link-probe"_s;
    const bool success = QFile::link(root_path_ + u"/the artist"_s, probe_link_filename);
    QFile::remove(probe_link_filename);
    return success;
  }
#endif

  std::unique_ptr<QTemporaryDir> case_insensitive_temp_dir_;
};

// Regression test: the destination was removed for overwriting, which was the song itself, and then it could not be moved.
TEST_F(FilesystemMusicStorageCaseInsensitiveTest, MoveChangingOnlyCaseKeepsSong) {

  EXPECT_TRUE(OrganizeWithOtherCase(true));

  EXPECT_EQ(QByteArray("song data"), ReadFile(root_path_ + u"/The Artist/The Album/01 Song.flac"_s));
  EXPECT_EQ(QByteArray("cover data"), ReadFile(root_path_ + u"/The Artist/The Album/cover.jpg"_s));
  QStringList entries = AlbumEntries();
  // The song has the new name.
  // Regression test: rename() does nothing on a case-insensitive filesystem on Linux, since both names are the same file, so the song kept the old name.
  EXPECT_TRUE(entries.contains(u"01 Song.flac"_s)) << entries.join(u", "_s).toStdString();
  for (QString &entry : entries) entry = entry.toLower();
  EXPECT_EQ(QStringList() << u"01 song.flac"_s << u"cover.jpg"_s, entries);

}

// Regression test: only the case of the directories changes, the filename is the same.
TEST_F(FilesystemMusicStorageCaseInsensitiveTest, MoveChangingOnlyCaseOfDirectoriesKeepsSong) {

  EXPECT_TRUE(OrganizeWithOtherCase(true, true, u"The Artist/The Album/01 song.flac"_s));

  EXPECT_EQ(QByteArray("song data"), ReadFile(root_path_ + u"/The Artist/The Album/01 song.flac"_s));
  EXPECT_EQ(2, AlbumEntries().count());

}

// The destination is the song itself, so it's not a file which would be overwritten.
TEST_F(FilesystemMusicStorageCaseInsensitiveTest, MoveChangingOnlyCaseWithoutOverwrite) {

  EXPECT_TRUE(OrganizeWithOtherCase(true, false));

  EXPECT_EQ(QByteArray("song data"), ReadFile(root_path_ + u"/The Artist/The Album/01 Song.flac"_s));
  EXPECT_EQ(2, AlbumEntries().count());

}

// Regression test: the destination was removed for overwriting, which was the song itself.
TEST_F(FilesystemMusicStorageCaseInsensitiveTest, CopyChangingOnlyCaseKeepsSong) {

  EXPECT_TRUE(OrganizeWithOtherCase(false));

  EXPECT_EQ(QByteArray("song data"), ReadFile(root_path_ + u"/the artist/the album/01 song.flac"_s));
  EXPECT_EQ(QByteArray("cover data"), ReadFile(root_path_ + u"/the artist/the album/cover.jpg"_s));
  EXPECT_EQ(QStringList() << u"01 song.flac"_s << u"cover.jpg"_s, AlbumEntries());

}

// Regression test: the source has another case than the name in the directory, and the destination has the same case, so the destination was taken as another file and removed for overwriting.
TEST_F(FilesystemMusicStorageCaseInsensitiveTest, MoveWithSourceInOtherCaseKeepsSong) {

  EXPECT_TRUE(OrganizeWithOtherCase(true, true, u"the artist/the album/01 song.flac"_s, u"The Artist/The Album/01 Song.flac"_s));

  EXPECT_EQ(QByteArray("song data"), ReadFile(root_path_ + u"/the artist/the album/01 song.flac"_s));
  EXPECT_EQ(2, AlbumEntries().count());

}

// Regression test: copying the song to itself returned before the cover was copied.
TEST_F(FilesystemMusicStorageCaseInsensitiveTest, CopyChangingOnlyCaseCopiesCover) {

  EXPECT_TRUE(OrganizeWithOtherCase(false, false, u"The Artist/The Album/01 Song.flac"_s, u"the artist/the album/01 song.flac"_s, u"The Artist/The Album/folder.jpg"_s));

  EXPECT_EQ(QByteArray("song data"), ReadFile(root_path_ + u"/the artist/the album/01 song.flac"_s));
  EXPECT_EQ(QByteArray("cover data"), ReadFile(root_path_ + u"/the artist/the album/folder.jpg"_s));
  EXPECT_EQ(QStringList() << u"01 song.flac"_s << u"cover.jpg"_s << u"folder.jpg"_s, AlbumEntries());

}

#ifdef Q_OS_UNIX
// Regression test: a case-insensitive directory can contain a case-sensitive directory, the hard links in it were taken as the same entry, since the case of the directory changes, so copying reported success without copying.
TEST_F(FilesystemMusicStorageCaseInsensitiveTest, CopyToHardLinkInCaseSensitiveDirectory) {

  if (!CanCreateHardLinks()) {
    GTEST_SKIP() << "Hard links can't be created on the filesystem.";
  }

  const QString album_path = root_path_ + u"/Album"_s;
  ASSERT_TRUE(QDir().mkpath(album_path));
  // The casefold flag can only be removed from an empty directory.
  if (QProcess::execute(u"chattr"_s, QStringList() << u"-F"_s << album_path) != 0) {
    GTEST_SKIP() << "The casefold flag could not be removed.";
  }
  ASSERT_TRUE(CreateFile(album_path + u"/Song.flac"_s, QByteArray("song data")));
  ASSERT_EQ(0, ::link(QFile::encodeName(album_path + u"/Song.flac"_s).constData(), QFile::encodeName(album_path + u"/song.flac"_s).constData()));

  MusicStorage::CopyJob job;
  job.source_ = album_path + u"/Song.flac"_s;
  job.destination_ = u"album/song.flac"_s;
  job.overwrite_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  struct stat source_stat {};
  struct stat destination_stat {};
  ASSERT_EQ(0, ::stat(QFile::encodeName(album_path + u"/Song.flac"_s).constData(), &source_stat));
  ASSERT_EQ(0, ::stat(QFile::encodeName(album_path + u"/song.flac"_s).constData(), &destination_stat));
  EXPECT_NE(source_stat.st_ino, destination_stat.st_ino);

}
#endif

// Regression test: the paths were compared case-insensitively by Qt first, which doesn't find that "ß" and "SS" are the same, which Linux does, so the song was removed for overwriting.
TEST_F(FilesystemMusicStorageCaseInsensitiveTest, MoveToNameWithOtherCaseFoldingKeepsSong) {

  ASSERT_TRUE(CreateFile(root_path_ + u"/the artist/the album/Straße.flac"_s, QByteArray("other song data")));
  if (!QFile::exists(root_path_ + u"/the artist/the album/STRASSE.flac"_s)) {
    GTEST_SKIP() << "The filesystem doesn't fold \"ß\" to \"SS\".";
  }

  MusicStorage::CopyJob job;
  job.source_ = root_path_ + u"/the artist/the album/Straße.flac"_s;
  job.original_root_ = root_path_;
  job.destination_ = u"the artist/the album/STRASSE.flac"_s;
  job.overwrite_ = true;
  job.remove_original_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  EXPECT_EQ(QByteArray("other song data"), ReadFile(root_path_ + u"/the artist/the album/STRASSE.flac"_s));
  const QStringList entries = AlbumEntries();
  EXPECT_EQ(3, entries.count());
  EXPECT_TRUE(entries.contains(u"STRASSE.flac"_s)) << entries.join(u", "_s).toStdString();

}

#ifdef Q_OS_UNIX
// Regression test: the link was taken as the song itself, since the link and the song are the same file, and the name of the link in another case is not in the directory, so the song was replaced by the link.
TEST_F(FilesystemMusicStorageCaseInsensitiveTest, MoveLinkInOtherCaseToItsTargetKeepsSong) {

  if (!CanCreateSymbolicLinks()) {
    GTEST_SKIP() << "Symbolic links can't be created on the filesystem.";
  }

  const QString album_path = root_path_ + u"/the artist/the album"_s;
  ASSERT_TRUE(QFile::link(album_path + u"/01 song.flac"_s, album_path + u"/link.flac"_s));

  MusicStorage::CopyJob job;
  job.source_ = album_path + u"/LINK.flac"_s;
  job.original_root_ = root_path_;
  job.destination_ = u"the artist/the album/01 song.flac"_s;
  job.remove_original_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  storage.CopyToStorage(job, error_text);

  EXPECT_EQ(QByteArray("song data"), ReadFile(album_path + u"/01 song.flac"_s));
  EXPECT_FALSE(QFileInfo(album_path + u"/01 song.flac"_s).isSymLink());

}

// Regression test: the hard link was taken as the song itself, since the name of the hard link in another case is not in the directory, so copying reported success without copying.
TEST_F(FilesystemMusicStorageCaseInsensitiveTest, CopyToHardLinkInOtherCaseWithoutOverwriteFails) {

  if (!CanCreateHardLinks()) {
    GTEST_SKIP() << "Hard links can't be created on the filesystem.";
  }

  const QString album_path = root_path_ + u"/the artist/the album"_s;
  ASSERT_EQ(0, ::link(QFile::encodeName(album_path + u"/01 song.flac"_s).constData(), QFile::encodeName(album_path + u"/backup.flac"_s).constData()));

  MusicStorage::CopyJob job;
  job.source_ = album_path + u"/01 song.flac"_s;
  job.destination_ = u"the artist/the album/BACKUP.flac"_s;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_FALSE(storage.CopyToStorage(job, error_text));

}

// Regression test: the hard link was taken as the song itself, so it was not replaced by a copy.
TEST_F(FilesystemMusicStorageCaseInsensitiveTest, CopyToHardLinkInOtherCaseWithOverwriteReplacesIt) {

  if (!CanCreateHardLinks()) {
    GTEST_SKIP() << "Hard links can't be created on the filesystem.";
  }

  const QString album_path = root_path_ + u"/the artist/the album"_s;
  ASSERT_EQ(0, ::link(QFile::encodeName(album_path + u"/01 song.flac"_s).constData(), QFile::encodeName(album_path + u"/backup.flac"_s).constData()));

  MusicStorage::CopyJob job;
  job.source_ = album_path + u"/01 song.flac"_s;
  job.destination_ = u"the artist/the album/BACKUP.flac"_s;
  job.overwrite_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_TRUE(storage.CopyToStorage(job, error_text)) << error_text.toStdString();

  struct stat song_stat {};
  struct stat backup_stat {};
  ASSERT_EQ(0, ::stat(QFile::encodeName(album_path + u"/01 song.flac"_s).constData(), &song_stat));
  ASSERT_EQ(0, ::stat(QFile::encodeName(album_path + u"/BACKUP.flac"_s).constData(), &backup_stat));
  EXPECT_NE(song_stat.st_ino, backup_stat.st_ino);
  EXPECT_EQ(QByteArray("song data"), ReadFile(album_path + u"/BACKUP.flac"_s));

}

// With hard links, it can't be found which entry a name is, when Qt doesn't find that it only differs in case, then the job fails instead of taking it as the song itself.
TEST_F(FilesystemMusicStorageCaseInsensitiveTest, CopyToHardLinkWithOtherCaseFoldingFails) {

  if (!CanCreateHardLinks()) {
    GTEST_SKIP() << "Hard links can't be created on the filesystem.";
  }

  const QString album_path = root_path_ + u"/the artist/the album"_s;
  ASSERT_EQ(0, ::link(QFile::encodeName(album_path + u"/01 song.flac"_s).constData(), QFile::encodeName(album_path + u"/Straße.flac"_s).constData()));
  if (!QFile::exists(album_path + u"/STRASSE.flac"_s)) {
    GTEST_SKIP() << "The filesystem doesn't fold \"ß\" to \"SS\".";
  }

  MusicStorage::CopyJob job;
  job.source_ = album_path + u"/01 song.flac"_s;
  job.destination_ = u"the artist/the album/STRASSE.flac"_s;
  job.overwrite_ = true;
  FilesystemMusicStorage storage(Song::Source::Collection, root_path_);
  QString error_text;
  EXPECT_FALSE(storage.CopyToStorage(job, error_text));
  EXPECT_FALSE(error_text.isEmpty());

  EXPECT_EQ(QByteArray("song data"), ReadFile(album_path + u"/01 song.flac"_s));

}
#endif

// Runs the tests of case-insensitive filesystems on a case-insensitive tmpfs, which Linux supports since 6.13, in a user and mount namespace.
TEST_F(FilesystemMusicStorageTest, CaseInsensitiveFilesystem) {

#ifdef Q_OS_LINUX
  const QString mount_path = temp_dir_.filePath(u"case-insensitive"_s);
  ASSERT_TRUE(QDir().mkpath(mount_path));
  // The tmpfs is only mounted in the namespace, so it's gone when the process in it exits.
  // A directory is case-insensitive when it's empty and the casefold flag is set on it.
  // The marker is printed when the case-insensitive filesystem is set up, after that, a failure or a crash of the tests fails this test instead of skipping it.
  const QString script = u"mount -t tmpfs -o casefold tmpfs \"$1\" && mkdir \"$1/music\" && chattr +F \"$1/music\" || exit 77\n"_s
                         u"echo %2\n"_s
                         u"%1=\"$1/music\" exec \"$2\" --gtest_color=no --gtest_repeat=1 --gtest_filter=FilesystemMusicStorageCaseInsensitiveTest.*"_s.arg(QLatin1String(kCaseInsensitiveDirEnv), QLatin1String(kCaseInsensitiveSetupMarker));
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
  EXPECT_TRUE(output.contains("[  PASSED  ] 12 tests.")) << output.toStdString();
#else
  GTEST_SKIP() << "Case-insensitive tmpfs is only supported on Linux.";
#endif

}

}  // namespace
