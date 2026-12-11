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

#ifndef TAGLIBFILEREFFACTORY_H
#define TAGLIBFILEREFFACTORY_H

#include <QtGlobal>
#include <QString>

#include "filereffactory.h"

class TagLibFileRefFactory : public FileRefFactory {
 public:
  TagLibFileRefFactory() = default;

  TagLib::IOStream *GetReadOnlyStream(const QString &filename) override;
  TagLib::IOStream *GetReadWriteStream(const QString &filename) override;
  TagLib::FileRef *GetFileRef(TagLib::IOStream *iostream) override;

 private:
  Q_DISABLE_COPY(TagLibFileRefFactory)
};

#endif  // TAGLIBFILEREFFACTORY_H
