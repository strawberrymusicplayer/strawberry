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

#include <QByteArray>
#include <QString>
#include <QLatin1String>
#include <QMimeDatabase>
#include <QMimeType>

#include "mimeutils.h"

namespace Utilities {

QString MimeTypeFromData(const QByteArray &data) {

  if (data.isEmpty()) return QString();

  return QMimeDatabase().mimeTypeForData(data).name();

}

// Returns the MIME type of a Content-Type header, without the parameters, like "; charset=utf-8", and with the name of the MIME type instead of an alias, also "image/jpeg" for the non-standard "image/jpg".
QString MimeTypeFromContentType(const QString &content_type) {

  // The MIME type is compared with the lists of supported MIME types, which have the names, so spaces around it and aliases would not be found.
  const QString name = content_type.section(u';', 0, 0).trimmed().toLower();
  if (name.isEmpty()) return QString();

  // "image/jpg" is not a MIME type, but some servers send it, and the MIME database doesn't have it as an alias.
  if (name == QLatin1String("image/jpg")) return QStringLiteral("image/jpeg");

  const QMimeType mimetype = QMimeDatabase().mimeTypeForName(name);
  return mimetype.isValid() ? mimetype.name() : name;

}

}  // namespace Utilities
