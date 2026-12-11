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

#include <taglib/fileref.h>
#include <taglib/tfilestream.h>
#include <taglib/tiostream.h>

#include <QtGlobal>
#include <QString>
#include <QFile>

#include "taglibfilereffactory.h"

TagLib::IOStream *TagLibFileRefFactory::GetReadOnlyStream(const QString &filename) {

#ifdef Q_OS_WIN32
  return new TagLib::FileStream(filename.toStdWString().c_str(), true);
#else
  return new TagLib::FileStream(QFile::encodeName(filename).constData(), true);
#endif

}

TagLib::IOStream *TagLibFileRefFactory::GetReadWriteStream(const QString &filename) {

#ifdef Q_OS_WIN32
  return new TagLib::FileStream(filename.toStdWString().c_str(), false);
#else
  return new TagLib::FileStream(QFile::encodeName(filename).constData(), false);
#endif

}

TagLib::FileRef *TagLibFileRefFactory::GetFileRef(TagLib::IOStream *iostream) {

  return new TagLib::FileRef(iostream);

}
