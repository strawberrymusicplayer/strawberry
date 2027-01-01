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

#include <array>
#include <cmath>

#include <QtGlobal>
#include <QObject>
#include <QCoreApplication>
#include <QByteArray>
#include <QString>
#include <QLocale>
#include <QStringList>
#include <QRegularExpression>
#include <QRegularExpressionMatch>
#include <QRegularExpressionMatchIterator>
#include <QMetaObject>
#include <QMetaEnum>

#include "strutils.h"

using namespace Qt::Literals::StringLiterals;

namespace Utilities {

// Returns the size with the unit, the number is formatted with the locale.
QString PrettySize(const quint64 bytes, const QLocale &locale) {

  if (bytes < 1000) {
    return QObject::tr("%n byte(s)", nullptr, static_cast<int>(bytes));
  }

  // The unit is chosen after rounding to one decimal, so 999999 bytes is "1.0 MB", not "1000.0 KB".
  // The units go up to EB, which is above the largest size, so the size is never more than 1000 of a unit.
  // The units are translated with the number, since some languages use other units, like "Ko" in French, and other spacing.
  static constexpr std::array<const char*, 6> kUnits = { QT_TRANSLATE_NOOP("QObject", "%1 KB"), QT_TRANSLATE_NOOP("QObject", "%1 MB"), QT_TRANSLATE_NOOP("QObject", "%1 GB"), QT_TRANSLATE_NOOP("QObject", "%1 TB"), QT_TRANSLATE_NOOP("QObject", "%1 PB"), QT_TRANSLATE_NOOP("QObject", "%1 EB") };
  double size = static_cast<double>(bytes) / 1000.0;
  size_t unit = 0;
  while (unit + 1 < kUnits.size() && std::round(size * 10.0) / 10.0 >= 1000.0) {
    size /= 1000.0;
    ++unit;
  }

  return QCoreApplication::translate("QObject", kUnits[unit]).arg(locale.toString(size, 'f', 1));

}

QString PrettySize(const QSize size) {
  return QString::number(size.width()) + QLatin1Char('x') + QString::number(size.height());
}

// Returns the translation of a text with a plural form, like "%n song(s)", for the count.
// When it isn't translated, the English text is used instead, so "1 song" is shown and not "1 song(s)".
QString CountText(const char *context, const char *source_text, const int count, const QString &english_singular, const QString &english_plural) {

  const QString text = QCoreApplication::translate(context, source_text, nullptr, count);
  if (text != QString::fromLatin1(source_text).replace("%n"_L1, QString::number(count))) return text;

  return (count == 1 ? english_singular : english_plural).arg(count);

}

QString PathWithoutFilenameExtension(const QString &filename) {
  if (filename.section(u'/', -1, -1).contains(u'.')) return filename.section(u'.', 0, -2);
  return filename;
}

QString FiddleFileExtension(const QString &filename, const QString &new_extension) {
  return PathWithoutFilenameExtension(filename) + QLatin1Char('.') + new_extension;
}

// Shortcut for getting a Qt-aware enum value as a string.
// Pass in the QMetaObject of the class that owns the enum, the string name of the enum and a valid value from that enum.
const char *EnumToString(const QMetaObject &meta, const char *name, const int value) {

  int index = meta.indexOfEnumerator(name);
  if (index == -1) return "[UnknownEnum]";
  QMetaEnum metaenum = meta.enumerator(index);
  const char *result = metaenum.valueToKey(value);
  if (!result) return "[UnknownEnumValue]";
  return result;

}

QStringList Prepend(const QString &text, const QStringList &list) {

  QStringList ret(list);
  for (int i = 0; i < ret.count(); ++i) ret[i].prepend(text);
  return ret;

}

QStringList Updateify(const QStringList &list) {

  QStringList ret(list);
  for (int i = 0; i < ret.count(); ++i) ret[i].prepend(ret[i] + " = :"_L1);
  return ret;

}

// Replaces some HTML entities with their normal characters.
QString DecodeHtmlEntities(const QString &text) {

  // Decode in one pass over the text, so the result of decoding an entity is not decoded again, e.g. "&amp;lt;" must become "&lt;", and "&#38;amp;" must become "&amp;".
  static const QRegularExpression regex_entity(u"&(quot|#34|apos|#39|#x27|lt|#60|gt|#62|amp|#38);"_s);

  QString decoded;
  decoded.reserve(text.size());
  qsizetype last_end = 0;
  for (QRegularExpressionMatchIterator it = regex_entity.globalMatch(text); it.hasNext();) {
    const QRegularExpressionMatch match = it.next();
    decoded.append(QStringView(text).mid(last_end, match.capturedStart() - last_end));
    const QStringView entity = match.capturedView(1);
    if (entity == "quot"_L1 || entity == "#34"_L1) decoded.append(u'"');
    else if (entity == "apos"_L1 || entity == "#39"_L1 || entity == "#x27"_L1) decoded.append(u'\'');
    else if (entity == "lt"_L1 || entity == "#60"_L1) decoded.append(u'<');
    else if (entity == "gt"_L1 || entity == "#62"_L1) decoded.append(u'>');
    else decoded.append(u'&');
    last_end = match.capturedEnd();
  }
  decoded.append(QStringView(text).mid(last_end));

  return decoded;

}

// Returns the plain text strings as HTML, escaped, with a line break after each.
QString StringListToHTML(const QStringList &string_list) {

  QString html;
  for (const QString &string : string_list) {
    html += string.toHtmlEscaped() + "<br />"_L1;
  }

  return html;

}

}  // namespace Utilities
