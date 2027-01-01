/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2012, David Sansome <me@davidsansome.com>
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
 * Copyright 2023, Daniel Ostertag <daniel.ostertag@dakes.de>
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

#include <optional>
#include <utility>

#include <QtGlobal>
#include <QtNumeric>
#include <QString>
#include <QStringView>
#include <QStringList>
#include <QMap>
#include <QObject>

#include "filterparser.h"
#include "filtertreenop.h"
#include "filtertreeand.h"
#include "filtertreeor.h"
#include "filtertreenot.h"
#include "filtertreeterm.h"
#include "filtertreecolumnterm.h"
#include "filterparsersearchcomparators.h"
#include "filtercolumn.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr int kMaxParenthesisDepth = 100;

enum class FilterOperator {
  None,
  Eq,
  Ne,
  Gt,
  Ge,
  Lt,
  Le
};

const QMap<QString, FilterOperator> &GetFilterOperatorsMap() {

  static const QMap<QString, FilterOperator> filter_operators_map_ = []() {
    QMap<QString, FilterOperator> filter_operators_map;
    filter_operators_map.insert(u"="_s, FilterOperator::Eq);
    filter_operators_map.insert(u"=="_s, FilterOperator::Eq);
    filter_operators_map.insert(u"!="_s, FilterOperator::Ne);
    // A '!' by itself is not equal too, like it's typed to leave out a value, otherwise it would have no operator, which is equal for the number columns.
    filter_operators_map.insert(u"!"_s, FilterOperator::Ne);
    filter_operators_map.insert(u"<>"_s, FilterOperator::Ne);
    filter_operators_map.insert(u">"_s, FilterOperator::Gt);
    filter_operators_map.insert(u">="_s, FilterOperator::Ge);
    filter_operators_map.insert(u"<"_s, FilterOperator::Lt);
    filter_operators_map.insert(u"<="_s, FilterOperator::Le);
    return filter_operators_map;
  }();

  return filter_operators_map_;

}

enum class ColumnType {
  Unknown,
  Text,
  Int,
  UInt,
  Int64,
  Float
};

const QMap<QString, FilterColumn> &GetFilterColumnsMap() {

  static const QMap<QString, FilterColumn> filter_columns_map_ = []() {
    QMap<QString, FilterColumn> filter_columns_map;
    filter_columns_map.insert(u"albumartist"_s, FilterColumn::AlbumArtist);
    filter_columns_map.insert(u"albumartistsort"_s, FilterColumn::AlbumArtistSort);
    filter_columns_map.insert(u"artist"_s, FilterColumn::Artist);
    filter_columns_map.insert(u"artistsort"_s, FilterColumn::ArtistSort);
    filter_columns_map.insert(u"album"_s, FilterColumn::Album);
    filter_columns_map.insert(u"albumsort"_s, FilterColumn::AlbumSort);
    filter_columns_map.insert(u"title"_s, FilterColumn::Title);
    filter_columns_map.insert(u"titlesort"_s, FilterColumn::TitleSort);
    filter_columns_map.insert(u"composer"_s, FilterColumn::Composer);
    filter_columns_map.insert(u"composersort"_s, FilterColumn::ComposerSort);
    filter_columns_map.insert(u"performer"_s, FilterColumn::Performer);
    filter_columns_map.insert(u"performersort"_s, FilterColumn::PerformerSort);
    filter_columns_map.insert(u"grouping"_s, FilterColumn::Grouping);
    filter_columns_map.insert(u"genre"_s, FilterColumn::Genre);
    filter_columns_map.insert(u"comment"_s, FilterColumn::Comment);
    filter_columns_map.insert(u"filename"_s, FilterColumn::Filename);
    filter_columns_map.insert(u"url"_s, FilterColumn::URL);
    filter_columns_map.insert(u"track"_s, FilterColumn::Track);
    filter_columns_map.insert(u"disc"_s, FilterColumn::Disc);
    filter_columns_map.insert(u"year"_s, FilterColumn::Year);
    filter_columns_map.insert(u"originalyear"_s, FilterColumn::OriginalYear);
    filter_columns_map.insert(u"filetype"_s, FilterColumn::FileType);
    filter_columns_map.insert(u"compilation"_s, FilterColumn::Compilation);
    filter_columns_map.insert(u"samplerate"_s, FilterColumn::Samplerate);
    filter_columns_map.insert(u"bitdepth"_s, FilterColumn::Bitdepth);
    filter_columns_map.insert(u"bitrate"_s, FilterColumn::Bitrate);
    filter_columns_map.insert(u"playcount"_s, FilterColumn::Playcount);
    filter_columns_map.insert(u"skipcount"_s, FilterColumn::Skipcount);
    filter_columns_map.insert(u"length"_s, FilterColumn::Length);
    filter_columns_map.insert(u"rating"_s, FilterColumn::Rating);
    return filter_columns_map;
  }();

  return filter_columns_map_;

}

