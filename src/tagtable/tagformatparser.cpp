/*
 * Strawberry Music Player
 * Copyright 2026, Strawberrytag contributors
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

#include "tagformatparser.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <QRegularExpressionMatch>

using namespace Qt::Literals::StringLiterals;

namespace TagFormatParser {

namespace {

const QRegularExpression &PlaceholderRegex() {
  static const QRegularExpression regex(u"%([A-Za-z0-9_]+)%"_s);
  return regex;
}

}  // namespace

QStringList Placeholders(const QString &pattern) {

  QStringList fields;
  QRegularExpressionMatchIterator it = PlaceholderRegex().globalMatch(pattern);
  while (it.hasNext()) {
    fields << it.next().captured(1).toLower();
  }
  return fields;

}

bool IsValidPattern(const QString &pattern, const QStringList &known_fields) {

  const QStringList fields = Placeholders(pattern);
  if (fields.isEmpty()) return false;
  for (const QString &field : fields) {
    if (field != QLatin1String(kDummyField) && !known_fields.contains(field)) return false;
  }
  return true;

}

std::optional<QMap<QString, QString>> ParseFilename(const QString &pattern, const QString &filepath) {

  QString normalized_pattern = pattern;
  normalized_pattern.replace(u'\\', u'/');
  while (normalized_pattern.startsWith(u'/')) normalized_pattern.remove(0, 1);
  if (normalized_pattern.isEmpty()) return std::nullopt;

  // The file name without extension and as many parent directories as the pattern has levels.
  QString path = filepath;
  path.replace(u'\\', u'/');
  const QFileInfo fileinfo(path);
  QString subject = fileinfo.completeBaseName();
  if (!fileinfo.suffix().isEmpty() && fileinfo.fileName().endsWith(u'.' + fileinfo.suffix())) {
    subject = fileinfo.fileName().left(fileinfo.fileName().length() - fileinfo.suffix().length() - 1);
  }
  const qsizetype levels = normalized_pattern.count(u'/');
  if (levels > 0) {
    // QFileInfo::path() returns "." for a file name without directory, it's not a directory of the file, so the directories are taken from the path itself.
    const qsizetype last_slash = path.lastIndexOf(u'/');
    QStringList dirs = last_slash > 0 ? path.left(last_slash).split(u'/', Qt::SkipEmptyParts) : QStringList();
    dirs.removeAll(u"."_s);
    if (dirs.count() < levels) return std::nullopt;
    dirs = dirs.mid(dirs.count() - levels);
    subject = dirs.join(u'/') + u'/' + subject;
  }

  // Build a regular expression from the pattern, the literal text is escaped, and each placeholder matches as little as possible, the last one everything left.
  QString regex_pattern = u"^"_s;
  QStringList group_fields;
  qsizetype pos = 0;
  QRegularExpressionMatchIterator it = PlaceholderRegex().globalMatch(normalized_pattern);
  while (it.hasNext()) {
    const QRegularExpressionMatch match = it.next();
    regex_pattern += QRegularExpression::escape(normalized_pattern.mid(pos, match.capturedStart() - pos));
    const QString field = match.captured(1).toLower();
    // A placeholder doesn't match across directories.
    if (field == QLatin1String(kDummyField)) {
      regex_pattern += u"[^/]*?"_s;
    }
    else {
      regex_pattern += u"(?<g%1>[^/]*?)"_s.arg(group_fields.count());
      group_fields << field;
    }
    pos = match.capturedEnd();
  }
  regex_pattern += QRegularExpression::escape(normalized_pattern.mid(pos));
  regex_pattern += u"$"_s;

  if (group_fields.isEmpty()) return std::nullopt;

  const QRegularExpression regex(regex_pattern, QRegularExpression::UseUnicodePropertiesOption);
  if (!regex.isValid()) return std::nullopt;

  const QRegularExpressionMatch match = regex.match(subject);
  if (!match.hasMatch()) return std::nullopt;

  QMap<QString, QString> values;
  for (int i = 0; i < group_fields.count(); ++i) {
    const QString value = match.captured(u"g%1"_s.arg(i)).trimmed();
    // When a field is in the pattern more than once, the first non-empty value is used.
    if (!values.contains(group_fields[i]) || values.value(group_fields[i]).isEmpty()) {
      values.insert(group_fields[i], value);
    }
  }

  return values;

}

QString Format(const QString &format, const std::function<std::optional<QString>(const QString &field)> &value) {

  QString result;
  result.reserve(format.length());

  qsizetype i = 0;
  while (i < format.length()) {
    const QChar c = format.at(i);
    if (c != u'%') {
      result += c;
      ++i;
      continue;
    }
    // "%%" is a literal percent sign.
    if (i + 1 < format.length() && format.at(i + 1) == u'%') {
      result += u'%';
      i += 2;
      continue;
    }
    const qsizetype end = format.indexOf(u'%', i + 1);
    if (end == -1) {
      result += format.mid(i);
      break;
    }
    const QString field = format.mid(i + 1, end - i - 1);
    static const QRegularExpression field_regex(u"^[A-Za-z0-9_]+$"_s);
    const bool is_placeholder = field_regex.match(field).hasMatch();
    const std::optional<QString> field_value = is_placeholder ? value(field.toLower()) : std::nullopt;
    if (field_value.has_value()) {
      result += field_value.value();
      i = end + 1;
    }
    else if (is_placeholder) {
      // An unknown placeholder is kept as it is, its closing percent sign is not the start of the next placeholder.
      result += format.mid(i, end - i + 1);
      i = end + 1;
    }
    else {
      // Not a placeholder, keep the percent sign and continue after it.
      result += c;
      ++i;
    }
  }

  return result;

}

QString SanitizeFilename(const QString &filename) {

  QString result = filename;
  static const QRegularExpression invalid_chars(u"[/\\\\:*?\"<>|\\x00-\\x1F]"_s);
  result.replace(invalid_chars, u"_"_s);
  result = result.trimmed();
  // Trailing dots and spaces are not allowed on Windows filesystems.
  while (result.endsWith(u'.') || result.endsWith(u' ')) result.chop(1);
  return result;

}

}  // namespace TagFormatParser
