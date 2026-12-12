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

#ifndef MIMEUTILS_H
#define MIMEUTILS_H

#include <QByteArray>
#include <QString>

namespace Utilities {

QString MimeTypeFromData(const QByteArray &data);
// Returns the MIME type of a Content-Type header, without the parameters, like "; charset=utf-8", and with the name of the MIME type instead of an alias, also "image/jpeg" for the non-standard "image/jpg".
QString MimeTypeFromContentType(const QString &content_type);

}  //  namespace Utilities

#endif  // MIMEUTILS_H