const QMap<FilterColumn, ColumnType> &GetColumnTypesMap() {

  static const QMap<FilterColumn, ColumnType> column_types_map_ = []() {
    QMap<FilterColumn, ColumnType> column_types_map;
    column_types_map.insert(FilterColumn::AlbumArtist, ColumnType::Text);
    column_types_map.insert(FilterColumn::AlbumArtistSort, ColumnType::Text);
    column_types_map.insert(FilterColumn::Artist, ColumnType::Text);
    column_types_map.insert(FilterColumn::ArtistSort, ColumnType::Text);
    column_types_map.insert(FilterColumn::Album, ColumnType::Text);
    column_types_map.insert(FilterColumn::AlbumSort, ColumnType::Text);
    column_types_map.insert(FilterColumn::Title, ColumnType::Text);
    column_types_map.insert(FilterColumn::TitleSort, ColumnType::Text);
    column_types_map.insert(FilterColumn::Composer, ColumnType::Text);
    column_types_map.insert(FilterColumn::ComposerSort, ColumnType::Text);
    column_types_map.insert(FilterColumn::Performer, ColumnType::Text);
    column_types_map.insert(FilterColumn::PerformerSort, ColumnType::Text);
    column_types_map.insert(FilterColumn::Grouping, ColumnType::Text);
    column_types_map.insert(FilterColumn::Genre, ColumnType::Text);
    column_types_map.insert(FilterColumn::Comment, ColumnType::Text);
    column_types_map.insert(FilterColumn::Filename, ColumnType::Text);
    column_types_map.insert(FilterColumn::URL, ColumnType::Text);
    column_types_map.insert(FilterColumn::Track, ColumnType::Int);
    column_types_map.insert(FilterColumn::Disc, ColumnType::Int);
    column_types_map.insert(FilterColumn::Year, ColumnType::Int);
    column_types_map.insert(FilterColumn::OriginalYear, ColumnType::Int);
    column_types_map.insert(FilterColumn::FileType, ColumnType::Text);
    column_types_map.insert(FilterColumn::Compilation, ColumnType::Int);
    column_types_map.insert(FilterColumn::Samplerate, ColumnType::Int);
    column_types_map.insert(FilterColumn::Bitdepth, ColumnType::Int);
    column_types_map.insert(FilterColumn::Bitrate, ColumnType::Int);
    column_types_map.insert(FilterColumn::Playcount, ColumnType::UInt);
    column_types_map.insert(FilterColumn::Skipcount, ColumnType::UInt);
    column_types_map.insert(FilterColumn::Length, ColumnType::Int64);
    column_types_map.insert(FilterColumn::Rating, ColumnType::Float);
    return column_types_map;
  }();

  return column_types_map_;

}

}  // namespace

FilterParser::FilterParser(const QString &filter_string) : filter_string_(filter_string), iter_{}, end_{}, parenthesis_depth_(0) {}

FilterTree *FilterParser::parse() {

  // Reset all parse state so the parser produces the same result if parse() is called more than once on the same instance.
  buf_.clear();
  parenthesis_depth_ = 0;
  group_column_.clear();
  group_prefix_.clear();
  iter_ = filter_string_.constBegin();
  end_ = filter_string_.constEnd();

  return parseOrGroup();

}

void FilterParser::advance() {

  while (iter_ != end_ && iter_->isSpace()) {
    ++iter_;
  }

}

