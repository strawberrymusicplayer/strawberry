/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include "gtest_include.h"

#include <QVariant>
#include <QString>
#include <QSqlDatabase>
#include <QSqlQuery>

#include "core/sqlquery.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char kConnectionName[] = "sqlquery_test";
}  // namespace

// Regression test: the placeholders were replaced in the order of their names, so :title was also replaced in :titlesort, and the logged query of failed queries was wrong.
TEST(SqlQueryTest, LastQueryReplacesWholePlaceholders) {

  {
    QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, QLatin1String(kConnectionName));
    db.setDatabaseName(u":memory:"_s);
    ASSERT_TRUE(db.open());

    SqlQuery q(db);
    ASSERT_TRUE(q.prepare(u"SELECT :title, :titlesort, :album"_s));
    q.BindValue(u":title"_s, u"Title :album"_s);
    q.BindValue(u":titlesort"_s, u"Sort"_s);
    q.BindValue(u":album"_s, u"Album"_s);
    ASSERT_TRUE(q.Exec());
    EXPECT_EQ(u"SELECT Title :album, Sort, Album"_s, q.LastQuery()) << q.LastQuery().toStdString();

    // The query is executed again with other values, without preparing it again.
    q.BindValue(u":title"_s, u"Other title"_s);
    q.BindValue(u":titlesort"_s, QVariant());
    q.BindValue(u":album"_s, 1);
    ASSERT_TRUE(q.Exec());
    EXPECT_EQ(u"SELECT Other title, NULL, 1"_s, q.LastQuery()) << q.LastQuery().toStdString();

    // The query of a failed query, this is logged.
    ASSERT_TRUE(QSqlQuery(db).exec(u"CREATE TABLE songs (title TEXT UNIQUE)"_s));
    SqlQuery insert_query(db);
    ASSERT_TRUE(insert_query.prepare(u"INSERT INTO songs (title) VALUES (:title)"_s));
    insert_query.BindValue(u":title"_s, u"Title"_s);
    ASSERT_TRUE(insert_query.Exec());
    insert_query.BindValue(u":title"_s, u"Title"_s);
    ASSERT_FALSE(insert_query.Exec());
    EXPECT_EQ(u"INSERT INTO songs (title) VALUES (Title)"_s, insert_query.LastQuery()) << insert_query.LastQuery().toStdString();
  }

  QSqlDatabase::removeDatabase(QLatin1String(kConnectionName));

}
