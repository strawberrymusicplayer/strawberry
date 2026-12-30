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
#include <QDeadlineTimer>

class QIODevice;
class QFile;
class QFileInfo;

namespace Utilities {

#ifdef Q_OS_WIN32
QString LongNativePath(const QString &path);
bool WaitUntilFileCanBeDeleted(const QString &filename, const QDeadlineTimer &deadline);
#endif

QByteArray ReadDataFromFile(const QString &filename);
bool Copy(QIODevice *source, QIODevice *destination);
bool CopyRecursive(const QString &source, const QString &destination);
bool RemoveRecursive(const QString &path, QString &error);
bool RemoveFileAlsoReadOnly(const QString &filename, QString &error);
bool RemoveFileAlsoReadOnly(const QString &filename);
std::optional<QFileDevice::Permissions> FilePermissions(const QString &filename);
std::optional<QFileDevice::Permissions> FilePermissions(const QFileDevice &file);
bool FilenameOnGVFS(const QString &filename);
bool IsWindowsReservedFilename(const QString &filename);
QString RemoveInvalidFilenamePrefix(QString filename);
bool CopyFileContents(const QString &source, const QString &destination);
bool CopyFileContents(QFile *source_file, QFile *destination_file);
bool CopyFileData(QFile *source_file, QFileDevice *destination_file);

bool IsSameDirectory(const QString &directory1, const QString &directory2);

QByteArray DirectoryKey(const QString &directory);

bool PathIsInsideDirectory(const QString &path, const QString &directory);
bool PathIsSameOrInsideDirectory(const QString &path, const QString &directory);

bool PathInDirectory(const QString &path, const QString &directory_path);

bool FilesHaveSameContents(const QString &filename1, const QString &filename2);

QByteArray FileSha1(const QString &filename);

enum class FileIdentity {
  Different,
  Same,
  Unknown,
};

FileIdentity CompareFiles(const QString &filename1, const QString &filename2);

qint64 FileMtimeMsec(const QString &filename);
qint64 FileMtimeMsec(const QFileInfo &fileinfo);

}  // namespace Utilities

#endif  // FILEUTILS_H