FilterTree *FilterParser::parseOrGroup() {

  advance();
  if (iter_ == end_) return new FilterTreeNop;

  // An empty search term, like after an OR while typing, would match all songs, so it's left out, unless all the search terms are empty.
  FilterTreeOr *group = new FilterTreeOr;
  bool group_empty = true;
  bool more_terms = true;
  while (more_terms) {
    FilterTree *child = parseAndGroup();
    if (child->type() == FilterTree::FilterType::Nop) {
      delete child;
    }
    else {
      group->add(child);
      group_empty = false;
    }
    advance();
    more_terms = checkOr();
    // Consecutive operators have empty search terms between them, which are left out too, like in "foo OR OR bar" while typing.
    while (more_terms && (checkOr() || checkAnd())) {
    }
  }

  if (group_empty) {
    delete group;
    return new FilterTreeNop;
  }

  return group;

}

FilterTree *FilterParser::parseAndGroup() {

  advance();
  if (iter_ == end_) return new FilterTreeNop;

  FilterTreeAnd *group = new FilterTreeAnd();
  bool group_empty = true;
  do {
    FilterTree *child = parseSearchExpression();
    if (child->type() == FilterTree::FilterType::Nop) {
      delete child;
    }
    else {
      group->add(child);
      group_empty = false;
    }
    advance();
    if (iter_ != end_ && *iter_ == u')') {
      // A closing parenthesis ends the group in parentheses, without an opening parenthesis it's ignored, like if it wasn't there.
      if (parenthesis_depth_ > 0) break;
      ++iter_;
      advance();
    }
    if (checkOr(false)) {
      break;
    }
    // If there's no 'AND', we'll add the term anyway...
    while (checkAnd()) {
    }
    // An OR after an AND is the operator, not a search term, like in "foo AND OR bar".
    if (checkOr(false)) {
      break;
    }
  } while (iter_ != end_);

  if (group_empty) {
    delete group;
    return new FilterTreeNop;
  }

  return group;

}

// Returns true if the iterator is at the operator, 'AND' or 'OR', which is followed by a space, '-', a parenthesis or the end of the filter.
// At the end of the filter or of a group in parentheses it's also the operator, like while typing "foo OR bar".
bool FilterParser::isOperator(const QString::const_iterator iter, const QLatin1String name) const {

  if (!QStringView(iter, end_).startsWith(name)) return false;

  const QString::const_iterator after = iter + name.size();
  return after == end_ || after->isSpace() || *after == u'-' || *after == u'(' || *after == u')';

}

// Check if iter is at the start of 'AND' if so, step over it and return true if not, return false and leave iter where it was
bool FilterParser::checkAnd() {

  if (!isOperator(iter_, "AND"_L1)) return false;

  iter_ += 3;
  advance();
  buf_.clear();

  return true;

}

// Check if iter is at the start of 'OR'
bool FilterParser::checkOr(const bool step_over) {

  if (!buf_.isEmpty()) {
    if (buf_.size() == 2 && buf_[0] == u'O' && buf_[1] == u'R') {
      if (step_over) {
        buf_.clear();
        advance();
      }
      return true;
    }
  }
  else if (isOperator(iter_, "OR"_L1)) {
    iter_ += 2;
    if (step_over) {
      buf_.clear();
      advance();
    }
    else {
      buf_ += u'O';
      buf_ += u'R';
    }
    return true;
  }

  return false;

}

// Groups in parentheses are parsed recursively, opening parentheses nested too deep are ignored, like if they weren't there, so a filter with a lot of them doesn't overflow the stack.
FilterTree *FilterParser::parseSearchExpression() {

  bool exclude = false;

  advance();
  while (iter_ != end_ && (*iter_ == u'-' || (*iter_ == u'(' && parenthesis_depth_ >= kMaxParenthesisDepth))) {
    const bool minus = *iter_ == u'-';
    ++iter_;
    advance();
    if (!minus) continue;
    exclude = !exclude;
    // A closing parenthesis without an opening parenthesis is ignored, like if it wasn't there, so the '-' still leaves out the search term after it.
    while (parenthesis_depth_ == 0 && iter_ != end_ && *iter_ == u')') {
      ++iter_;
      advance();
    }
    // An AND or OR after a '-' is the operator, not the search term to leave out, so the '-' is an empty search term, like while typing "-live OR foo".
    if (isOperator(iter_, "AND"_L1) || checkOr(false)) return new FilterTreeNop;
  }

  if (iter_ == end_) return new FilterTreeNop;

  FilterTree *tree = *iter_ == u'(' ? parseGroup() : parseSearchTerm();
  if (exclude && tree->type() != FilterTree::FilterType::Nop) return new FilterTreeNot(tree);

  return tree;

}

