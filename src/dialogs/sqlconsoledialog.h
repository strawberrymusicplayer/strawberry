/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef SQLCONSOLEDIALOG_H
#define SQLCONSOLEDIALOG_H

#include "config.h"

#include <QObject>
#include <QWidget>
#include <QDialog>
#include <QString>
#include <QStringList>

#include "includes/shared_ptr.h"

class Database;
class Ui_SqlConsoleDialog;

class SqlConsoleDialog : public QDialog {
  Q_OBJECT

 public:
  explicit SqlConsoleDialog(const SharedPtr<Database> database, QWidget *parent = nullptr);
  ~SqlConsoleDialog() override;

  static constexpr int kMaxRows = 1000;

 private Q_SLOTS:
  void RunQuery();

 Q_SIGNALS:
  void Error(const QString &error);

 private:
  struct QueryResult {
    QueryResult() : truncated(false), is_select(false), rows_affected(0) {}
    QString error;
    QString executed_query;
    QStringList rows;
    bool truncated;
    bool is_select;
    int rows_affected;
  };

  static QueryResult ExecQuery(Database *database, const QString &query_text);
  void ShowResult(const QueryResult &result);

  Ui_SqlConsoleDialog *ui_;
  const SharedPtr<Database> database_;
};

#endif  // SQLCONSOLEDIALOG_H
