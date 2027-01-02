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

#ifndef FILTERPARSER_H
#define FILTERPARSER_H

#include <optional>

#include <QtGlobal>
#include <QString>

class FilterTree;

class FilterParser {
 public:
  explicit FilterParser(const QString &filter_string);

  FilterTree *parse();

  static QString ToolTip();

  static QString QuoteValue(const QString &value);

 protected:
  void advance();
  bool checkAnd();
  bool checkOr(const bool step_over = true);
  bool isOperator(const QString::const_iterator iter, const QLatin1String name) const;

  FilterTree *parseOrGroup();
  FilterTree *parseAndGroup();
  FilterTree *parseSearchExpression();
  FilterTree *parseGroup();
  FilterTree *parseColumnGroup(const QString &column, const QString &prefix);
  FilterTree *parseSearchTerm();

  FilterTree *createSearchTermTreeNode(const QString &column, const QString &prefix, const QString &value) const;

  static std::optional<qint64> ParseTime(const QString &time_str);
  static std::optional<float> ParseRating(const QString &rating_str);

  const QString filter_string_;
  QString::const_iterator iter_;
  QString::const_iterator end_;
  QString buf_;
  int parenthesis_depth_;
  QString group_column_;
  QString group_prefix_;
};

#endif  // FILTERPARSER_H