// Parses a group in parentheses, the iterator is at the opening parenthesis.
FilterTree *FilterParser::parseGroup() {

  ++iter_;
  advance();
  ++parenthesis_depth_;
  FilterTree *tree = parseOrGroup();
  --parenthesis_depth_;
  advance();
  if (iter_ != end_ && *iter_ == u')') {
    ++iter_;
  }

  return tree;

}

// Parses a group in parentheses after a column, like "artist:(foo OR bar)", the column and the operator are used for the search terms in the group which don't have their own.
// A group which is not equal leaves out everything the group with the equal operator matches, otherwise "artist:!=(foo OR bar)" would match all songs, since no artist is equal to both.
FilterTree *FilterParser::parseColumnGroup(const QString &column, const QString &prefix) {

  const bool exclude = GetFilterOperatorsMap().value(prefix, FilterOperator::None) == FilterOperator::Ne;

  const QString previous_column = std::exchange(group_column_, column);
  const QString previous_prefix = std::exchange(group_prefix_, exclude ? u"="_s : prefix);
  FilterTree *tree = parseGroup();
  group_column_ = previous_column;
  group_prefix_ = previous_prefix;

  if (exclude && tree->type() != FilterTree::FilterType::Nop) return new FilterTreeNot(tree);

  return tree;

}

FilterTree *FilterParser::parseSearchTerm() {

  QString column;
  QString prefix;
  QString value;

  bool in_quotes = false;
  bool quoted = false;
  bool previous_char_operator = false;
  bool space_after_operator = false;

  buf_.reserve(32);

  for (; iter_ != end_; ++iter_) {
    if (previous_char_operator) {
      if (iter_->isSpace()) {
        space_after_operator = true;
        continue;
      }
      // A closing parenthesis without an opening parenthesis is ignored, like if it wasn't there, so the value after it is still compared, like in "year:=)2011".
      if (*iter_ == u')' && parenthesis_depth_ == 0) continue;
      previous_char_operator = false;
      // An AND or OR after the operator and a space is the operator, the comparison has no value, like in "year:== OR foo".
      if (space_after_operator && (isOperator(iter_, "AND"_L1) || isOperator(iter_, "OR"_L1))) break;
      // The space was after this operator, not after the next one, like in "title: =OR".
      space_after_operator = false;
    }
    if (in_quotes) {
      if (*iter_ == u'\\' && iter_ + 1 != end_ && (*(iter_ + 1) == u'"' || *(iter_ + 1) == u'\\')) {
        // An escaped quote or backslash, other backslashes are kept as they are.
        ++iter_;
        buf_ += *iter_;
      }
      else if (*iter_ == u'"') {
        in_quotes = false;
      }
      else {
        buf_ += *iter_;
      }
    }
    else {
      if (*iter_ == u'"') {
        in_quotes = true;
        quoted = true;
      }
      // Only a known column is a column, otherwise the colon is part of the value, like in "12:30" or "re:zero", so the whole word is searched for.
      else if (column.isEmpty() && *iter_ == u':' && GetFilterColumnsMap().contains(buf_.toLower())) {
        column = buf_.toLower();
        buf_.clear();
        prefix.clear();  // Prefix isn't allowed here - let's ignore it
        previous_char_operator = true;
      }
      else if (iter_->isSpace() || *iter_ == u'(' || *iter_ == u')') {
        // A '-' only negates at the start of a search term, which is handled by parseSearchExpression(), inside a search term it's part of the value, for example in blink-182.
        break;
      }
      else if (buf_.isEmpty()) {
        // We don't know whether there is a column part in this search term thus we assume the latter and just try and read a prefix
        if (prefix.isEmpty() && (*iter_ == u'>' || *iter_ == u'<' || *iter_ == u'=' || *iter_ == u'!')) {
          prefix += *iter_;
          previous_char_operator = true;
        }
        else if (prefix.size() == 1 && GetFilterOperatorsMap().contains(prefix + *iter_)) {
          prefix += *iter_;
          previous_char_operator = true;
        }
        else {
          buf_ += *iter_;
        }
      }
      else {
        buf_ += *iter_;
      }
    }
  }

  if (!column.isEmpty() && buf_.isEmpty() && !quoted && iter_ != end_ && *iter_ == u'(' && parenthesis_depth_ < kMaxParenthesisDepth) {
    return parseColumnGroup(column, prefix);
  }

  // The value is kept as it is, the comparisons ignore the case. In lower case "İ" is two characters, which don't match it.
  value = buf_;
  buf_.clear();

  // An empty search term in a group, like in "title:=()", is not a search for an empty value.
  if (column.isEmpty() && !group_column_.isEmpty() && (!value.isEmpty() || quoted || !prefix.isEmpty())) {
    return createSearchTermTreeNode(group_column_, prefix.isEmpty() ? group_prefix_ : prefix, value);
  }

  return createSearchTermTreeNode(column, prefix, value);

}

