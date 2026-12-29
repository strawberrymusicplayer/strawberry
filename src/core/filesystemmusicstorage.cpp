/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QtGlobal>

#include <optional>
#include <utility>
#include <filesystem>
#include <system_error>
#include <cstdio>
#include <cerrno>

#ifdef Q_OS_UNIX
#  include <sys/stat.h>
#  include <fcntl.h>
#  include <unistd.h>
#endif

#ifdef Q_OS_WIN
#  include <windows.h>
#endif

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QByteArray>
#include <QIODevice>
#include <QString>
#include <QStringList>
#include <QList>
#include <QStorageInfo>
#include <QTemporaryFile>
#include <QImageReader>

#include "core/logging.h"
#include "utilities/fileutils.h"
#include "musicstorage.h"

#include "filesystemmusicstorage.h"

using namespace Qt::Literals::StringLiterals;

namespace {

std::filesystem::path FilesystemPath(const QString &filename) {
#ifdef Q_OS_WIN
  return std::filesystem::path(Utilities::LongNativePath(filename).toStdWString());
#else
  return std::filesystem::path(QFile::encodeName(filename).toStdString());
#endif
}

// Renames the file, without copying it when it can't be renamed, like QFile::rename() does, which writes to the destination directly.
bool RenameFile(const QString &source, const QString &destination) {

  // A rename which only changes the case of the filename needs QFile::rename(), which handles case insensitive filesystems, it's in the same directory, so it's not copied.
  if (source.compare(destination, Qt::CaseInsensitive) == 0) {
    return QFile::rename(source, destination);
  }

  // An existing destination is not replaced, also one created by another process at the same time, so the renames are atomic, and fail when the destination exists.
#ifdef Q_OS_WIN
  const QString source_path = Utilities::LongNativePath(source);
  const QString destination_path = Utilities::LongNativePath(destination);
  return ::MoveFileExW(reinterpret_cast<const wchar_t*>(source_path.utf16()), reinterpret_cast<const wchar_t*>(destination_path.utf16()), 0) != 0;
#else
  const QByteArray source_path = QFile::encodeName(source);
  const QByteArray destination_path = QFile::encodeName(destination);
#  if defined(Q_OS_LINUX) && defined(RENAME_NOREPLACE)
  if (::renameat2(AT_FDCWD, source_path.constData(), AT_FDCWD, destination_path.constData(), RENAME_NOREPLACE) == 0) return true;
  // EINVAL when the filesystem doesn't support it.
  if (errno != EINVAL) return false;
#  endif
#  if defined(Q_OS_DARWIN) && defined(RENAME_EXCL)
  if (::renameatx_np(AT_FDCWD, source_path.constData(), AT_FDCWD, destination_path.constData(), RENAME_EXCL) == 0) return true;
  if (errno != ENOTSUP) return false;
#  endif
  // A link fails when the destination exists, and a symbolic link is linked, not the file it links to.
  if (::linkat(AT_FDCWD, source_path.constData(), AT_FDCWD, destination_path.constData(), 0) == 0) {
    if (::unlink(source_path.constData()) != 0) {
      ::unlink(destination_path.constData());
      return false;
    }
    return true;
  }
  // The filesystem doesn't support links, for example some network and FUSE filesystems, then the file is renamed instead of copying it.
  // The destination is created as an empty file first, which fails when anything exists there, also a link, then it's replaced by the rename, so a file created by another process at the same time is never replaced.
  if (errno != EPERM && errno != EOPNOTSUPP && errno != ENOSYS) return false;
  const int destination_fd = ::open(destination_path.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (destination_fd == -1) return false;
  ::close(destination_fd);
  if (::rename(source_path.constData(), destination_path.constData()) != 0) {
    ::unlink(destination_path.constData());
    return false;
  }
  return true;
#endif

}

// Returns a filename in the directory of the destination which isn't used, for renaming a file to.
// It's the name of a temporary file, which is removed again, RenameFile() doesn't replace a file created with the name in the meantime.
QString UnusedTemporaryFilename(const QString &destination) {

  QTemporaryFile temporary_file(QFileInfo(destination).absolutePath() + u"/.strawberry-XXXXXX"_s);

  return temporary_file.open() ? temporary_file.fileName() : QString();

}

// Renames the file to another name of the same directory entry, which changes the case of the name, when the filesystem keeps the case of the new name.
// QFile::rename() fails for names which Qt doesn't find to only differ in case, and RenameFile() fails since the destination exists.
// When the file can't be renamed to the destination, or back to the source, the temporary name it has is set in left_filename, otherwise it's empty.
bool RenameToSameEntry(const QString &source, const QString &destination, QString &left_filename) {

  left_filename.clear();

#ifdef Q_OS_UNIX
  // rename() does nothing when both names are the same file, like on case-insensitive filesystems on Linux and BSD, so the name would keep its case.
  // The file is renamed to a temporary name first, then to the destination, like QFile::rename() does on Linux, the destination name is not used after the first rename.
  const QString temporary_filename = UnusedTemporaryFilename(destination);
  if (temporary_filename.isEmpty() || !RenameFile(source, temporary_filename)) return false;
  if (RenameFile(temporary_filename, destination)) return true;
  if (!RenameFile(temporary_filename, source)) {
    // errno is read first, since logging can change it.
    const int error = errno;
    qLog(Error) << "Could not rename" << temporary_filename << "back to" << source << qt_error_string(error);
    left_filename = temporary_filename;
  }
  return false;
#else
  return QFile::rename(source, destination);
#endif

}

// Renames the file to the destination, and replaces an existing file there in one step, so the destination is the old or the new file, also when it's interrupted.
bool RenameFileReplacing(const QString &source, const QString &destination) {

#ifdef Q_OS_WIN
  const QString source_path = Utilities::LongNativePath(source);
  const QString destination_path = Utilities::LongNativePath(destination);
  return ::MoveFileExW(reinterpret_cast<const wchar_t*>(source_path.utf16()), reinterpret_cast<const wchar_t*>(destination_path.utf16()), MOVEFILE_REPLACE_EXISTING) != 0;
#else
  return ::rename(QFile::encodeName(source).constData(), QFile::encodeName(destination).constData()) == 0;
#endif

}

// Copies the file to a hidden temporary file in the directory of the destination, and returns the name of the temporary file, or an empty string when the copy fails.
// With require_image, the copy also fails when it's not an image, the copy is checked, since the source can change after it was checked.
QString StageFileCopy(const QString &source, const QString &destination, const bool require_image = false) {

  QFile source_file(source);
  if (!source_file.open(QIODevice::ReadOnly)) return QString();

  // QTemporaryFile::rename() renames without checking the destination when the filesystem doesn't support links.
  // QTemporaryFile keeps the file open until it's destroyed, also after close(), and on Windows an open file can't be renamed, so it's destroyed before renaming, and the temporary file is removed by the caller when renaming fails.
  QString temporary_filename;
  {
    // The destination filename can be as long as the filesystem allows, so the temporary file has a short name, it's hidden in case it's left when copying is interrupted.
    QTemporaryFile destination_file(QFileInfo(destination).absolutePath() + u"/.strawberry-XXXXXX"_s);
    if (!destination_file.open()) return QString();

    // Getting the filename creates the temporary file in the directory if it's unnamed.
    temporary_filename = destination_file.fileName();
    if (temporary_filename.isEmpty()) {
      destination_file.remove();
      return QString();
    }

    // The copy is also written to the storage before it's renamed, so a deferred write error, for example on a network filesystem, fails the copy, and the original is not removed when moving.
    if (!Utilities::CopyFileContents(&source_file, &destination_file)) {
      destination_file.remove();
      return QString();
    }

    // The temporary file is only kept when the copy is complete, it's removed by the destructor otherwise, also when remove() above fails because flushing the file failed again.
    destination_file.setAutoRemove(false);

    // The permissions are set before the copy is renamed, so it doesn't have other permissions at the destination, they're read from the open source file, so they're not lost or mixed with those of another file when it's removed or replaced while copying.
    // Some filesystems, like FAT, exFAT and CIFS, can't set them, then the copy has the permissions of the filesystem, like QFile::copy() does.
    const std::optional<QFileDevice::Permissions> permissions = Utilities::FilePermissions(source_file);
    if (!permissions.has_value()) {
      qLog(Warning) << "Could not read the permissions of" << source;
    }
    else if (!destination_file.setPermissions(permissions.value())) {
      qLog(Warning) << "Could not set the permissions of" << destination << destination_file.errorString();
    }
  }

  if (require_image && QImageReader(temporary_filename).read().isNull()) {
    qLog(Error) << source << "is not an image";
    Utilities::RemoveFileAlsoReadOnly(temporary_filename);
    return QString();
  }

  return temporary_filename;

}

// Copies the file to a temporary file in the destination directory, which is renamed to the destination when it's complete, so an interrupted copy doesn't leave a partial file at the destination.
// QFile::copy() copies to the destination directly on Windows.
// The temporary file is renamed with RenameFile(), which doesn't replace an existing file, also one created while copying, then the copy fails, and the temporary file is removed.
bool CopyFileStaged(const QString &source, const QString &destination, const bool require_image = false) {

  const QString temporary_filename = StageFileCopy(source, destination, require_image);
  if (temporary_filename.isEmpty()) return false;

  if (!RenameFile(temporary_filename, destination)) {
    Utilities::RemoveFileAlsoReadOnly(temporary_filename);
    return false;
  }

  return true;

}

// Replaces the existing destination with a copy of the source.
// The existing destination is kept until the copy is complete, then it's replaced by the copy in one step.
// When the filesystem doesn't support that, it's renamed to a backup, which is renamed back when the copy can't be renamed to the destination.
bool ReplaceFileStaged(const QString &source, const QString &destination, const bool require_image = false) {

  // Only a file is replaced, a directory would be renamed to the backup, and not removed.
  if (!QFileInfo(destination).isFile()) return false;

  const QString temporary_filename = StageFileCopy(source, destination, require_image);
  if (temporary_filename.isEmpty()) return false;

  // The copy replaces the destination in one step where the filesystem supports it, so the destination is the old or the new file, also when it's interrupted.
  if (RenameFileReplacing(temporary_filename, destination)) return true;

  // Otherwise the destination is renamed to a backup first, which is only done for a file, the destination can have been replaced by a directory in the meantime.
  if (!QFileInfo(destination).isFile()) {
    Utilities::RemoveFileAlsoReadOnly(temporary_filename);
    return false;
  }

  const QString backup_filename = UnusedTemporaryFilename(destination);
  if (backup_filename.isEmpty() || !RenameFile(destination, backup_filename)) {
    Utilities::RemoveFileAlsoReadOnly(temporary_filename);
    return false;
  }

  // The destination can have been replaced by a directory again after it was checked, which is renamed back, it could not be removed as the backup.
  if (!QFileInfo(backup_filename).isFile()) {
    if (!RenameFile(backup_filename, destination)) {
      qLog(Error) << "Could not restore" << destination << "from" << backup_filename;
    }
    Utilities::RemoveFileAlsoReadOnly(temporary_filename);
    return false;
  }

  if (!RenameFile(temporary_filename, destination)) {
    if (!RenameFile(backup_filename, destination)) {
      qLog(Error) << "Could not restore" << destination << "from" << backup_filename;
    }
    Utilities::RemoveFileAlsoReadOnly(temporary_filename);
    return false;
  }

  if (!Utilities::RemoveFileAlsoReadOnly(backup_filename)) {
    qLog(Warning) << "Could not remove" << backup_filename;
  }

  return true;

}

// QFile::rename() writes the file to the destination itself when the destination is on another filesystem, so when that is interrupted, for example by quitting, a partial file is left at the destination.
// The file is only renamed on the same filesystem, otherwise it's copied to a temporary file which is renamed when it's complete, then the original is removed.
// Returns true if a file can be renamed from one directory to the other, they're in the same mount, and on Unix on the same device, since for example Btrfs subvolumes in the same mount are different devices.
bool CanRename(const QString &source_path, const QString &destination_path) {

  if (QStorageInfo(source_path).rootPath() != QStorageInfo(destination_path).rootPath()) return false;

#ifdef Q_OS_UNIX
  struct stat source_stat {};
  struct stat destination_stat {};
  if (::stat(QFile::encodeName(source_path).constData(), &source_stat) != 0 || ::stat(QFile::encodeName(destination_path).constData(), &destination_stat) != 0) return false;
  if (source_stat.st_dev != destination_stat.st_dev) return false;
#endif

  return true;

}

// Moves the file to the existing destination with a copy, when it can't be renamed to it.
// The destination which is replaced is kept as a backup until the source is removed, and renamed back when the copy fails or the source can't be removed, for example when the directory of the source is read-only.
// So the destination is not lost when the file can't be moved.
// song_installed is set when the song is at the destination although moving it failed, since the source could not be removed, and the copy could not be removed again either.
bool MoveSongFileReplacingStaged(const QString &source, const QString &destination, bool &song_installed) {

  // Only a file is replaced, a directory would be renamed to the backup, and not removed.
  if (!QFileInfo(destination).isFile()) return false;

  const QString temporary_filename = StageFileCopy(source, destination);
  if (temporary_filename.isEmpty()) return false;

  const QString backup_filename = UnusedTemporaryFilename(destination);
  if (backup_filename.isEmpty() || !RenameFile(destination, backup_filename)) {
    Utilities::RemoveFileAlsoReadOnly(temporary_filename);
    return false;
  }

  // The destination can have been replaced by a directory while the song was copied, which is renamed back, it could not be removed as the backup.
  if (!QFileInfo(backup_filename).isFile()) {
    if (!RenameFile(backup_filename, destination)) {
      qLog(Error) << "Could not restore" << destination << "from" << backup_filename;
    }
    Utilities::RemoveFileAlsoReadOnly(temporary_filename);
    return false;
  }

  if (!RenameFile(temporary_filename, destination)) {
    if (!RenameFile(backup_filename, destination)) {
      qLog(Error) << "Could not restore" << destination << "from" << backup_filename;
    }
    Utilities::RemoveFileAlsoReadOnly(temporary_filename);
    return false;
  }

  if (!QFile::remove(source)) {
    // The backup is kept when it can't be renamed back, so the destination which was replaced is not lost.
    if (!Utilities::RemoveFileAlsoReadOnly(destination)) {
      song_installed = true;
      qLog(Error) << "Could not remove" << destination << "to restore it from" << backup_filename;
    }
    else if (!RenameFile(backup_filename, destination)) {
      qLog(Error) << "Could not restore" << destination << "from" << backup_filename;
    }
    return false;
  }

  if (!Utilities::RemoveFileAlsoReadOnly(backup_filename)) {
    qLog(Warning) << "Could not remove" << backup_filename;
  }

  return true;

}

// The filesystem of the source is the one of its directory, a link is renamed, not replaced with a copy of the file it links to.
// When the file can't be renamed, it's copied.
// With replace, the existing destination is replaced, it's kept until the file is renamed, or until it's copied and the source is removed, so it's not lost when the file can't be moved, for example when the storage is full.
// song_installed is set when the song is at the destination, also when moving it failed because the source could not be removed, and the copy could not be removed again either.
bool MoveSongFile(const QString &source, const QString &destination, const bool replace, bool &song_installed) {

  song_installed = false;

  if (CanRename(QFileInfo(source).absolutePath(), QFileInfo(destination).absolutePath())) {
    if (replace) {
      // Renaming does nothing when the source and the destination are hard links to the same file on Unix, then the source is still there, and it's removed, the destination is the file.
      // It's found before renaming, a file which exists at the source afterwards can be another file, created in the meantime.
      bool same_file = false;
#ifdef Q_OS_UNIX
      struct stat source_stat {};
      struct stat destination_stat {};
      same_file = ::lstat(QFile::encodeName(source).constData(), &source_stat) == 0 && ::lstat(QFile::encodeName(destination).constData(), &destination_stat) == 0 && source_stat.st_dev == destination_stat.st_dev && source_stat.st_ino == destination_stat.st_ino;
#endif
      if (RenameFileReplacing(source, destination)) {
        song_installed = true;
        return !same_file || QFile::remove(source);
      }
    }
    else if (RenameFile(source, destination)) {
      song_installed = true;
      return true;
    }
  }

  if (replace) {
    const bool success = MoveSongFileReplacingStaged(source, destination, song_installed);
    if (success) song_installed = true;
    return success;
  }

  if (!CopyFileStaged(source, destination)) return false;

  if (!QFile::remove(source)) {
    // The copy has the permissions of the source, which can be read-only, then it can't be removed on Windows without making it writable.
    if (!Utilities::RemoveFileAlsoReadOnly(destination)) {
      song_installed = true;
      qLog(Error) << "Could not remove" << destination << "after" << source << "could not be removed";
    }
    return false;
  }

  song_installed = true;

  return true;

}

}  // namespace

FilesystemMusicStorage::FilesystemMusicStorage(const Song::Source source, const QString &root, const std::optional<int> collection_directory_id) : source_(source), root_(root), collection_directory_id_(collection_directory_id) {}

bool FilesystemMusicStorage::CopyToStorage(const CopyJob &job, QString &error_text) {

  const QFileInfo src = QFileInfo(job.source_);
  const QFileInfo dest = QFileInfo(root_ + QLatin1Char('/') + job.destination_);
  // The source is a temporary file when the file was transcoded, then the original is removed instead, and the empty directories are the ones of the original.
  const QFileInfo original = QFileInfo(job.original());

  QFileInfo cover_src;
  QFileInfo cover_dest;
  if (job.albumcover_ && !job.cover_source_.isEmpty() && !job.cover_dest_.isEmpty()) {
    cover_src = QFileInfo(job.cover_source_);
    cover_dest = QFileInfo(root_ + QLatin1Char('/') + job.cover_dest_);
  }

  // Don't do anything if the destination is the source
  if (QDir::cleanPath(src.absoluteFilePath()) == QDir::cleanPath(dest.absoluteFilePath())) return true;

  // When only the case of the path changes on a case-insensitive filesystem, the destination is the source, so it's not removed for overwriting.
  // The file is renamed when moving, which changes the case, there's nothing to copy when copying, but the cover is still copied.
  const Utilities::FileIdentity dest_identity = Utilities::CompareFiles(src.absoluteFilePath(), dest.absoluteFilePath());
  if (dest_identity == Utilities::FileIdentity::Unknown) {
    error_text = QObject::tr("Could not find whether %1 is the same file as %2.").arg(dest.absoluteFilePath(), src.absoluteFilePath());
    qLog(Error) << error_text;
    return false;
  }
  const bool dest_is_src = dest_identity == Utilities::FileIdentity::Same;

  // This must be checked before comparing the files, since QFileInfo finds that two files are the same when neither of them exists, then the song would be reported as copied.
  if (!src.exists()) {
    error_text = QObject::tr("File %1 does not exist.").arg(src.absoluteFilePath());
    qLog(Error) << error_text;
    return false;
  }

  // Don't do anything if the destination is the source through another path, like a link to it.
  // Since Qt 6.13, QFileInfo also finds that paths which only differ in case are the same file on case-insensitive filesystems, these are the same entry, which is handled below.
  if (src == dest && !dest_is_src) return true;

  // The destination is made from the tags, so make sure it doesn't point outside the root directory.
  const QString root_path = QDir::cleanPath(QDir(root_).absolutePath());
  const QString root_prefix = root_path.endsWith(u'/') ? root_path : root_path + u'/';
  const auto is_inside_root = [&root_prefix](const QFileInfo &fileinfo) { return QDir::cleanPath(fileinfo.absoluteFilePath()).startsWith(root_prefix); };
  for (const QFileInfo &fileinfo : {dest, cover_dest}) {
    if (fileinfo.filePath().isEmpty() || is_inside_root(fileinfo)) continue;
    error_text = QObject::tr("Destination %1 is outside of %2.").arg(QDir::cleanPath(fileinfo.absoluteFilePath()), root_path);
    qLog(Error) << error_text;
    return false;
  }

  // Create directories as required
  QDir dir;
  if (!dir.mkpath(dest.absolutePath())) {
    error_text = QObject::tr("Failed to create directory %1.").arg(dest.dir().absolutePath());
    qLog(Error) << error_text;
    return false;
  }

  // The cover is not copied when it's already the cover in the destination directory, otherwise overwriting would remove it.
  // The original cover is also compared, when the cover source is a scaled copy of it, the scaled copy would replace the original cover.
  if (!cover_src.filePath().isEmpty()) {
    QList<QFileInfo> cover_sources = QList<QFileInfo>() << cover_src;
    const QFileInfo cover_original(job.cover_original());
    if (cover_original != cover_src && cover_original.exists()) cover_sources << cover_original;
    for (const QFileInfo &cover_source : std::as_const(cover_sources)) {
      const Utilities::FileIdentity cover_dest_identity = cover_source == cover_dest ? Utilities::FileIdentity::Same : Utilities::CompareFiles(cover_source.absoluteFilePath(), cover_dest.absoluteFilePath());
      if (cover_dest_identity == Utilities::FileIdentity::Unknown) {
        error_text = QObject::tr("Could not find whether %1 is the same file as %2.").arg(cover_dest.absoluteFilePath(), cover_source.absoluteFilePath());
        qLog(Error) << error_text;
        return false;
      }
      if (cover_dest_identity == Utilities::FileIdentity::Same) {
        // A required cover is the only cover of the song, so the cover at the destination must still be the cover the song was prepared for, and an image.
        // It can be replaced by another cover after the song was prepared, for example a cover larger than the maximum size.
        if (job.cover_required_ && (!Utilities::FilesHaveSameContents(cover_src.absoluteFilePath(), cover_dest.absoluteFilePath()) || QImageReader(cover_dest.absoluteFilePath()).read().isNull())) {
          error_text = QObject::tr("Album cover %1 is not the album cover of %2 anymore.").arg(cover_dest.absoluteFilePath(), original.absoluteFilePath());
          qLog(Error) << error_text;
          return false;
        }
        cover_src = QFileInfo();
        cover_dest = QFileInfo();
        break;
      }
    }
  }

  // When the embedded cover was removed from the song for the cover file, the song would have no cover without it.
  // The cover is copied before the song, and before an existing song is removed for overwriting it, so the song is not copied, and the original is not removed when moving, when copying the cover fails.
  bool cover_copied = false;
  // A copy of the cover which was replaced, and whether the cover was created, so it's restored or removed again when the song can't be copied, since other songs can use the cover.
  QString cover_backup_filename;
  bool cover_created = false;
  // The target of the cover which was replaced when it was a symbolic link, so it's restored as the link, the copy of its contents would restore it as a regular file, which changes to the target of the link don't reach.
  std::optional<std::filesystem::path> cover_link_target;
  // When overwriting, a cover at the destination which already has the contents of the cover is used as it is.
  // It's not copied again, since the copies need space, so they can fail when the storage is nearly full, also when the song only needs to be renamed.
  // A required cover is only used when it's an image, otherwise copying it fails below.
  if (job.overwrite_ && !cover_src.filePath().isEmpty() && cover_dest.isFile() && Utilities::FilesHaveSameContents(cover_src.absoluteFilePath(), cover_dest.absoluteFilePath()) && (!job.cover_required_ || !QImageReader(cover_dest.absoluteFilePath()).read().isNull())) {
    cover_copied = true;
  }
  if (!cover_copied && job.cover_required_ && !cover_src.filePath().isEmpty()) {
    if (cover_dest.exists() && !job.overwrite_) {
      // The existing cover, for example copied with another song of the album, is used, but only when it's an image.
      // The image is decoded, since a damaged image can have a valid header.
      if (!cover_dest.isFile() || QImageReader(cover_dest.absoluteFilePath()).read().isNull()) {
        error_text = QObject::tr("Album cover %1 exists, but it's not an image, and not allowed to overwrite.").arg(cover_dest.absoluteFilePath());
        qLog(Error) << error_text;
        return false;
      }
      // It must still be the cover of the song, it can be replaced by another cover, for example a larger one, after the song was prepared for it.
      if (!Utilities::FilesHaveSameContents(cover_src.absoluteFilePath(), cover_dest.absoluteFilePath())) {
        error_text = QObject::tr("Album cover %1 exists, but it's another cover, and not allowed to overwrite.").arg(cover_dest.absoluteFilePath());
        qLog(Error) << error_text;
        return false;
      }
    }
    else {
      // The cover which is overwritten is kept until the new cover is copied, so it's not lost when copying fails.
      // The song has no other cover, so the copy must be an image.
      const bool cover_dest_exists = cover_dest.exists();
      if (cover_dest_exists && cover_dest.isFile()) {
        cover_backup_filename = StageFileCopy(cover_dest.absoluteFilePath(), cover_dest.absoluteFilePath());
        if (cover_backup_filename.isEmpty()) {
          error_text = QObject::tr("Could not make a copy of album cover %1.").arg(cover_dest.absoluteFilePath());
          qLog(Error) << error_text;
          return false;
        }
        if (cover_dest.isSymbolicLink()) {
          std::error_code error_code;
          const std::filesystem::path link_target = std::filesystem::read_symlink(FilesystemPath(cover_dest.absoluteFilePath()), error_code);
          if (!error_code) cover_link_target = link_target;
        }
      }
      const bool cover_copy_success = cover_dest_exists ? ReplaceFileStaged(cover_src.absoluteFilePath(), cover_dest.absoluteFilePath(), true) : CopyFileStaged(cover_src.absoluteFilePath(), cover_dest.absoluteFilePath(), true);
      if (!cover_copy_success) {
        if (!cover_backup_filename.isEmpty()) Utilities::RemoveFileAlsoReadOnly(cover_backup_filename);
        error_text = QObject::tr("Could not copy album cover %1 to %2.").arg(cover_src.absoluteFilePath(), cover_dest.absoluteFilePath());
        qLog(Error) << error_text;
        return false;
      }
      cover_copied = true;
      cover_created = !cover_dest_exists;
    }
  }

  // The destination song which is overwritten is not removed first, it's replaced by the song when the song is renamed or the copy is complete.
  // Otherwise it would be lost when the song can't be copied, for example when the storage is full, which the copies of the cover make more likely.
  const bool replace_dest = job.overwrite_ && dest.exists() && !dest_is_src;

  // Copy or move
  bool result = true;
  // Whether the song is at the destination, also when removing the original fails afterwards.
  bool song_installed = false;
  // Copies a cover which is not required, after the song is at the destination, so the destination cover is left as it is when the song can't be copied.
  // When overwriting, the existing cover is kept until the copy is complete, so it's not lost when copying fails either.
  const auto copy_optional_cover = [&job, &cover_src, &cover_dest, &cover_copied, &song_installed]() {
    if (cover_copied || !song_installed || cover_src.filePath().isEmpty() || cover_dest.filePath().isEmpty()) return false;
    if (cover_dest.exists()) return job.overwrite_ && ReplaceFileStaged(cover_src.absoluteFilePath(), cover_dest.absoluteFilePath());
    return CopyFileStaged(cover_src.absoluteFilePath(), cover_dest.absoluteFilePath());
  };
  if (job.remove_original_) {
    if (dest.exists() && !dest_is_src && !job.overwrite_) {
      result = false;
      error_text = QObject::tr("Destination file %1 exists, but not allowed to overwrite.").arg(dest.absoluteFilePath());
      qLog(Error) << error_text;
    }
    else {
      // The song can be left with a temporary name when renaming it to change the case fails, the error has the name, so the song can be found.
      QString left_filename;
      if (dest_is_src) {
        result = RenameToSameEntry(src.absoluteFilePath(), dest.absoluteFilePath(), left_filename);
        song_installed = result;
      }
      else {
        // The song can be at the destination when moving it fails, then the cover copied for it is kept.
        result = MoveSongFile(src.absoluteFilePath(), dest.absoluteFilePath(), replace_dest, song_installed);
      }
      if (!result) {
        if (left_filename.isEmpty()) {
          error_text = QObject::tr("Could not move file %1 to %2.").arg(src.absoluteFilePath(), dest.absoluteFilePath());
        }
        else {
          error_text = QObject::tr("Could not move file %1 to %2, the file is left as %3.").arg(src.absoluteFilePath(), dest.absoluteFilePath(), left_filename);
        }
        qLog(Error) << error_text;
      }
    }
    // Remove the original of a transcoded file, unless the transcoded file replaced it.
    if (result && original != src && original != dest && original.exists() && !QFile::remove(original.absoluteFilePath())) {
      result = false;
      error_text = QObject::tr("Could not remove original file %1.").arg(original.absoluteFilePath());
      qLog(Error) << error_text;
    }
    // The cover is copied, not moved, since it's shared with the other songs of the album, or it's the cover in the cache.
    if (copy_optional_cover()) {
      cover_copied = true;
    }
    // Remove the cover when it was next to the song and the song was the last file in that directory, so the directory can be removed.
    // Only when the cover is in the destination, either copied now, or by a previous song of the album, but not when the destination has another cover with the same filename.
    // The cover which is removed is the original cover, also when a scaled copy of it was copied, or when it was embedded in the song instead.
    // The covers are only read when the cover would be removed otherwise, the other songs of an album are not the last file in the directory.
    if (result && !job.cover_original().isEmpty()) {
      const QFileInfo cover_original(job.cover_original());
      if (cover_original.absolutePath() == original.absolutePath()) {
        const QStringList remaining_entries = QDir(original.absolutePath()).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        if (remaining_entries == QStringList() << cover_original.fileName()) {
          bool remove_cover = false;
          if (job.cover_embedded_) {
            // An embedded cover file is only removed when it still has the contents which were embedded.
            remove_cover = !job.cover_embedded_hash_.isEmpty() && Utilities::FileSha1(cover_original.absoluteFilePath()) == job.cover_embedded_hash_;
          }
          else if (!cover_src.filePath().isEmpty()) {
            // A cover which was copied as a file is only removed when the destination still has the cover which was copied, the scaled copy, or the cover itself when it was copied as it is.
            // Either can be replaced by another cover after the cover was copied, a required cover is copied before the song is moved.
            remove_cover = Utilities::FilesHaveSameContents(cover_src.absoluteFilePath(), cover_dest.absoluteFilePath());
          }
          // The original of a cover which was copied from a copy of it, like a scaled copy, is only removed when it still has the contents the copy was made from.
          if (remove_cover && !job.cover_original_hash_.isEmpty()) {
            remove_cover = Utilities::FileSha1(cover_original.absoluteFilePath()) == job.cover_original_hash_;
          }
          if (remove_cover) {
            QFile::remove(cover_original.absoluteFilePath());
          }
        }
      }
    }
    // Remove the directories which are empty now, up to the collection or device directory of the original.
    // Without a limit, this would also remove the collection directory itself, and empty directories above it like the home directory.
    // The directories are compared with links resolved, so a directory outside the root, which is linked from inside it, is not removed.
    if (result && !job.original_root_.isEmpty()) {
      QDir remove_dir(original.absolutePath(), QString(), QDir::Name, QDir::NoDotAndDotDot);
      while (Utilities::PathIsInsideDirectory(remove_dir.absolutePath(), job.original_root_) && remove_dir.isEmpty()) {
        if (!QDir().rmdir(remove_dir.absolutePath())) break;
        remove_dir.cdUp();
      }
    }
  }
  else {
    // There's nothing to copy when only the case changes, since the destination is the song itself.
    song_installed = dest_is_src;
    if (!dest_is_src) {
      if (dest.exists() && !job.overwrite_) {
        result = false;
        error_text = QObject::tr("Destination file %1 exists, but not allowed to overwrite").arg(dest.absoluteFilePath());
        qLog(Error) << error_text;
      }
      else {
        result = replace_dest ? ReplaceFileStaged(src.absoluteFilePath(), dest.absoluteFilePath()) : CopyFileStaged(src.absoluteFilePath(), dest.absoluteFilePath());
        song_installed = result;
        if (!result) {
          error_text = QObject::tr("Could not copy file %1 to %2.").arg(src.absoluteFilePath(), dest.absoluteFilePath());
          qLog(Error) << error_text;
        }
      }
    }
    copy_optional_cover();
  }

  // The song is reported when it's at the destination, also when an error is returned because the original could not be removed.
  if (song_installed && job.song_installed_) job.song_installed_();

  // The cover which was replaced for the song is restored when the song couldn't be copied, and a cover created for it is removed.
  if (!song_installed) {
    // The link is created with a temporary name in the directory of the cover, so a relative target is the same file, and renamed to the cover, which replaces the new cover in one step.
    // When the link can't be restored, the cover is restored from the copy of its contents.
    bool cover_link_restored = false;
    if (cover_link_target.has_value() && !cover_backup_filename.isEmpty()) {
      const std::filesystem::path link_path = FilesystemPath(cover_backup_filename + u"-link"_s);
      std::error_code error_code;
      std::filesystem::create_symlink(cover_link_target.value(), link_path, error_code);
      if (!error_code) {
        std::filesystem::rename(link_path, FilesystemPath(cover_dest.absoluteFilePath()), error_code);
        if (error_code) {
          std::error_code remove_error_code;
          std::filesystem::remove(link_path, remove_error_code);
        }
        else {
          cover_link_restored = true;
        }
      }
      if (!cover_link_restored) {
        qLog(Warning) << "Could not restore album cover" << cover_dest.absoluteFilePath() << "as a link, restoring it as a file";
      }
    }
    if (!cover_link_restored && !cover_backup_filename.isEmpty()) {
      // The copy of the cover is renamed to the cover, it's not copied again, since that could fail too when the song could not be copied because the storage is full.
      // It's only copied when the filesystem can't replace the cover by renaming, and it's kept when the cover can't be restored.
      if (RenameFileReplacing(cover_backup_filename, cover_dest.absoluteFilePath())) {
        cover_backup_filename.clear();
      }
      else if (!ReplaceFileStaged(cover_backup_filename, cover_dest.absoluteFilePath())) {
        qLog(Error) << "Could not restore album cover" << cover_dest.absoluteFilePath() << "from" << cover_backup_filename;
        cover_backup_filename.clear();
      }
    }
    // The cover has the permissions of the cover it's a copy of, which can be read-only.
    if (cover_created && !Utilities::RemoveFileAlsoReadOnly(cover_dest.absoluteFilePath())) {
      qLog(Error) << "Could not remove album cover" << cover_dest.absoluteFilePath();
    }
  }
  if (!cover_backup_filename.isEmpty()) Utilities::RemoveFileAlsoReadOnly(cover_backup_filename);

  return result;

}

bool FilesystemMusicStorage::DeleteFromStorage(const DeleteJob &job) {

  const QString path = job.metadata_.url().toLocalFile();
  const QFileInfo fileInfo(path);

#ifdef Q_OS_WIN
  // This is done before the file is moved to the trash, otherwise the file would be deleted permanently when it's closed after moving it failed.
  if (!fileInfo.isDir() && !Utilities::WaitUntilFileCanBeDeleted(path, job.wait_deadline_)) {
    qLog(Error) << "Failed to delete file" << path << "because it's in use";
    return false;
  }
#endif

#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
  if (job.use_trash_ && QFile::supportsMoveToTrash()) {
#else
  if (job.use_trash_) {
#endif
    if (QFile::moveToTrash(path)) {
      return true;
    }
    qLog(Warning) << "Moving file to trash failed for" << path << ", falling back to direct deletion";
  }

  // Read-only files are deleted too, like the files in a directory, otherwise on Windows they couldn't be deleted.
  QString error;
  bool success = false;
  if (fileInfo.isDir()) {
    success = Utilities::RemoveRecursive(path, error);
  }
  else {
    success = Utilities::RemoveFileAlsoReadOnly(path, error);
  }

  if (!success) {
    qLog(Error) << "Failed to delete file" << path << error;
  }

  return success;

}
