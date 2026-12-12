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

#include <algorithm>
#include <limits>

#include <unicode/translit.h>
#include <unicode/unistr.h>

#include <QChar>
#include <QString>

#include "includes/scoped_ptr.h"
#include "transliterate.h"

namespace Utilities {

QString Transliterate(const QString &accented_str) {

  // Transliterating doesn't change ASCII, and most text is ASCII, like most tags, so it's returned without going through ICU, which is slow.
  if (std::all_of(accented_str.cbegin(), accented_str.cend(), [](const QChar c) { return c.unicode() < 0x80; })) return accented_str;

  // The transliterator is not thread-safe, so each thread has its own, and when it can't be created, it's not tried again for every string.
  static thread_local ScopedPtr<icu::Transliterator> transliterator;
  static thread_local bool transliterator_failed = false;
  if (!transliterator && !transliterator_failed) {
    UErrorCode errorcode = U_ZERO_ERROR;
    transliterator.reset(icu::Transliterator::createInstance("Any-Latin; Latin-ASCII;", UTRANS_FORWARD, errorcode));
    if (U_FAILURE(errorcode)) transliterator.reset();
    transliterator_failed = !transliterator;
  }

  if (!transliterator || accented_str.size() > std::numeric_limits<int32_t>::max()) return accented_str;

  // QString and icu::UnicodeString are both UTF-16, so the text is copied without converting it.
  icu::UnicodeString ustring(reinterpret_cast<const UChar*>(accented_str.constData()), static_cast<int32_t>(accented_str.size()));
  transliterator->transliterate(ustring);
  if (ustring.isBogus()) return accented_str;

  return QString(reinterpret_cast<const QChar*>(ustring.getBuffer()), ustring.length());

}

}  // namespace Utilities