FilterTree *FilterParser::createSearchTermTreeNode(const QString &column, const QString &prefix, const QString &value) const {

  const FilterColumn filter_column = column.isEmpty() ? FilterColumn::Unknown : GetFilterColumnsMap().value(column, FilterColumn::Unknown);

  // An empty value is only searched for with the equal operator in a text column, like "title:=" for songs without a title.
  // A number column has no empty value, so the comparison is ignored, like "year:=", "length:=" and "rating:=", otherwise they would match songs with a length of 0 or without a rating.
  if (value.isEmpty() && (GetFilterOperatorsMap().value(prefix, FilterOperator::None) != FilterOperator::Eq || GetColumnTypesMap().value(filter_column, ColumnType::Unknown) != ColumnType::Text)) {
    return new FilterTreeNop;
  }

  FilterParserSearchTermComparator *cmp = nullptr;

  if (!column.isEmpty()) {
    const ColumnType column_type = GetColumnTypesMap().value(filter_column, ColumnType::Unknown);
    const FilterOperator filter_operator = GetFilterOperatorsMap().value(prefix, FilterOperator::None);
    switch (column_type) {
      case ColumnType::Text:{
        switch (filter_operator) {
          case FilterOperator::Eq:
            cmp = new FilterParserTextEqComparator(value);
            break;
          case FilterOperator::Ne:
            cmp = new FilterParserTextNeComparator(value);
            break;
          default:
            cmp = new FilterParserTextContainsComparator(value);
            break;
        }
        break;
      }
      case ColumnType::Int:{
        bool ok = false;
        const int number = value.toInt(&ok);
        if (!ok) break;
        switch (filter_operator) {
          case FilterOperator::None:
          case FilterOperator::Eq:
            cmp = new FilterParserIntEqComparator(number);
            break;
          case FilterOperator::Ne:
            cmp = new FilterParserIntNeComparator(number);
            break;
          case FilterOperator::Gt:
            cmp = new FilterParserIntGtComparator(number);
            break;
          case FilterOperator::Ge:
            cmp = new FilterParserIntGeComparator(number);
            break;
          case FilterOperator::Lt:
            cmp = new FilterParserIntLtComparator(number);
            break;
          case FilterOperator::Le:
            cmp = new FilterParserIntLeComparator(number);
            break;
        }
        break;
      }
      case ColumnType::UInt:{
        bool ok = false;
        const uint number = value.toUInt(&ok);
        if (!ok) break;
        switch (filter_operator) {
          case FilterOperator::None:
          case FilterOperator::Eq:
            cmp = new FilterParserUIntEqComparator(number);
            break;
          case FilterOperator::Ne:
            cmp = new FilterParserUIntNeComparator(number);
            break;
          case FilterOperator::Gt:
            cmp = new FilterParserUIntGtComparator(number);
            break;
          case FilterOperator::Ge:
            cmp = new FilterParserUIntGeComparator(number);
            break;
          case FilterOperator::Lt:
            cmp = new FilterParserUIntLtComparator(number);
            break;
          case FilterOperator::Le:
            cmp = new FilterParserUIntLeComparator(number);
            break;
        }
        break;
      }
      case ColumnType::Int64:{
        // The length is compared in whole seconds.
        // A value which is not a number or a time is not compared, like for the other number columns, so it's searched for as text.
        std::optional<qint64> parsed_number;
        if (filter_column == FilterColumn::Length) {
          parsed_number = ParseTime(value);
        }
        else {
          bool ok = false;
          const qint64 number = value.toLongLong(&ok);
          if (ok) parsed_number = number;
        }
        if (!parsed_number) break;
        const qint64 number = *parsed_number;
        switch (filter_operator) {
          case FilterOperator::None:
          case FilterOperator::Eq:
            cmp = new FilterParserInt64EqComparator(number);
            break;
          case FilterOperator::Ne:
            cmp = new FilterParserInt64NeComparator(number);
            break;
          case FilterOperator::Gt:
            cmp = new FilterParserInt64GtComparator(number);
            break;
          case FilterOperator::Ge:
            cmp = new FilterParserInt64GeComparator(number);
            break;
          case FilterOperator::Lt:
            cmp = new FilterParserInt64LtComparator(number);
            break;
          case FilterOperator::Le:
            cmp = new FilterParserInt64LeComparator(number);
            break;
        }
        break;
      }
      case ColumnType::Float:{
        // A rating which is not a number of stars or a float is not compared, like for the other number columns, so it's searched for as text.
        const std::optional<float> parsed_rating = ParseRating(value);
        if (!parsed_rating) break;
        const float rating = *parsed_rating;
        switch (filter_operator) {
          case FilterOperator::None:
          case FilterOperator::Eq:
            cmp = new FilterParserFloatEqComparator(rating);
            break;
          case FilterOperator::Ne:
            cmp = new FilterParserFloatNeComparator(rating);
            break;
          case FilterOperator::Gt:
            cmp = new FilterParserFloatGtComparator(rating);
            break;
          case FilterOperator::Ge:
            cmp = new FilterParserFloatGeComparator(rating);
            break;
          case FilterOperator::Lt:
            cmp = new FilterParserFloatLtComparator(rating);
            break;
          case FilterOperator::Le:
            cmp = new FilterParserFloatLeComparator(rating);
            break;
        }
        break;
      }
      case ColumnType::Unknown:
        break;
    }
  }

  // The title is the filename for songs without a title, so an empty value is compared with the title tag.
  if (filter_column == FilterColumn::Title && value.isEmpty() && cmp != nullptr) {
    return new FilterTreeColumnTerm(FilterColumn::TitleTag, cmp);
  }

  if (filter_column != FilterColumn::Unknown && cmp != nullptr) {
    return new FilterTreeColumnTerm(filter_column, cmp);
  }

  // An empty value which is not compared with a column, like "year:==", would match all songs.
  if (value.isEmpty()) {
    return new FilterTreeNop;
  }

  return new FilterTreeTerm(new FilterParserTextContainsComparator(value));

}

