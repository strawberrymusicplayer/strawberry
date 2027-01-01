/*
 * Strawberry Music Player
 * Copyright 2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <array>

#include <QChar>
#include <QString>
#include <QStringView>
#include <QRegularExpression>
#include <QRegularExpressionMatch>
#include <QRegularExpressionMatchIterator>

#include "htmlutils.h"

using namespace Qt::Literals::StringLiterals;

namespace {

struct HtmlEntity {
  const char *name;
  char16_t character;
};

constexpr std::array<HtmlEntity, 42> kHtmlEntities = {{
  {"quot", 0x0022},
  {"amp", 0x0026},
  {"apos", 0x0027},
  {"lt", 0x003C},
  {"gt", 0x003E},
  {"OElig", 0x0152},
  {"oelig", 0x0153},
  {"Scaron", 0x0160},
  {"scaron", 0x0161},
  {"Yuml", 0x0178},
  {"fnof", 0x0192},
  {"circ", 0x02C6},
  {"tilde", 0x02DC},
  {"ensp", 0x2002},
  {"emsp", 0x2003},
  {"thinsp", 0x2009},
  {"zwnj", 0x200C},
  {"zwj", 0x200D},
  {"lrm", 0x200E},
  {"rlm", 0x200F},
  {"ndash", 0x2013},
  {"mdash", 0x2014},
  {"lsquo", 0x2018},
  {"rsquo", 0x2019},
  {"sbquo", 0x201A},
  {"ldquo", 0x201C},
  {"rdquo", 0x201D},
  {"bdquo", 0x201E},
  {"dagger", 0x2020},
  {"Dagger", 0x2021},
  {"bull", 0x2022},
  {"hellip", 0x2026},
  {"permil", 0x2030},
  {"prime", 0x2032},
  {"Prime", 0x2033},
  {"lsaquo", 0x2039},
  {"rsaquo", 0x203A},
  {"oline", 0x203E},
  {"frasl", 0x2044},
  {"euro", 0x20AC},
  {"trade", 0x2122},
  {"minus", 0x2212}
}};

// The entities for the characters from 160 to 255.
constexpr std::array<const char*, 96> kHtmlEntitiesLatin1 = {
  "nbsp",
  "iexcl",
  "cent",
  "pound",
  "curren",
  "yen",
  "brvbar",
  "sect",
  "uml",
  "copy",
  "ordf",
  "laquo",
  "not",
  "shy",
  "reg",
  "macr",
  "deg",
  "plusmn",
  "sup2",
  "sup3",
  "acute",
  "micro",
  "para",
  "middot",
  "cedil",
  "sup1",
  "ordm",
  "raquo",
  "frac14",
  "frac12",
  "frac34",
  "iquest",
  "Agrave",
  "Aacute",
  "Acirc",
  "Atilde",
  "Auml",
  "Aring",
  "AElig",
  "Ccedil",
  "Egrave",
  "Eacute",
  "Ecirc",
  "Euml",
  "Igrave",
  "Iacute",
  "Icirc",
  "Iuml",
  "ETH",
  "Ntilde",
  "Ograve",
  "Oacute",
  "Ocirc",
  "Otilde",
  "Ouml",
  "times",
  "Oslash",
  "Ugrave",
  "Uacute",
  "Ucirc",
  "Uuml",
  "Yacute",
  "THORN",
  "szlig",
  "agrave",
  "aacute",
  "acirc",
  "atilde",
  "auml",
  "aring",
  "aelig",
  "ccedil",
  "egrave",
  "eacute",
  "ecirc",
  "euml",
  "igrave",
  "iacute",
  "icirc",
  "iuml",
  "eth",
  "ntilde",
  "ograve",
  "oacute",
  "ocirc",
  "otilde",
  "ouml",
  "divide",
  "oslash",
  "ugrave",
  "uacute",
  "ucirc",
  "uuml",
  "yacute",
  "thorn",
  "yuml"
};

// The characters from 128 to 159 in Windows-1252, HTML uses them for these numbers.
constexpr std::array<char16_t, 32> kWindows1252Characters = { 0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178 };

}  // namespace

namespace Utilities {

// Returns the character for the number of an HTML entity, or 0 when the number isn't a character which can be in a text.
static char32_t HtmlEntityCharacter(const char32_t number) {

  if (number >= 128 && number < 160) return kWindows1252Characters[number - 128];
  if ((number < 32 && number != '\t' && number != '\n' && number != '\r') || number == 127 || (number >= 0xD800 && number <= 0xDFFF) || number > QChar::LastValidCodePoint) return 0;

  return number;

}

// Returns the character for the name of an HTML entity, or 0 when the name isn't known.
static char32_t HtmlEntityCharacter(const QStringView name) {

  for (const HtmlEntity &entity : kHtmlEntities) {
    if (name == QLatin1String(entity.name)) return entity.character;
  }
  for (size_t i = 0; i < kHtmlEntitiesLatin1.size(); ++i) {
    if (name == QLatin1String(kHtmlEntitiesLatin1[i])) return static_cast<char32_t>(160 + i);
  }

  return 0;

}

// Replaces HTML entities with their normal characters, and a non-breaking space with a normal space. Unknown entities are kept.
QString DecodeHtmlEntities(const QString &text) {

  // Decode in one pass over the text, so the result of decoding an entity is not decoded again, e.g. "&amp;lt;" must become "&lt;", and "&#38;amp;" must become "&amp;".
  static const QRegularExpression regex_entity(u"&(?:#([0-9]{1,7})|#[xX]([0-9a-fA-F]{1,6})|([a-zA-Z]{2,8}[0-9]{0,2}));"_s);

  QString decoded;
  decoded.reserve(text.size());
  qsizetype last_end = 0;
  for (QRegularExpressionMatchIterator it = regex_entity.globalMatch(text); it.hasNext();) {
    const QRegularExpressionMatch match = it.next();
    char32_t character = 0;
    if (match.hasCaptured(1)) character = HtmlEntityCharacter(static_cast<char32_t>(match.capturedView(1).toUInt()));
    else if (match.hasCaptured(2)) character = HtmlEntityCharacter(static_cast<char32_t>(match.capturedView(2).toUInt(nullptr, 16)));
    else character = HtmlEntityCharacter(match.capturedView(3));
    if (character == 0) continue;
    if (character == QChar::Nbsp) character = U' ';
    decoded.append(QStringView(text).mid(last_end, match.capturedStart() - last_end));
    decoded.append(QString::fromUcs4(&character, 1));
    last_end = match.capturedEnd();
  }
  decoded.append(QStringView(text).mid(last_end));

  return decoded;

}

}  // namespace Utilities
