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

#include "config.h"

#include <memory>
#include <utility>

#include <QWidget>
#include <QDialog>
#include <QString>
#include <QStringList>
#include <QFont>
#include <QMetaObject>
#include <QMutexLocker>
#include <QPromise>
#include <QFutureWatcher>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QSqlError>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTextCursor>
#include <QTextBlockFormat>
#include <QTextCharFormat>

#include "sqlconsoledialog.h"
#include "ui_sqlconsoledialog.h"

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/database.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

SqlConsoleDialog::SqlConsoleDialog(const SharedPtr<Database> database, QWidget *parent) : QDialog(parent), ui_(new Ui_SqlConsoleDialog), database_(database) {

  ui_->setupUi(this);

  setWindowFlags(windowFlags() | Qt::WindowMaximizeButtonHint);

  QObject::connect(ui_->run, &QPushButton::clicked, this, &SqlConsoleDialog::RunQuery);

  QFont font(u"Monospace"_s);
  font.setStyleHint(QFont::TypeWriter);

  ui_->output->setFont(font);
  ui_->query->setFont(font);

}

SqlConsoleDialog::~SqlConsoleDialog() {
  delete ui_;
}

void SqlConsoleDialog::RunQuery() {

  const QString query_text = ui_->query->text();
  ui_->run->setEnabled(false);

  SharedPtr<QPromise<QueryResult>> promise = make_shared<QPromise<QueryResult>>();
  QFutureWatcher<QueryResult> *watcher = new QFutureWatcher<QueryResult>(this);
  QObject::connect(watcher, &QFutureWatcher<QueryResult>::finished, this, [this, watcher]() {
    watcher->deleteLater();
    ui_->run->setEnabled(true);
    if (watcher->future().resultCount() > 0) {
      ShowResult(watcher->result());
    }
  });
  watcher->setFuture(promise->future());
  promise->start();

  SharedPtr<Database> database = database_;
  QMetaObject::invokeMethod(&*database_, [database, promise, query_text]() {
    promise->addResult(ExecQuery(&*database, query_text));
    promise->finish();
  }, Qt::QueuedConnection);

}

SqlConsoleDialog::QueryResult SqlConsoleDialog::ExecQuery(Database *database, const QString &query_text) {

  QueryResult result;

  QMutexLocker l(database->Mutex());
  QSqlDatabase db = database->Connect();
  QSqlQuery query(db);
  if (!query.prepare(query_text) || !query.exec()) {
    qLog(Error) << query.lastError();
    result.error = query.lastError().text();
    return result;
  }

  result.executed_query = query.executedQuery();
  result.is_select = query.isSelect();
  if (!result.is_select) {
    result.rows_affected = query.numRowsAffected();
  }

  while (query.next()) {
    if (result.rows.count() == kMaxRows) {
      result.truncated = true;
      break;
    }
    const QSqlRecord record = query.record();
    QStringList values;  // clazy:exclude=container-inside-loop
    values.reserve(record.count());
    for (int i = 0; i < record.count(); ++i) {
      values.append(record.value(i).toString());
    }
    result.rows.append(values.join(u'|'));
  }

  if (query.lastError().isValid()) {
    qLog(Error) << query.lastError();
    result.error = query.lastError().text();
  }

  return result;

}

// A query can fail after some of the rows, then these rows are shown together with the error.
void SqlConsoleDialog::ShowResult(const QueryResult &result) {

  if (!result.error.isEmpty() && result.rows.isEmpty()) {
    Q_EMIT Error(result.error);
    return;
  }

  // The query is shown in bold, so it is escaped to show it as it was written.
  ui_->output->append(u"<b>&gt; "_s + result.executed_query.toHtmlEscaped() + u"</b>"_s);

  QTextCursor cursor(ui_->output->document());
  cursor.movePosition(QTextCursor::End);

  QStringList lines = result.rows;
  if (result.truncated) {
    lines << tr("Only the first %n rows are shown.", nullptr, kMaxRows);
  }
  if (!result.is_select && result.error.isEmpty()) {
    lines << tr("%n rows affected.", nullptr, result.rows_affected);
  }

  for (const QString &line : std::as_const(lines)) {
    cursor.insertBlock(QTextBlockFormat(), QTextCharFormat());
    cursor.insertText(line);
  }

  ui_->output->verticalScrollBar()->setValue(ui_->output->verticalScrollBar()->maximum());

  if (!result.error.isEmpty()) {
    Q_EMIT Error(result.error);
  }

}
