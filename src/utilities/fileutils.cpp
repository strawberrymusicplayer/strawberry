/*
 * Strawberry Music Player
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

#include <algorithm>

#include <QtGlobal>

#include <memory>
#include <optional>
#include <vector>
#include <utility>
#include <cerrno>
#include <cstring>

#ifdef Q_OS_UNIX
#  include <unistd.h>
#  include <fcntl.h>
#  include <sys/stat.h>
#endif

#ifdef Q_OS_WIN32
#  include <io.h>
#  include <stdlib.h>
#  include <windows.h>
#endif

#include <QByteArray>
#include <QString>
#include <QIODevice>
#include <QDir>
#include <QFile>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QFileInfoList>
#include <QStringList>
#include <QDateTime>
#include <QTimeZone>
#include <QLatin1String>
#include <QRegularExpression>
#include <QObject>
#include <QThread>
#include <QDeadlineTimer>

#include "constants/filenameconstants.h"
#include "core/logging.h"
#include "includes/scoped_ptr.h"

#include "fileutils.h"

namespace Utilities {

using std::unique_ptr;

QByteArray ReadDataFromFile(const QString &filename) {

  QFile file(filename);
  if (!file.open(QIODevice::ReadOnly)) {
    qLog(Error) << "Failed to open file" << filename << "for reading:" << file.errorString();
    return QByteArray();
  }

  QByteArray data = file.readAll();
  // When reading fails after some of the file is read, readAll() returns that part, and the error is only set when reading fails at the start, so it's also checked that the whole file is read.
  if (file.error() != QFileDevice::NoError || !file.atEnd()) {
    qLog(Error) << "Failed to read file" << filename << ":" << file.errorString();
    return QByteArray();
  }

  return data;

}

bool Copy(QIODevice *source, QIODevice *destination) {

  if (!source->open(QIODevice::ReadOnly)) return false;

  if (!destination->open(QIODevice::WriteOnly)) return false;

  const qint64 bytes = source->size();
  // size() returns -1 for sequential devices (sockets, processes); casting that to size_t would attempt a SIZE_MAX allocation.
  if (bytes < 0) return false;
  unique_ptr<char[]> data(new char[static_cast<size_t>(bytes)]);
  qint64 pos = 0;

  qint64 bytes_read = 0;
  do {
    bytes_read = source->read(data.get() + pos, bytes - pos);
    if (bytes_read == -1) return false;

    pos += bytes_read;
  } while (bytes_read > 0 && pos != bytes);

  // A short read (read() returning 0 before all bytes were read) leaves the buffer partially filled - don't go on to write a truncated/garbage copy and report success.
  if (pos != bytes) return false;

  pos = 0;
  qint64 bytes_written = 0;
  do {
    bytes_written = destination->write(data.get() + pos, bytes - pos);
    if (bytes_written == -1) return false;

    pos += bytes_written;
  } while (bytes_written > 0 && pos != bytes);

  // Likewise a short write means the copy is incomplete despite no -1 error.
  if (pos != bytes) return false;

  return true;

}

bool CopyRecursive(const QString &source, const QString &destination) {

  // Make the destination directory
  QString dir_name = source.section(u'/', -1, -1);
  QString dest_path = destination + QLatin1Char('/') + dir_name;
  QDir().mkpath(dest_path);

  QDir dir(source);
  const QStringList children_dirs = dir.entryList(QDir::NoDotAndDotDot | QDir::Dirs);
  for (const QString &child : children_dirs) {
    if (!CopyRecursive(source + QLatin1Char('/') + child, dest_path)) {
      qLog(Warning) << "Failed to copy dir" << source + QLatin1Char('/') + child << "to" << dest_path;
      return false;
    }
  }

  const QStringList children_files = dir.entryList(QDir::NoDotAndDotDot | QDir::Files);
  for (const QString &child : children_files) {
    if (!QFile::copy(source + QLatin1Char('/') + child, dest_path + QLatin1Char('/') + child)) {
      qLog(Warning) << "Failed to copy file" << source + QLatin1Char('/') + child << "to" << dest_path;
      return false;
    }
  }

  return true;

}

#ifdef Q_OS_WIN32

// Returns the absolute native path with the long path prefix, so a path longer than MAX_PATH can be used with the Windows API, like Qt does for files.
// The prefix turns off the normalization of the path, so the path is normalized first, the same way as Windows does it for a path without the prefix.
QString LongNativePath(const QString &path) {

  const QString native_path = QDir::toNativeSeparators(path);
  if (path.isEmpty() || native_path.startsWith(QLatin1String("\\\\?\\")) || native_path.startsWith(QLatin1String("\\\\.\\"))) return native_path;

  // Windows removes a dot at the end of a directory name, so "R.E.M." is the directory "R.E.M", which it doesn't do for a path with the prefix.
  const wchar_t *native_path_data = reinterpret_cast<const wchar_t*>(native_path.utf16());
  const DWORD length = ::GetFullPathNameW(native_path_data, 0, nullptr, nullptr);
  if (length == 0) return native_path;
  std::vector<wchar_t> buffer(length);
  const DWORD absolute_length = ::GetFullPathNameW(native_path_data, length, buffer.data(), nullptr);
  if (absolute_length == 0 || absolute_length >= length) return native_path;
  QString absolute_path = QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(absolute_length));
  // Spaces at the end are removed too, Qt adds one again, so that a filename with a space at the end isn't another file.
  if (native_path.endsWith(u' ')) absolute_path.append(u' ');

  // A device name, like "NUL", is changed to a device path.
  if (absolute_path.startsWith(QLatin1String("\\\\.\\"))) return absolute_path;

  // A UNC path, like \\server\share, gets the prefix for UNC paths instead of its two backslashes.
  if (absolute_path.startsWith(QLatin1String("\\\\"))) return QLatin1String("\\\\?\\UNC\\") + absolute_path.mid(2);

  return QLatin1String("\\\\?\\") + absolute_path;

}

// On Windows, a file can't be deleted or moved to the trash while it's open, also not when it's open in Strawberry itself.
// The engine closes the file of a stopped song a while after playback was stopped, since the song can be faded out first.
// Returns false when the file is still open when the deadline expires, or when the thread is interrupted.
bool WaitUntilFileCanBeDeleted(const QString &filename, const QDeadlineTimer &deadline) {

  constexpr unsigned long kRetryIntervalMsec = 50;

  const QString long_native_path = LongNativePath(filename);
  Q_FOREVER {
    // Opening the file with delete access fails the same way as deleting it, without changing the file, a link is opened itself, not the file it links to.
    const HANDLE handle = ::CreateFileW(reinterpret_cast<const wchar_t*>(long_native_path.utf16()), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
      ::CloseHandle(handle);
      return true;
    }
    // Waiting doesn't help for other errors, deleting the file gives the reason.
    if (::GetLastError() != ERROR_SHARING_VIOLATION) return true;
    if (deadline.hasExpired() || QThread::currentThread()->isInterruptionRequested()) return false;
    QThread::msleep(kRetryIntervalMsec);
  }

}

#endif  // Q_OS_WIN32

namespace {

// Files are copied and compared in chunks, so large files are not held in memory.
constexpr qint64 kFileChunkSize = 64 * 1024;

// The permissions for the current user are from what the user can do with the file, not the permissions of the owner.
QFileDevice::Permissions WithoutUserPermissions(const QFileDevice::Permissions permissions) {

  return permissions & ~QFileDevice::Permissions(QFileDevice::ReadUser | QFileDevice::WriteUser | QFileDevice::ExeUser);

}

// Symbolic links, and junctions on Windows, are removed as links.
bool IsLink(const QFileInfo &fileinfo) {
  return fileinfo.isSymbolicLink() || fileinfo.isJunction();
}

// Shortcuts on Windows and aliases on macOS are files, which are removed as files.
// QFileInfo has the type, size and permissions of the target of a shortcut, so a shortcut to a directory is a directory, but it's not followed.
bool IsShortcut(const QFileInfo &fileinfo) {
  return fileinfo.isShortcut() || fileinfo.isAlias();
}

bool RemoveLink(const QString &path, QString &error) {

  QFile link(path);
  if (link.remove()) return true;

#ifdef Q_OS_WIN
  // A link to a directory is a directory on Windows, so it is removed as a directory there.
  if (QDir().rmdir(path)) return true;
  // The reason for removing it as a directory is read right after it failed, it's the reason for a link to a directory, otherwise the reason for removing it as a file.
  const QString rmdir_error = qt_error_string(-1);
  error = QFileInfo(path).isDir() ? rmdir_error : link.errorString();
#else
  // On Unix a link is always removed as a file, also a link to a directory.
  error = link.errorString();
#endif

  return false;

}

#ifdef Q_OS_WIN32
// A file ID of all zeros or all ones is not a valid file ID, so it doesn't identify the file.
bool IsValidFileId(const FILE_ID_128 &file_id) {

  FILE_ID_128 zero_file_id {};
  FILE_ID_128 invalid_file_id {};
  std::memset(invalid_file_id.Identifier, 0xFF, sizeof(invalid_file_id.Identifier));

  return std::memcmp(&file_id, &zero_file_id, sizeof(FILE_ID_128)) != 0 && std::memcmp(&file_id, &invalid_file_id, sizeof(FILE_ID_128)) != 0;

}

// Returns the path without the long path prefix, like the paths from GetLongPathNameW() for a path with the prefix.
QString WithoutLongPathPrefix(const QString &native_path) {

  if (native_path.startsWith(QLatin1String("\\\\?\\UNC\\"))) return QLatin1String("\\\\") + native_path.mid(8);
  if (native_path.startsWith(QLatin1String("\\\\?\\"))) return native_path.mid(4);
  return native_path;

}

enum class DirectoryIdResult {
  NotDirectory,
  Unavailable,
  Available,
};

// Gets the volume serial number and the 128-bit file ID of the existing directory, the links in the path are followed.
// The 64-bit file index is not used, it's not unique on ReFS.
DirectoryIdResult GetDirectoryId(const QString &directory, FILE_ID_INFO &file_id_info) {

  // A shortcut is resolved like Qt does for the file information, CreateFileW() would open the shortcut file itself.
  // The target of a broken shortcut is empty, it can't be opened.
  const QFileInfo fileinfo(directory);
  const QString path = fileinfo.isShortcut() ? fileinfo.symLinkTarget() : directory;

  // Opened without access, so it doesn't conflict with other handles, the backup semantics flag is needed to open a directory.
  // When it can't be opened, it's not known whether it's a directory.
  const QString long_native_path = LongNativePath(path);
  const HANDLE handle = ::CreateFileW(reinterpret_cast<const wchar_t*>(long_native_path.utf16()), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return DirectoryIdResult::Unavailable;

  FILE_BASIC_INFO basic_info {};
  if (::GetFileInformationByHandleEx(handle, FileBasicInfo, &basic_info, sizeof(basic_info)) == 0) {
    ::CloseHandle(handle);
    return DirectoryIdResult::Unavailable;
  }
  if ((basic_info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    ::CloseHandle(handle);
    return DirectoryIdResult::NotDirectory;
  }

  const bool success = ::GetFileInformationByHandleEx(handle, FileIdInfo, &file_id_info, sizeof(FILE_ID_INFO)) != 0;
  ::CloseHandle(handle);
  if (!success) return DirectoryIdResult::Unavailable;

  if (!IsValidFileId(file_id_info.FileId)) return DirectoryIdResult::Unavailable;

  return DirectoryIdResult::Available;

}

enum class FileEntryIdResult {
  Available,
  Missing,
  Unavailable,
};

// The identity of a directory entry, the file ID on the volume, the number of hard links to the file, and the normalized path of the entry.
struct FileEntryId {
  FILE_ID_INFO file_id_info {};
  DWORD links = 0;
  QString final_path;
};

// Gets the identity of the directory entry itself, a link is not followed, like lstat() on Unix.
// The normalized path has the long names and the case of the entries on the filesystem, also when the path has short 8.3 names.
FileEntryIdResult GetFileEntryId(const QString &filename, FileEntryId &file_entry_id) {

  // Opened without access, so it doesn't conflict with other handles, the backup semantics flag is needed to open a directory.
  // With the long path prefix, otherwise a path longer than MAX_PATH would be a missing file.
  const QString long_native_filename = LongNativePath(filename);
  const HANDLE handle = ::CreateFileW(reinterpret_cast<const wchar_t*>(long_native_filename.utf16()), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    const DWORD error = ::GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? FileEntryIdResult::Missing : FileEntryIdResult::Unavailable;
  }

  BY_HANDLE_FILE_INFORMATION file_information {};
  bool success = ::GetFileInformationByHandle(handle, &file_information) != 0 && ::GetFileInformationByHandleEx(handle, FileIdInfo, &file_entry_id.file_id_info, sizeof(FILE_ID_INFO)) != 0;
  if (success) {
    file_entry_id.links = file_information.nNumberOfLinks;
    const DWORD length = ::GetFinalPathNameByHandleW(handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (length > 0) {
      std::vector<wchar_t> buffer(length);
      const DWORD final_length = ::GetFinalPathNameByHandleW(handle, buffer.data(), length, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
      if (final_length > 0 && final_length < length) {
        file_entry_id.final_path = QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(final_length));
      }
    }
  }
  ::CloseHandle(handle);
  if (!success) return FileEntryIdResult::Unavailable;

  if (!IsValidFileId(file_entry_id.file_id_info.FileId)) return FileEntryIdResult::Unavailable;

  return FileEntryIdResult::Available;

}

// Returns the path with the short 8.3 names replaced by the long names, or the path as it is when it can't be converted, for example when the file doesn't exist.
QString LongPathName(const QString &filename) {

  // With the long path prefix, so a path longer than MAX_PATH is converted too, the prefix is removed from the converted path.
  const QString native_filename = LongNativePath(filename);
  const wchar_t *path = reinterpret_cast<const wchar_t*>(native_filename.utf16());
  const DWORD length = ::GetLongPathNameW(path, nullptr, 0);
  if (length == 0) return filename;

  std::vector<wchar_t> buffer(length);
  const DWORD long_length = ::GetLongPathNameW(path, buffer.data(), length);
  if (long_length == 0 || long_length >= length) return filename;

  return QDir::fromNativeSeparators(WithoutLongPathPrefix(QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(long_length))));

}
#endif

// Returns true only when the entry doesn't exist, not when it can't be checked, like when the directory can't be searched, or on an I/O error.
// The entry itself is checked, a link to a file which doesn't exist is still there.
bool EntryIsMissing(const QString &filename) {

#ifdef Q_OS_UNIX
  struct stat entry_stat {};
  if (::lstat(QFile::encodeName(filename).constData(), &entry_stat) == 0) return false;
  return errno == ENOENT || errno == ENOTDIR;
#elif defined(Q_OS_WIN32)
  const QString long_native_filename = LongNativePath(filename);
  if (::GetFileAttributesW(reinterpret_cast<const wchar_t*>(long_native_filename.utf16())) != INVALID_FILE_ATTRIBUTES) return false;
  const DWORD error = ::GetLastError();
  return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
#else
  const QFileInfo fileinfo(filename);
  return !fileinfo.exists() && !fileinfo.isSymLink();
#endif

}

#ifdef Q_OS_WIN32
// Read-only files and directories can't be removed on Windows, Explorer makes directories with a custom icon read-only.
// Clears the read-only attribute of the entry itself and removes it again, QFile has the permissions of the target of a shortcut.
// When it still can't be removed, like when another program has it open, it's made read-only again, so it's not changed, the remove function keeps the reason first.
// Returns false without removing it again when it's not read-only, or when it can't be made writable.
template<typename RemoveFunction>
bool RemoveWithoutReadOnlyAttribute(const QString &path, RemoveFunction remove_function) {

  const QString long_native_path = LongNativePath(path);
  const wchar_t *native_path = reinterpret_cast<const wchar_t*>(long_native_path.utf16());
  const DWORD attributes = ::GetFileAttributesW(native_path);
  if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_READONLY) == 0) return false;

  const DWORD writable_attributes = attributes & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY);
  if (!::SetFileAttributesW(native_path, writable_attributes == 0 ? FILE_ATTRIBUTE_NORMAL : writable_attributes)) return false;
  if (remove_function()) return true;

  ::SetFileAttributesW(native_path, attributes);

  return false;

}
#endif

// Returns true when the entry is locked, like in Finder on macOS, or with chattr on Linux, then it can't be removed, whatever its permissions, also not by its owner.
// Entries in a locked directory can't be removed either, and entries which can only be appended to can't be removed too.
// Locked entries are not unlocked, since they were locked to protect them from being removed, Finder asks before it removes them.
bool EntryIsLocked(const QString &filename) {

  const QByteArray native_filename = QFile::encodeName(filename);
#if defined(Q_OS_LINUX) && defined(STATX_ATTR_IMMUTABLE) && defined(STATX_ATTR_APPEND)
  struct statx entry_statx {};
  if (::statx(AT_FDCWD, native_filename.constData(), AT_SYMLINK_NOFOLLOW, 0, &entry_statx) != 0) return false;
  return (entry_statx.stx_attributes & entry_statx.stx_attributes_mask & (STATX_ATTR_IMMUTABLE | STATX_ATTR_APPEND)) != 0;
#elif defined(Q_OS_UNIX) && defined(UF_IMMUTABLE)
  struct stat entry_stat {};
  if (::lstat(native_filename.constData(), &entry_stat) != 0) return false;
  return (entry_stat.st_flags & (UF_IMMUTABLE | SF_IMMUTABLE | UF_APPEND | SF_APPEND)) != 0;
#else
  Q_UNUSED(native_filename)
  return false;
#endif

}

// Returns the reason an entry which couldn't be removed can't be removed when it, or the directory it's in, is locked, otherwise an empty string.
QString LockedReason(const QString &filename) {

  if (EntryIsLocked(filename)) return QObject::tr("It is locked.");

  const QString directory = QFileInfo(filename).absolutePath();
  if (directory != filename && EntryIsLocked(directory)) return QObject::tr("The directory %1 is locked.").arg(QDir::toNativeSeparators(directory));

  return QString();

}

}  // namespace

// Removes the file, also when it's read-only, which can't be removed on Windows without making it writable, returns true when the file is gone.
// A link or shortcut is removed, not the file it links to.
// A locked file, or a file in a locked directory, is not unlocked, the error says it's locked.
bool RemoveFileAlsoReadOnly(const QString &filename, QString &error) {

  // The file is removed with a QFile, so the reason it couldn't be removed is kept, checking whether it exists after that can change errno.
  QFile file(filename);
  if (file.remove() || EntryIsMissing(filename)) return true;

#ifdef Q_OS_WIN32
  // Only on Windows a read-only file can't be removed, on Unix removing a file doesn't depend on its permissions, only on whether it's locked, and setting them would change the file a link links to.
  // The file keeps the reason it couldn't be removed again, setting the attributes doesn't change it.
  if (RemoveWithoutReadOnlyAttribute(filename, [&file, &filename]() { return file.remove() || EntryIsMissing(filename); })) return true;
#endif

  error = file.errorString();
  // The system error doesn't say why, like "Operation not permitted", also for the owner.
  const QString locked_reason = LockedReason(filename);
  if (!locked_reason.isEmpty()) error = locked_reason;

  return false;

}

bool RemoveFileAlsoReadOnly(const QString &filename) {

  QString error;
  return RemoveFileAlsoReadOnly(filename, error);

}

// Returns true when the existing directories are the same directory on the filesystem, also when their paths differ in case or links.
bool IsSameDirectory(const QString &directory1, const QString &directory2) {

#ifdef Q_OS_UNIX
  // Compare the directories by their device and inode, the case of their paths can differ on case-insensitive filesystems, and only differing case can be different directories on case-sensitive filesystems.
  const QByteArray directory_key1 = DirectoryKey(directory1);
  return !directory_key1.isEmpty() && directory_key1 == DirectoryKey(directory2);
#else
#  ifdef Q_OS_WIN32
  // Compare the directories by their volume serial number and file ID, the canonical paths keep the case of the paths and link targets, not the case of the directories on the filesystem.
  FILE_ID_INFO file_id_info1 {};
  FILE_ID_INFO file_id_info2 {};
  const DirectoryIdResult result1 = GetDirectoryId(directory1, file_id_info1);
  const DirectoryIdResult result2 = GetDirectoryId(directory2, file_id_info2);
  if (result1 == DirectoryIdResult::NotDirectory || result2 == DirectoryIdResult::NotDirectory) return false;
  if (result1 == DirectoryIdResult::Available && result2 == DirectoryIdResult::Available) {
    return file_id_info1.VolumeSerialNumber == file_id_info2.VolumeSerialNumber && std::memcmp(&file_id_info1.FileId, &file_id_info2.FileId, sizeof(FILE_ID_128)) == 0;
  }
  // When the filesystem has no file IDs, or the directories can't be opened, the canonical paths are compared.
#  endif
  const QFileInfo fileinfo1(directory1);
  const QString canonical_directory1 = fileinfo1.canonicalFilePath();
  return fileinfo1.isDir() && !canonical_directory1.isEmpty() && canonical_directory1 == QFileInfo(directory2).canonicalFilePath();
#endif

}

// Returns a key which is the same for all paths to the existing directory, also paths which differ in case or links, so directories can be looked up without comparing them all with IsSameDirectory().
// The key is empty when the directory has no ID on the filesystem, or it can't be read.
QByteArray DirectoryKey(const QString &directory) {

#ifdef Q_OS_UNIX
  struct stat directory_stat {};
  if (::stat(QFile::encodeName(directory).constData(), &directory_stat) != 0 || !S_ISDIR(directory_stat.st_mode)) return QByteArray();
  return QByteArray::number(static_cast<qulonglong>(directory_stat.st_dev)) + ':' + QByteArray::number(static_cast<qulonglong>(directory_stat.st_ino));
#else
#  ifdef Q_OS_WIN32
  FILE_ID_INFO file_id_info {};
  if (GetDirectoryId(directory, file_id_info) == DirectoryIdResult::Available) {
    return QByteArray::number(static_cast<qulonglong>(file_id_info.VolumeSerialNumber)) + ':' + QByteArray(reinterpret_cast<const char*>(file_id_info.FileId.Identifier), static_cast<qsizetype>(sizeof(file_id_info.FileId.Identifier))).toHex();
  }
#  else
  Q_UNUSED(directory)
#  endif
  return QByteArray();
#endif

}

namespace {

enum class ComparePath {
  Parents,
  PathAndParents,
};

bool PathOrParentIsDirectory(const QString &path, const QString &directory, const ComparePath compare_path) {

  // The path is resolved, so a link inside the directory to a directory outside it is not inside it, and a link outside the directory to a directory inside it is.
  // Then the path, or only its parent directories, are compared with the directory.
  const QString canonical_path = QFileInfo(path).canonicalFilePath();
  if (canonical_path.isEmpty()) return false;

  // The key of the directory is only got once, and each directory is compared with it, IsSameDirectory() would get the identity of the directory again for each of them.
  const QByteArray directory_key = DirectoryKey(directory);
  if (directory_key.isEmpty() && !QFileInfo(directory).isDir()) return false;

  QDir compare_dir(canonical_path);
  if (compare_path == ComparePath::Parents && !compare_dir.cdUp()) return false;
  do {
    const QString compare_dir_path = compare_dir.absolutePath();
    // Without a key, like on Windows when the filesystem has no file IDs, or for the path when it's a file, the directories are compared with IsSameDirectory(), which compares their canonical paths then.
    const QByteArray compare_dir_key = directory_key.isEmpty() ? QByteArray() : DirectoryKey(compare_dir_path);
    if (compare_dir_key.isEmpty() ? IsSameDirectory(compare_dir_path, directory) : compare_dir_key == directory_key) return true;
  } while (compare_dir.cdUp());

  return false;

}

}  // namespace

// Returns true when the existing file or directory is inside the existing directory, but not the directory itself.
// The path is resolved first, then its parent directories are compared with the directory by their keys from DirectoryKey(), or with IsSameDirectory() when they have no key.
bool PathIsInsideDirectory(const QString &path, const QString &directory) {

  return PathOrParentIsDirectory(path, directory, ComparePath::Parents);

}

// Returns true when the existing path is the existing directory, or inside it, like IsSameDirectory() or PathIsInsideDirectory(), but the directory is only read once.
bool PathIsSameOrInsideDirectory(const QString &path, const QString &directory) {

  return PathOrParentIsDirectory(path, directory, ComparePath::PathAndParents);

}

// Removes the directory with everything in it, also read-only files and directories, links are removed, not followed.
bool RemoveRecursive(const QString &path, QString &error) {

  // The error is for the entry which couldn't be removed, which can be a file or directory in the directory.
  const auto set_error = [&error](const QString &entry, const QString &reason) {
    const QString locked_reason = LockedReason(entry);
    error = QDir::toNativeSeparators(entry) + QLatin1String(": ") + (locked_reason.isEmpty() ? reason : locked_reason);
  };

  // Links and shortcuts are removed, not followed, otherwise the files in the directory they link to, which is outside this directory, would be removed too.
  const QFileInfo fileinfo(path);
  if (IsLink(fileinfo) || IsShortcut(fileinfo)) {
    QString reason;
    if (IsLink(fileinfo) ? RemoveLink(path, reason) : RemoveFileAlsoReadOnly(path, reason)) return true;
    set_error(path, reason);
    return false;
  }

  QDir dir(path);
  // System is needed to list broken links.
  const QFileInfoList children = dir.entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden | QDir::System);
  for (const QFileInfo &child : children) {
    const QString child_path = child.absoluteFilePath();
    if (child.isDir() && !IsLink(child) && !IsShortcut(child)) {
      // The error is already set for the entry in the subdirectory which couldn't be removed.
      if (!RemoveRecursive(child_path, error)) return false;
      continue;
    }
    QString reason;
    // Read-only files and shortcuts are removed too, otherwise on Windows the directory would be left with only some of its files removed.
    const bool success = IsLink(child) ? RemoveLink(child_path, reason) : RemoveFileAlsoReadOnly(child_path, reason);
    if (!success) {
      set_error(child_path, reason);
      return false;
    }
  }

  if (!QDir().rmdir(path)) {
    // The reason is read right after removing the directory failed, before anything else can change it.
    QString reason = qt_error_string(-1);
#ifdef Q_OS_WIN32
    // A read-only directory can't be removed on Windows either, like a directory with a custom icon.
    if (RemoveWithoutReadOnlyAttribute(path, [&path, &reason]() {
          if (QDir().rmdir(path)) return true;
          reason = qt_error_string(-1);
          return false;
        })) {
      return true;
    }
#endif
    set_error(path, reason);
    return false;
  }

  return true;

}

// Returns the permissions of the file, to give a copy of the file the same permissions, or nothing when the file can't be read, for example when it was removed.
// The permissions for the current user are left out, they're from what the user can do with the file, like writing a read-only file as root, but setting them sets the permissions of the owner.
std::optional<QFileDevice::Permissions> FilePermissions(const QString &filename) {

  // QFileInfo::permissions() returns no permissions when the file can't be read, so nothing is returned when it doesn't exist, instead of no permissions.
  const QFileInfo fileinfo(filename);
  const QFileDevice::Permissions permissions = fileinfo.permissions();
  if (!fileinfo.exists()) return std::nullopt;

  return WithoutUserPermissions(permissions);

}

// Returns the permissions of the open file, like the overload with the filename, or nothing when they can't be read.
// On Unix they're only read from the open file itself, so they're the permissions of the file that is read, also when it's removed or replaced by another file.
std::optional<QFileDevice::Permissions> FilePermissions(const QFileDevice &file) {

#ifdef Q_OS_UNIX
  // QFileDevice::permissions() also reads the permissions of the path, and combines them with those of the open file, so a file which replaced it would add its permissions.
  // They're read from the open file only instead, and the permissions for the current user are not set, like in the overload with the filename.
  struct stat file_stat {};
  if (file.handle() == -1 || ::fstat(file.handle(), &file_stat) != 0) return std::nullopt;

  static constexpr std::pair<mode_t, QFileDevice::Permission> kModePermissions[] = {
    { S_IRUSR, QFileDevice::ReadOwner }, { S_IWUSR, QFileDevice::WriteOwner }, { S_IXUSR, QFileDevice::ExeOwner },
    { S_IRGRP, QFileDevice::ReadGroup }, { S_IWGRP, QFileDevice::WriteGroup }, { S_IXGRP, QFileDevice::ExeGroup },
    { S_IROTH, QFileDevice::ReadOther }, { S_IWOTH, QFileDevice::WriteOther }, { S_IXOTH, QFileDevice::ExeOther },
  };
  QFileDevice::Permissions permissions;
  for (const auto &[mode, permission] : kModePermissions) {
    if ((file_stat.st_mode & mode) != 0) {
      permissions |= permission;
    }
  }

  return permissions;
#else
  // On Windows an open file can't be removed or replaced, so the permissions are read from its filename.
  if (!file.isOpen()) return std::nullopt;
  return FilePermissions(file.fileName());
#endif

}

// Returns true when the filename is a device name Windows reserves, also with an extension, like "CON" or "com1.txt", including the superscript digits ¹, ² and ³ after COM and LPT.
bool IsWindowsReservedFilename(const QString &filename) {

  static const QRegularExpression regex_reserved(QStringLiteral("^(CON|PRN|AUX|NUL|COM[0-9\\x{00B9}\\x{00B2}\\x{00B3}]|LPT[0-9\\x{00B9}\\x{00B2}\\x{00B3}])(\\..*)?\\z"), QRegularExpression::CaseInsensitiveOption);
  return regex_reserved.match(filename).hasMatch();

}

// Removes the leading whitespace and dots, a filename starting with a dot is a hidden file, and a name of only dots like ".." points to another directory.
QString RemoveInvalidFilenamePrefix(QString filename) {

  while (!filename.isEmpty() && (filename.front().isSpace() || QLatin1String(kInvalidPrefixCharacters).contains(filename.front()))) {
    filename.remove(0, 1);
  }

  return filename;

}

// Returns true when the path is on a GVFS FUSE mount (GNOME's virtual filesystem, e.g. /run/user/<uid>/gvfs/... or the older ~/.gvfs/...).
// Those mounts expose backends such as sftp, smb and mtp that do not support random, in-place writes; the whole file has to be rewritten instead.
// Ordinary FUSE filesystems like sshfs do support in-place writes.
bool FilenameOnGVFS(const QString &filename) {

#ifdef Q_OS_UNIX
  return filename.contains(QLatin1String("/gvfs/")) || filename.contains(QLatin1String("/.gvfs/"));
#else
  Q_UNUSED(filename)
  return false;
#endif  // Q_OS_UNIX

}

// Copies the contents of source over destination (truncating it), streaming in chunks so large files are not held in memory.
// Unlike QFile::copy() this overwrites an existing destination, and it only writes sequentially from the start.
bool CopyFileContents(const QString &source, const QString &destination) {

  QFile source_file(source);
  if (!source_file.open(QIODevice::ReadOnly)) {
    qLog(Error) << "Failed to open" << source << "for reading:" << source_file.errorString();
    return false;
  }

  QFile destination_file(destination);
  if (!destination_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    qLog(Error) << "Failed to open" << destination << "for writing:" << destination_file.errorString();
    return false;
  }

  return CopyFileContents(&source_file, &destination_file);

}

// Copies the contents of the open source file to the open destination file, and writes it to the storage, so write errors are reported, also the deferred ones.
bool CopyFileContents(QFile *source_file, QFile *destination_file) {

  if (!CopyFileData(source_file, destination_file)) return false;

  const QString destination = destination_file->fileName();

  // Flush and surface any error from closing (e.g. the remote write failing on commit).
  if (!destination_file->flush()) {
    qLog(Error) << "Failed to flush" << destination << ":" << destination_file->errorString();
    return false;
  }

  // flush() only pushes the data into the OS; force it out to the underlying storage so that deferred write-back failures (common on network/FUSE-backed filesystems such as GVFS) are reported here rather than being silently lost when the file is closed.
  // The destination is always a file in the filesystem, so it has a handle when it's open, on Windows getting the handle can fail, then the copy is not known to be written, and it fails, so the original is not removed when moving.
  const int handle = destination_file->handle();
  if (handle == -1) {
    qLog(Error) << "Failed to get the handle of" << destination << "to write it to storage";
    return false;
  }
#ifdef Q_OS_UNIX
  if (fsync(handle) != 0) {
    // errno is saved before logging, which can change it, and qt_error_string() is used, since strerror() isn't thread-safe on all systems, and files are copied on worker threads.
    const int error = errno;
    qLog(Error) << "Failed to fsync" << destination << "to storage:" << qt_error_string(error);
    return false;
  }
#endif
#ifdef Q_OS_WIN32
  if (_commit(handle) != 0) {
    // _commit() sets errno to EBADF for every failure, the reason is the Windows error in _doserrno, which qt_error_string() takes on Windows, it's saved before logging, which can change it.
    const unsigned long error = _doserrno;
    qLog(Error) << "Failed to commit" << destination << "to storage:" << qt_error_string(static_cast<int>(error));
    return false;
  }
#endif

  return true;

}

// Copies the rest of the open source file to the open destination file in chunks, so large files are not held in memory, without flushing it or writing it to the storage.
// Returns false when reading fails, or when writing fails or writes less than it was given.
bool CopyFileData(QFile *source_file, QFileDevice *destination_file) {

  for (;;) {
    const QByteArray chunk = source_file->read(kFileChunkSize);
    if (chunk.isEmpty()) break;
    if (destination_file->write(chunk) != chunk.size()) {
      qLog(Error) << "Failed to write to" << destination_file->fileName() << ":" << destination_file->errorString();
      return false;
    }
  }

  // read() returns an empty chunk on errors too, so the source is checked, otherwise a partial copy would be taken as the whole file.
  if (source_file->error() != QFileDevice::NoError) {
    qLog(Error) << "Failed to read from" << source_file->fileName() << ":" << source_file->errorString();
    return false;
  }

  return true;

}

// Returns the modification time of the file in milliseconds, 0 if it does not exist.
// Milliseconds rather than seconds, so changes within the same second can be detected on filesystems with a finer timestamp resolution.
qint64 FileMtimeMsec(const QString &filename) {

  if (filename.isEmpty()) return 0;

  return FileMtimeMsec(QFileInfo(filename));

}

// Like above, for a QFileInfo the caller already has, so the file is not stat'ed again.
qint64 FileMtimeMsec(const QFileInfo &fileinfo) {

  // The time is only got once, and in UTC when possible, since the milliseconds since the epoch don't depend on the time zone, and converting to local time is slower.
  // A file which doesn't exist has no valid time.
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
  const QDateTime mtime = fileinfo.lastModified(QTimeZone::UTC);
#else
  const QDateTime mtime = fileinfo.lastModified();
#endif

  return mtime.isValid() ? mtime.toMSecsSinceEpoch() : 0;

}

// Returns whether the paths are the same directory entry, like paths which only differ in case on case-insensitive filesystems, like FAT, exFAT and CIFS.
// QFileInfo treats paths as case-sensitive on Linux and BSD, also on case-insensitive filesystems, so it doesn't find that they're the same file.
// The paths are not compared as strings, since the filesystem can fold the case differently than Qt, for example "ß" and "SS" are the same on Linux casefold filesystems.
// On Windows, the files are compared by their file IDs, since QFileInfo treats a short 8.3 path and the long path of the same file as different files.
// Unknown is returned when the directory can't be read, or it can't be found which entries the names are.
FileIdentity CompareFiles(const QString &filename1, const QString &filename2) {

#ifdef Q_OS_UNIX
  // The entries themselves are compared, a symbolic link is another entry than the file it links to.
  struct stat stat1 {};
  struct stat stat2 {};
  // A file which doesn't exist is not the same file as another, with any other error, like no permission for the directory, it's not known.
  if (::lstat(QFile::encodeName(filename1).constData(), &stat1) != 0 || ::lstat(QFile::encodeName(filename2).constData(), &stat2) != 0) {
    return errno == ENOENT || errno == ENOTDIR || errno == ENAMETOOLONG ? FileIdentity::Different : FileIdentity::Unknown;
  }
  if (stat1.st_dev != stat2.st_dev || stat1.st_ino != stat2.st_ino) return FileIdentity::Different;

  // The same file can still be separate hard links, which are only the same entry when they're in the same directory.
  // Only the directory of the file itself is compared, since a case-insensitive directory can contain a case-sensitive directory.
  const QFileInfo fileinfo1(filename1);
  const QFileInfo fileinfo2(filename2);
  struct stat dir_stat1 {};
  struct stat dir_stat2 {};
  if (::stat(QFile::encodeName(fileinfo1.absolutePath()).constData(), &dir_stat1) != 0 || ::stat(QFile::encodeName(fileinfo2.absolutePath()).constData(), &dir_stat2) != 0) return FileIdentity::Unknown;
  if (dir_stat1.st_dev != dir_stat2.st_dev || dir_stat1.st_ino != dir_stat2.st_ino) return FileIdentity::Different;

  const QString name1 = fileinfo1.fileName();
  const QString name2 = fileinfo2.fileName();
  if (name1 == name2) return FileIdentity::Same;

  // Without hard links, the file has only one entry, so both names are that entry, the directory is only listed for hard links, since that's slow for large directories, especially on network filesystems.
  if (stat1.st_nlink == 1) return FileIdentity::Same;

  // The file is in the directory, so when it's empty, the directory couldn't be read.
  const QString dir_path = fileinfo1.absolutePath();
  const QStringList entries = QDir(dir_path).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
  if (entries.isEmpty()) return FileIdentity::Unknown;

  // The entries for the file, which are several when there are hard links to it.
  QStringList file_entries;
  for (const QString &entry : entries) {
    struct stat entry_stat {};
    if (::lstat(QFile::encodeName(dir_path + u'/' + entry).constData(), &entry_stat) == 0 && entry_stat.st_dev == stat1.st_dev && entry_stat.st_ino == stat1.st_ino) {
      file_entries << entry;
    }
  }

  // Returns the entry which the name is, the name itself when it's in the directory, like on a case-sensitive filesystem.
  // On a case-insensitive filesystem, the name can be in another case than the entry, then it's the only entry for the file, or with hard links, the only one which Qt finds to only differ in case.
  // Returns an empty string when it can't be found.
  const auto entry_for_name = [&entries, &file_entries](const QString &name) {
    if (entries.contains(name)) return name;
    if (file_entries.count() == 1) return file_entries.first();
    QStringList same_name_entries;
    for (const QString &entry : std::as_const(file_entries)) {
      if (entry.compare(name, Qt::CaseInsensitive) == 0) same_name_entries << entry;
    }
    return same_name_entries.count() == 1 ? same_name_entries.first() : QString();
  };
  const QString entry1 = entry_for_name(name1);
  const QString entry2 = entry_for_name(name2);
  if (entry1.isEmpty() || entry2.isEmpty()) return FileIdentity::Unknown;
  return entry1 == entry2 ? FileIdentity::Same : FileIdentity::Different;
#else
#  ifdef Q_OS_WIN32
  // QFileInfo treats a short 8.3 path and the long path of the same file as different files, so the files are compared by their volume serial number and file ID.
  FileEntryId file_entry_id1;
  FileEntryId file_entry_id2;
  const FileEntryIdResult result1 = GetFileEntryId(filename1, file_entry_id1);
  const FileEntryIdResult result2 = GetFileEntryId(filename2, file_entry_id2);
  if (result1 == FileEntryIdResult::Missing || result2 == FileEntryIdResult::Missing) return FileIdentity::Different;
  if (result1 == FileEntryIdResult::Available && result2 == FileEntryIdResult::Available) {
    if (file_entry_id1.file_id_info.VolumeSerialNumber != file_entry_id2.file_id_info.VolumeSerialNumber || std::memcmp(&file_entry_id1.file_id_info.FileId, &file_entry_id2.file_id_info.FileId, sizeof(FILE_ID_128)) != 0) {
      return FileIdentity::Different;
    }
    // Without hard links, the file has only one entry, so both paths are that entry.
    if (file_entry_id1.links <= 1) return FileIdentity::Same;
    // Separate hard links to the same file are different entries, they're compared by their normalized paths.
    if (file_entry_id1.final_path.isEmpty() || file_entry_id2.final_path.isEmpty()) return FileIdentity::Unknown;
    return file_entry_id1.final_path == file_entry_id2.final_path ? FileIdentity::Same : FileIdentity::Different;
  }
  // When the filesystem has no file IDs, or the files can't be opened, the paths are compared by QFileInfo, which compares them case-insensitively.
  // The short 8.3 names are replaced by the long names first, otherwise a short path to the same file would be another file.
  return QFileInfo(LongPathName(filename1)) == QFileInfo(LongPathName(filename2)) ? FileIdentity::Same : FileIdentity::Different;
#  else
  // QFileInfo compares paths case-insensitively when the filesystem is case-insensitive.
  return QFileInfo(filename1) == QFileInfo(filename2) ? FileIdentity::Same : FileIdentity::Different;
#  endif
#endif

}

// Returns true when the path is the directory, or a path in it, only the paths are compared, so they don't have to exist.
bool PathInDirectory(const QString &path, const QString &directory_path) {

  if (path == directory_path) return true;
  return path.startsWith(directory_path.endsWith(u'/') ? directory_path : directory_path + u'/');

}

// Returns true when both files exist and have the same contents.
bool FilesHaveSameContents(const QString &filename1, const QString &filename2) {

  const qint64 size = QFileInfo(filename1).size();
  if (size != QFileInfo(filename2).size()) return false;

  QFile file1(filename1);
  QFile file2(filename2);
  if (!file1.open(QIODevice::ReadOnly) || !file2.open(QIODevice::ReadOnly)) return false;

  // The files are compared in chunks, and a read which fails or is incomplete is a difference, two failed reads would otherwise be the same empty data.
  qint64 remaining = size;
  while (remaining > 0) {
    const qint64 chunk_size = std::min(kFileChunkSize, remaining);
    const QByteArray data1 = file1.read(chunk_size);
    const QByteArray data2 = file2.read(chunk_size);
    if (data1.size() != chunk_size || data2.size() != chunk_size || data1 != data2) return false;
    remaining -= chunk_size;
  }

  // Both files must end after the compared contents, without read errors, a file which has grown since the sizes were compared is not the same.
  if (!file1.read(1).isEmpty() || !file2.read(1).isEmpty()) return false;

  return file1.error() == QFileDevice::NoError && file2.error() == QFileDevice::NoError;

}

// Returns the SHA-1 hash of the contents of the file, or an empty hash when the file can't be read.
QByteArray FileSha1(const QString &filename) {

  QFile file(filename);
  if (!file.open(QIODevice::ReadOnly)) return QByteArray();

  QCryptographicHash hash(QCryptographicHash::Sha1);
  if (!hash.addData(&file) || file.error() != QFileDevice::NoError) return QByteArray();

  return hash.result();

}

}  // namespace Utilities