// Parses the string as '[[h:]m:]s', ignoring all spaces, and returns the number of seconds, or nothing if it's not a time or the number of seconds is too large.
// The 'h', 'm' and 's' components can have any length, including 0.
// A few examples:
//  "::"       is parsed to 0
//  "1::"      is parsed to 3600
//  "3:45"     is parsed to 225
//  "1:165"    is parsed to 225
//  "225"      is parsed to 225
//  "2:3:4:5"  is not a time
//  "25m"      is not a time

std::optional<qint64> FilterParser::ParseTime(const QString &time_str) {

  qint64 seconds = 0;
  qint64 accum = 0;
  int colon_count = 0;
  for (const QChar &c : time_str) {
    if (c.isDigit()) {
      if (qMulOverflow(accum, 10LL, &accum) || qAddOverflow(accum, static_cast<qint64>(c.digitValue()), &accum)) {
        return std::nullopt;
      }
    }
    else if (c == u':') {
      ++colon_count;
      if (colon_count > 2) {
        return std::nullopt;
      }
      if (qMulOverflow(seconds, 60LL, &seconds) || qAddOverflow(seconds, accum, &seconds)) {
        return std::nullopt;
      }
      accum = 0LL;
    }
    else if (!c.isSpace()) {
      return std::nullopt;
    }
  }
  if (qMulOverflow(seconds, 60LL, &seconds) || qAddOverflow(seconds, accum, &seconds)) {
    return std::nullopt;
  }

  return seconds;

}

