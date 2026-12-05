/*
 * Strawberry Music Player
 * This file was part of Clementine.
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

#include "config.h"

#include <QString>
#include <QChar>
#include <QStringList>
#include <QHash>
#include <QRegularExpression>
#include <QFileInfo>
#include <QValidator>

#include "constants/filenameconstants.h"
#include "constants/timeconstants.h"
#include "utilities/transliterate.h"
#include "core/song.h"

#include "organizeformat.h"
#include "organizeformatvalidator.h"

using namespace Qt::Literals::StringLiterals;

namespace {
// Replaces the slashes from replacing non ASCII characters in tag values, it's a non ASCII character without a replacement, so it's removed with the other non ASCII characters in the whole path.
constexpr QChar kRemovedCharacter(0xE000);
}  // namespace

const char OrganizeFormat::kBlockPattern[] = "\\{([^{}]+)\\}";
const char OrganizeFormat::kTagPattern[] = "\\%([a-zA-Z]*)";

const QStringList OrganizeFormat::kKnownTags = QStringList() << u"title"_s
                                                             << u"album"_s
                                                             << u"artist"_s
                                                             << u"artistinitial"_s
                                                             << u"albumartist"_s
                                                             << u"composer"_s
                                                             << u"track"_s
                                                             << u"disc"_s
                                                             << u"year"_s
                                                             << u"originalyear"_s
                                                             << u"genre"_s
                                                             << u"comment"_s
                                                             << u"length"_s
                                                             << u"bitrate"_s
                                                             << u"samplerate"_s
                                                             << u"bitdepth"_s
                                                             << u"extension"_s
                                                             << u"performer"_s
                                                             << u"grouping"_s
                                                             << u"lyrics"_s;

const QStringList OrganizeFormat::kUniqueTags = QStringList() << u"title"_s
                                                              << u"track"_s;

OrganizeFormat::OrganizeFormat(const QString &format)
    : format_(format),
      remove_problematic_(false),
      remove_non_fat_(false),
      remove_non_ascii_(false),
      allow_ascii_ext_(false),
      replace_spaces_(true) {}

void OrganizeFormat::set_format(const QString &v) {
  format_ = v;
  format_.replace(u'\\', u'/');
}

bool OrganizeFormat::IsValid() const {

  int pos = 0;
  QString format_copy(format_);

  OrganizeFormatValidator v;
  return v.validate(format_copy, pos) == QValidator::Acceptable;

}

OrganizeFormat::GetFilenameForSongResult OrganizeFormat::GetFilenameForSong(const Song &song, QString extension) const {

  bool unique_filename = false;
  QString filepath = ParseBlock(format_, song, &unique_filename);

  if (filepath.isEmpty()) {
    filepath = song.basefilename();
  }

  {
    QFileInfo fileinfo(filepath);
    if (fileinfo.completeBaseName().isEmpty()) {
      // Avoid having empty filenames, or filenames with extension only: in this case, keep the original filename.
      // We remove the extension from "filename" if it exists, as song.basefilename() also contains the extension.
      QString path = fileinfo.path();
      filepath.clear();
      if (!path.isEmpty()) {
        filepath.append(path);
        if (path.right(1) != u'/') {
          filepath.append(u'/');
        }
      }
      filepath.append(song.basefilename());
    }
  }

  if (filepath.isEmpty() || (filepath.contains(u'/') && (filepath.section(u'/', 0, -2).isEmpty() || filepath.section(u'/', -1, -1).isEmpty()))) {
    return GetFilenameForSongResult();
  }

  // Also used for the original filename, when nothing is left of the filename.
  const auto remove_characters = [this](QString path) {
    if (remove_problematic_) {
      static const QRegularExpression regex_problematic_characters(QLatin1String(kProblematicCharactersRegex), QRegularExpression::PatternOption::CaseInsensitiveOption);
      path = path.remove(regex_problematic_characters);
    }
    path = ReplaceNonAsciiCharacters(path);
    if (remove_non_fat_) {
      static const QRegularExpression regex_invalid_fat_characters(QLatin1String(kInvalidFatCharactersRegex), QRegularExpression::PatternOption::CaseInsensitiveOption);
      path = path.remove(regex_invalid_fat_characters);
    }

    // Remove repeated whitespaces.
    return path.simplified();
  };
  filepath = remove_characters(filepath);

  // Fixup extension
  QFileInfo info(filepath);
  filepath.clear();
  if (extension.isEmpty()) {
    if (info.suffix().isEmpty()) {
      extension = QFileInfo(song.url().toLocalFile()).suffix();
    }
    else {
      extension = info.suffix();
    }
  }
  if (!info.path().isEmpty() && info.path() != u'.') {
    filepath.append(info.path());
    filepath.append(u'/');
  }
  filepath.append(info.completeBaseName());

  // Fix any parts of the path that start with dots.
  // All of them are removed, together with whitespace, so a tag value like "..." or ". .." can't become "..", which would point outside the destination directory.
  const auto remove_invalid_prefix = [](QString part) {
    while (!part.isEmpty() && (part.front().isSpace() || QLatin1String(kInvalidPrefixCharacters).contains(part.front()))) {
      part.remove(0, 1);
    }
    return part.trimmed();
  };
  const QStringList parts_old = filepath.split(u'/');
  QStringList parts_new;
  for (qsizetype i = 0; i < parts_old.count(); ++i) {
    QString part = remove_invalid_prefix(parts_old[i]);
    if (part.isEmpty()) {
      // Skip empty directories, but keep a filename, use the original filename when nothing is left.
      if (i < parts_old.count() - 1) continue;
      part = remove_invalid_prefix(remove_characters(QFileInfo(song.basefilename()).completeBaseName()));
      if (part.isEmpty()) return GetFilenameForSongResult();
    }
    parts_new.append(part);
  }
  filepath = parts_new.join(u'/');

  if (replace_spaces_) {
    static const QRegularExpression regex_whitespaces(u"\\s"_s);
    filepath.replace(regex_whitespaces, u"_"_s);
  }

  if (!extension.isEmpty()) {
    filepath.append(u".%1"_s.arg(extension));
  }

  return GetFilenameForSongResult(filepath, unique_filename);

}

QString OrganizeFormat::ParseBlock(QString block, const Song &song, bool *have_tagdata, bool *any_empty) const {

  static const QRegularExpression block_regexp(QString::fromLatin1(kBlockPattern));
  static const QRegularExpression tag_regexp(QString::fromLatin1(kTagPattern));

  // Replace blocks and tags in one pass from left to right, so values that are already replaced are not parsed again.
  // Otherwise a "%" in the value of a block, like in "100% Band", would be parsed as a tag.
  bool empty = false;
  qint64 pos = 0;
  while (pos < block.length()) {
    const QRegularExpressionMatch block_match = block_regexp.match(block, pos);
    const QRegularExpressionMatch tag_match = tag_regexp.match(block, pos);
    if (!block_match.hasMatch() && !tag_match.hasMatch()) break;

    qint64 start = 0;
    qint64 length = 0;
    QString value;
    if (block_match.hasMatch() && (!tag_match.hasMatch() || block_match.capturedStart() < tag_match.capturedStart())) {
      // Recursively parse the block
      bool block_empty = false;
      value = ParseBlock(block_match.captured(1), song, have_tagdata, &block_empty);
      if (block_empty) value.clear();
      start = block_match.capturedStart();
      length = block_match.capturedLength();
    }
    else {
      const QString tag = tag_match.captured(1);
      value = TagValue(tag, song);
      if (value.isEmpty()) {
        empty = true;
      }
      else if (have_tagdata && kUniqueTags.contains(tag)) {
        *have_tagdata = true;
      }
      start = tag_match.capturedStart();
      length = tag_match.capturedLength();
    }

    block.replace(start, length, value);
    pos = start + value.length();
  }

  if (any_empty) {
    *any_empty = empty;
  }

  return block;

}

QString OrganizeFormat::TagValue(const QString &tag, const Song &song) const {

  QString value;

  if (tag == "title"_L1) {
    value = song.title();
  }
  else if (tag == "album"_L1) {
    value = song.album();
  }
  else if (tag == "artist"_L1) {
    value = song.artist();
  }
  else if (tag == "composer"_L1) {
    value = song.composer();
  }
  else if (tag == "performer"_L1) {
    value = song.performer();
  }
  else if (tag == "grouping"_L1) {
    value = song.grouping();
  }
  else if (tag == "lyrics"_L1) {
    value = song.lyrics();
  }
  else if (tag == "genre"_L1) {
    value = song.genre();
  }
  else if (tag == "comment"_L1) {
    value = song.comment();
  }
  else if (tag == "year"_L1) {
    value = QString::number(song.year());
  }
  else if (tag == "originalyear"_L1) {
    value = QString::number(song.effective_originalyear());
  }
  else if (tag == "track"_L1) {
    value = QString::number(song.track());
  }
  else if (tag == "disc"_L1) {
    value = QString::number(song.disc());
  }
  else if (tag == "length"_L1) {
    value = QString::number(song.length_nanosec() / kNsecPerSec);
  }
  else if (tag == "bitrate"_L1) {
    value = QString::number(song.bitrate());
  }
  else if (tag == "samplerate"_L1) {
    value = QString::number(song.samplerate());
  }
  else if (tag == "bitdepth"_L1) {
    value = QString::number(song.bitdepth());
  }
  else if (tag == "extension"_L1) {
    value = QFileInfo(song.url().toLocalFile()).suffix();
  }
  else if (tag == "artistinitial"_L1) {
    value = song.effective_albumartist().trimmed();
    if (!value.isEmpty()) {
      static const QRegularExpression regex_the(u"^the\\s+"_s, QRegularExpression::CaseInsensitiveOption);
      value = value.remove(regex_the);
      value = value[0].toUpper();
    }
  }
  else if (tag == "albumartist"_L1) {
    value = song.is_compilation() ? u"Various Artists"_s : song.effective_albumartist();
  }

  if (value == u'0' || value == "-1"_L1) value = ""_L1;

  // Prepend a 0 to single-digit track numbers
  if (tag == "track"_L1 && value.length() == 1) value.prepend(u'0');

  // Characters which are replaced with a slash, like ½ and ／, are replaced before the slashes are removed, otherwise they would add a directory.
  // The slashes they are replaced with are replaced with a private use character, which is removed with the other non ASCII characters in the whole path, so a value with only these characters is not taken as an empty tag.
  // The other non ASCII characters are replaced in the whole path, so a value which is empty after replacing them is not taken as an empty tag either.
  if (remove_non_fat_ || remove_non_ascii_) {
    // The replacement of each character is kept for the options, since replacing the characters one by one is slow, and the filenames of all songs are made when the organize dialog is updated.
    // The organize dialog and organizing the files use different threads.
    static thread_local QHash<QString, QString> replaced_characters;
    const QChar options(static_cast<char16_t>((remove_non_fat_ ? 1 : 0) | (remove_non_ascii_ ? 2 : 0) | (allow_ascii_ext_ ? 4 : 0)));
    QString replaced_value;
    for (qsizetype i = 0; i < value.length(); ++i) {
      const qsizetype length = value[i].isHighSurrogate() && i + 1 < value.length() ? 2 : 1;
      const QString character = value.mid(i, length);
      i += length - 1;
      if (character[0].unicode() < 128) {
        replaced_value.append(character);
        continue;
      }
      const QString key = options + character;
      QHash<QString, QString>::const_iterator it = replaced_characters.constFind(key);
      if (it == replaced_characters.constEnd()) {
        QString replaced_character = ReplaceNonAsciiCharacters(character);
        if (replaced_character.contains(u'/') || replaced_character.contains(u'\\')) {
          replaced_character = replaced_character.replace(u'/', kRemovedCharacter).replace(u'\\', kRemovedCharacter);
        }
        else {
          replaced_character = character;
        }
        it = replaced_characters.insert(key, replaced_character);
      }
      replaced_value.append(it.value());
    }
    value = replaced_value;
  }

  // Replace characters that really shouldn't be in paths
  static const QRegularExpression regex_invalid_dir_characters(QString::fromLatin1(kInvalidDirCharactersRegex), QRegularExpression::PatternOption::CaseInsensitiveOption);
  value = value.remove(regex_invalid_dir_characters);
  if (remove_problematic_) value = value.remove(u'.');
  value = value.trimmed();

  return value;

}

QString OrganizeFormat::ReplaceNonAsciiCharacters(QString text) const {

  if (remove_non_fat_ || (remove_non_ascii_ && !allow_ascii_ext_)) text = Utilities::Transliterate(text);

  if (remove_non_ascii_) {
    int ascii = 128;
    if (allow_ascii_ext_) ascii = 255;
    QString stripped;
    for (int i = 0; i < text.length(); ++i) {
      const QChar c = text[i];
      if (c.unicode() < ascii) {
        stripped.append(c);
      }
      else {
        const QString decomposition = c.decomposition();
        if (!decomposition.isEmpty() && decomposition[0].unicode() < ascii) {
          stripped.append(decomposition[0]);
        }
      }
    }
    text = stripped;
  }

  return text;

}
