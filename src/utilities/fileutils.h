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

#ifndef FILEUTILS_H
#define FILEUTILS_H

#include <optional>

#include <QtGlobal>
#include <QByteArray>
#include <QString>
#include <QFileDevice>

class QIODevice;
class QFile;
class QFileInfo;

namespace Utilities {

#ifdef Q_OS_WIN32
// Returns the absolute native path with the long path prefix, so a path longer than MAX_PATH can be used with the Windows API, like Qt does for files.
// The prefix turns off the normalization of the path, so the path is normalized first, the same way as Windows does it for a path without the prefix.
QString LongNativePath(const QString &path);
#endif

QByteArray ReadDataFromFile(const QString &filename);
bool Copy(QIODevice *source, QIODevice *destination);
bool CopyRecursive(const QString &source, const QString &destination);
// Removes the directory with everything in it, also read-only files and directories, links are removed, not followed.
bool RemoveRecursive(const QString &path, QString &error);
// Removes the file, also when it's read-only, which can't be removed on Windows without making it writable, returns true when the file is gone.
// A link or shortcut is removed, not the file it links to.
// A locked file, or a file in a locked directory, is not unlocked, the error says it's locked.
bool RemoveFileAlsoReadOnly(const QString &filename, QString &error);
bool RemoveFileAlsoReadOnly(const QString &filename);
// Returns the permissions of the file, to give a copy of the file the same permissions, or nothing when the file can't be read, for example when it was removed.
// The permissions for the current user are left out, they're from what the user can do with the file, like writing a read-only file as root, but setting them sets the permissions of the owner.
std::optional<QFileDevice::Permissions> FilePermissions(const QString &filename);
// Returns the permissions of the open file, like the overload with the filename, or nothing when they can't be read.
// On Unix they're only read from the open file itself, so they're the permissions of the file that is read, also when it's removed or replaced by another file.
std::optional<QFileDevice::Permissions> FilePermissions(const QFileDevice &file);
// Returns true when the path is on a GVFS FUSE mount (GNOME's virtual filesystem, e.g. /run/user/<uid>/gvfs/... or the older ~/.gvfs/...).
// Those mounts expose backends such as sftp, smb and mtp that do not support random, in-place writes; the whole file has to be rewritten instead.
// Ordinary FUSE filesystems like sshfs do support in-place writes.
bool FilenameOnGVFS(const QString &filename);
// Returns true when the filename is a device name Windows reserves, also with an extension, like "CON" or "com1.txt", including the superscript digits ¹, ² and ³ after COM and LPT.
bool IsWindowsReservedFilename(const QString &filename);
// Removes the leading whitespace and dots, a filename starting with a dot is a hidden file, and a name of only dots like ".." points to another directory.
QString RemoveInvalidFilenamePrefix(QString filename);
bool CopyFileContents(const QString &source, const QString &destination);
// Copies the contents of the open source file to the open destination file, and writes it to the storage, so write errors are reported, also the deferred ones.
bool CopyFileContents(QFile *source_file, QFile *destination_file);
// Copies the rest of the open source file to the open destination file in chunks, so large files are not held in memory, without flushing it or writing it to the storage.
// Returns false when reading fails, or when writing fails or writes less than it was given.
bool CopyFileData(QFile *source_file, QFileDevice *destination_file);

// Returns true when the existing directories are the same directory on the filesystem, also when their paths differ in case or links.
bool IsSameDirectory(const QString &directory1, const QString &directory2);

// Returns a key which is the same for all paths to the existing directory, also paths which differ in case or links, so directories can be looked up without comparing them all with IsSameDirectory().
// The key is empty when the directory has no ID on the filesystem, or it can't be read.
QByteArray DirectoryKey(const QString &directory);

// Returns true when the existing file or directory is inside the existing directory, but not the directory itself.
// The path is resolved first, then its parent directories are compared with the directory by their keys from DirectoryKey(), or with IsSameDirectory() when they have no key.
bool PathIsInsideDirectory(const QString &path, const QString &directory);
// Returns true when the existing path is the existing directory, or inside it, like IsSameDirectory() or PathIsInsideDirectory(), but the directory is only read once.
bool PathIsSameOrInsideDirectory(const QString &path, const QString &directory);

// Returns true when the path is the directory, or a path in it, only the paths are compared, so they don't have to exist.
bool PathInDirectory(const QString &path, const QString &directory_path);

// Returns true when both files exist and have the same contents.
bool FilesHaveSameContents(const QString &filename1, const QString &filename2);

// Returns the SHA-1 hash of the contents of the file, or an empty hash when the file can't be read.
QByteArray FileSha1(const QString &filename);

enum class FileIdentity {
  Different,
  Same,
  Unknown,
};

// Returns whether the paths are the same directory entry, like paths which only differ in case on case-insensitive filesystems, like FAT, exFAT and CIFS.
// QFileInfo treats paths as case-sensitive on Linux and BSD, also on case-insensitive filesystems, so it doesn't find that they're the same file.
// The paths are not compared as strings, since the filesystem can fold the case differently than Qt, for example "ß" and "SS" are the same on Linux casefold filesystems.
// On Windows, the files are compared by their file IDs, since QFileInfo treats a short 8.3 path and the long path of the same file as different files.
// Unknown is returned when the directory can't be read, or it can't be found which entries the names are.
FileIdentity CompareFiles(const QString &filename1, const QString &filename2);

// Returns the modification time of the file in milliseconds, 0 if it does not exist.
// Milliseconds rather than seconds, so changes within the same second can be detected on filesystems with a finer timestamp resolution.
qint64 FileMtimeMsec(const QString &filename);
// Like above, for a QFileInfo the caller already has, so the file is not stat'ed again.
qint64 FileMtimeMsec(const QFileInfo &fileinfo);

}  // namespace Utilities

#endif  // FILEUTILS_H
