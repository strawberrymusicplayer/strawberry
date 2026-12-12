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

#ifndef CREDENTIALSUTILS_H
#define CREDENTIALSUTILS_H

#include <QByteArray>
#include <QString>

namespace Utilities {

QString MaybeDecryptApiCredential(const QString &value);
// Returns the API credential decrypted with the key from the passphrase, or an empty string when it can't be decrypted, like with another key than the one it was encrypted with.
QString DecryptApiCredential(const QString &value, const QByteArray &passphrase);

}  // namespace Utilities

#endif  // CREDENTIALSUTILS_H