// Parses a rating search term to float.
//  If the rating is a number of stars from 0-5, which can be half stars like 4.5, map it to 0-1
//  To use float values directly, from -1 to 1, the search term can be prefixed with "f" (rating:>f0.2)
//  The ranges are checked so "nan", which is parsed as a number, is never inside them.
//  A rating of 0 is -1, which is the rating of songs which are not rated.
// @param rating_str: Rating search 0-5, like "4" or "4.5", or "f0.2"
// @return float: rating from 0-1 or -1 if not rated, or nothing if it's not a rating.

std::optional<float> FilterParser::ParseRating(const QString &rating_str) {

  if (rating_str.isEmpty()) {
    return std::nullopt;
  }

  float rating = -1.0F;

  // Check if the search is a float
  if (rating_str.contains(u'f', Qt::CaseInsensitive)) {
    if (rating_str.count(u'f', Qt::CaseInsensitive) > 1) {
      return std::nullopt;
    }
    QString rating_float_str = rating_str;
    if (rating_str.at(0) == u'f' || rating_str.at(0) == u'F') {
      rating_float_str = rating_float_str.remove(0, 1);
    }
    if (rating_str.right(1) == u'f' || rating_str.right(1) == u'F') {
      rating_float_str.chop(1);
    }
    bool ok = false;
    const float rating_input = rating_float_str.toFloat(&ok);
    if (!ok || !(rating_input >= -1.0F && rating_input <= 1.0F)) {
      return std::nullopt;
    }
    rating = rating_input;
  }
  else {
    bool ok = false;
    const float rating_input = rating_str.toFloat(&ok);
    // Only a number of stars from 0-5, which can be half stars like 4.5, is a rating: convert to 0-1
    if (!ok || !(rating_input >= 0.0F && rating_input <= 5.0F)) {
      return std::nullopt;
    }
    rating = rating_input / 5.0F;
  }

  // Songs with zero rating have -1 in the DB
  if (rating == 0) {
    rating = -1;
  }

  return rating;

}

// Returns the value in quotes, with backslashes and quotes escaped, for use as a quoted value in a filter.
QString FilterParser::QuoteValue(const QString &value) {

  QString escaped_value = value;
  escaped_value.replace(u'\\', "\\\\"_L1);
  escaped_value.replace(u'"', "\\\""_L1);

  return QLatin1Char('"') + escaped_value + QLatin1Char('"');

}

QString FilterParser::ToolTip() {

  return "<html><head/><body><p>"_L1 +
         QObject::tr("Prefix a search term with a field name to limit the search to that field, e.g.:") +
         u' ' +
         "<span style=\"font-weight:600;\">"_L1 +
         QObject::tr("artist") +
         ":</span><span style=\"font-style:italic;\">Strawbs</span> "_L1 +
         QObject::tr("searches for all artists containing the word %1.").arg("Strawbs"_L1) +
         "</p><p>"_L1 +

         QObject::tr("A word can be excluded with a preceding \"%1\", if you need to search for a word including \"%1\", place quotes around the word.").arg("-"_L1) +
         "</p><p>"_L1 +

         QObject::tr("Search terms for numerical fields can be prefixed with %1 or %2 to refine the search, e.g.: ")
                     .arg(" =, !=, &lt;, &gt;, &lt;="_L1, "&gt;="_L1) +
         "<span style=\"font-weight:600;\">"_L1 +
         QObject::tr("rating") +
         "</span>"_L1 +
         ":>="_L1 +
         "<span style=\"font-style:italic;\">4</span>"_L1 +
         "</p><p>"_L1 +

         QObject::tr("Multiple search terms can also be combined with \"%1\" (default) and \"%2\", as well as grouped with parentheses.")
                     .arg("AND"_L1, "OR"_L1) +

         "</p><p><span style=\"font-weight:600;\">"_L1 +
         QObject::tr("Available fields") +
         ": "_L1 + "</span><span style=\"font-style:italic;\">"_L1 +
         GetFilterColumnsMap().keys().join(", "_L1) +
         "</span>."_L1 +
         "</p></body></html>"_L1;

}
