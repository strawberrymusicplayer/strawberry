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

#ifndef TAGFORMATPARSER_H
#define TAGFORMATPARSER_H

#include <functional>
#include <optional>

#include <QString>
#include <QStringList>
#include <QMap>

// Mp3tag-like format strings with placeholders like %artist%, used by the converters of the tag table.
namespace TagFormatParser {

// The placeholder which matches any text without assigning it to a field, like in Mp3tag.
inline constexpr char kDummyField[] = "dummy";

// Returns the field names of the placeholders in the pattern, in order, like {"track", "artist", "title"} for "%track% - %artist% - %title%".
QStringList Placeholders(const QString &pattern);

// Returns whether the pattern has at least one placeholder and only known fields (or %dummy%).
bool IsValidPattern(const QString &pattern, const QStringList &known_fields);

// Parses the values of the fields from a file path with a pattern like "%track% - %artist% - %title%", which is matched against the file name without extension.
// A pattern with "/" (or "\") is matched against as many directory levels as it has, like "%artist%/%album%/%track% %title%".
// Returns the values by field, without the %dummy% placeholders and trimmed, or nothing when the path doesn't match the pattern.
std::optional<QMap<QString, QString>> ParseFilename(const QString &pattern, const QString &filepath);

// Formats a string by replacing the placeholders like %artist% with the values given by the value function.
// "%%" is a literal "%", unknown or unclosed placeholders are kept as they are.
QString Format(const QString &format, const std::function<std::optional<QString>(const QString &field)> &value);

// Replaces the characters which are not allowed in file names on common filesystems.
QString SanitizeFilename(const QString &filename);

}  // namespace TagFormatParser

#endif  // TAGFORMATPARSER_H
