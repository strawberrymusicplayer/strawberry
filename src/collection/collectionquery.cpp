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

#include <utility>

#include <QtGlobal>
#include <QMetaType>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QSqlDatabase>

#include "core/sqlquery.h"
#include "core/song.h"

#include "collectionquery.h"

using namespace Qt::Literals::StringLiterals;

CollectionQuery::CollectionQuery(const QSqlDatabase &db, const QString &songs_table)
    : SqlQuery(db),
      songs_table_(songs_table) {}

// Adds a fragment of WHERE clause. When executed, this Query will connect all the fragments with AND operator.
// Please note that IN operator expects a QStringList as value.
void CollectionQuery::AddWhere(const QString &column, const QVariant &value, const QString &op) {

  // Ignore 'literal' for IN
  if (op.compare("IN"_L1, Qt::CaseInsensitive) == 0) {
    const QStringList values = value.toStringList();
    QStringList final_values;
    final_values.reserve(values.count());
    for (const QString &single_value : values) {
      final_values.append(u"?"_s);
      bound_values_ << single_value;
    }

    where_clauses_ << QStringLiteral("%1 IN (%2)").arg(column, final_values.join(u','));
  }
  else {
    // Do integers inline - sqlite seems to get confused when you pass integers to bound parameters
    if (value.metaType().id() == QMetaType::Int) {
      where_clauses_ << QStringLiteral("%1 %2 %3").arg(column, op, value.toString());
    }
    else if (value.metaType().id() == QMetaType::QString && value.toString().isNull()) {
      where_clauses_ << QStringLiteral("%1 %2 ?").arg(column, op);
      bound_values_ << ""_L1;
    }
    else {
      where_clauses_ << QStringLiteral("%1 %2 ?").arg(column, op);
      bound_values_ << value;
    }
  }

}

void CollectionQuery::AddCompilationRequirement(const bool compilation) {
  // The unary + is added to prevent sqlite from using the index idx_comp_artist.
  where_clauses_ << QStringLiteral("+compilation_effective = %1").arg(compilation ? 1 : 0);

}

// Compilations are only found without an album artist, like they are listed, a song of a compilation can have the same artist as another album with the same name.
void CollectionQuery::AddAlbumRequirement(const QString &effective_albumartist, const QString &album) {

  if (effective_albumartist.isEmpty()) {
    where_clauses_ << QLatin1String(kNoAlbumArtistWhereClause);
  }
  else {
    AddWhere(u"effective_albumartist"_s, effective_albumartist);
    where_clauses_ << QLatin1String(kNotCompilationWhereClause);
  }
  AddWhere(u"album"_s, album);

}

void CollectionQuery::AddDiscRequirement(const int disc) {

  where_clauses_ << DiscWhereClause(disc);

}

// Songs without a disc number have their own cover, like the songs of each disc.
QString CollectionQuery::DiscWhereClause(const int disc) {

  return disc > 0 ? QStringLiteral("disc = %1").arg(disc) : u"disc <= 0"_s;

}

bool CollectionQuery::Exec() {

  QString sql = QStringLiteral("SELECT %1 FROM %2").arg(column_spec_, songs_table_);

  QStringList where_clauses(where_clauses_);
  where_clauses << u"unavailable = 0"_s;

  sql += " WHERE "_L1 + where_clauses.join(" AND "_L1);

  if (!order_by_.isEmpty()) sql += " ORDER BY "_L1 + order_by_;

  sql.replace("%songs_table"_L1, songs_table_);

  if (!QSqlQuery::prepare(sql)) return false;

  // Bind values
  for (const QVariant &value : std::as_const(bound_values_)) {
    QSqlQuery::addBindValue(value);
  }

  return QSqlQuery::exec();

}

bool CollectionQuery::Next() { return QSqlQuery::next(); }

QVariant CollectionQuery::Value(const int column) const { return QSqlQuery::value(column); }
