/*
 * Strawberry Music Player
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

#ifndef FILEREFFACTORY_H
#define FILEREFFACTORY_H

#include <QtGlobal>
#include <QString>

namespace TagLib {
class IOStream;
class FileRef;
}  // namespace TagLib

// Creates the TagLib streams and file references used by the tagger.
class FileRefFactory {
 public:
  FileRefFactory();
  virtual ~FileRefFactory();

  virtual TagLib::IOStream *GetReadOnlyStream(const QString &filename) = 0;
  virtual TagLib::IOStream *GetReadWriteStream(const QString &filename) = 0;
  virtual TagLib::FileRef *GetFileRef(TagLib::IOStream *iostream) = 0;

 private:
  Q_DISABLE_COPY(FileRefFactory)
};

#endif  // FILEREFFACTORY_H
