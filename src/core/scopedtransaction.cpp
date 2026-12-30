/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2016-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <sqlite3.h>

#include <QVariant>
#include <QSqlDatabase>
#include <QSqlDriver>
#include <QSqlError>

#include "core/logging.h"
#include "scopedtransaction.h"

ScopedTransaction::ScopedTransaction(QSqlDatabase *db) : db_(db), started_(false), pending_(false) {

  started_ = db->transaction();
  if (!started_) {
    error_ = db->lastError().text();
    qLog(Error) << "Could not start transaction:" << error_;
  }

  // Only commit or roll back a transaction started here, not one started by someone else on the same connection.
  pending_ = started_;

}

ScopedTransaction::~ScopedTransaction() {

  if (pending_) {
    qLog(Warning) << "Rolling back transaction";
    db_->rollback();
  }

}

// Returns true if the transaction is still open.
// SQLite rolls back the whole transaction for some errors, like when the disk is full, instead of only the failed statement.
bool ScopedTransaction::active() const {

  if (!pending_) return false;

  const QVariant handle = db_->driver()->handle();
  if (!handle.isValid() || qstrcmp(handle.typeName(), "sqlite3*") != 0) return true;

  sqlite3 *connection = *static_cast<sqlite3* const*>(handle.constData());
  // Autocommit mode means there is no transaction open.
  return connection && sqlite3_get_autocommit(connection) == 0;

}

// Returns false if the transaction was not started here, or could not be committed, in which case it is rolled back.
bool ScopedTransaction::Commit() {

  if (!started_) {
    return false;
  }

  if (!pending_) {
    qLog(Warning) << "Tried to commit a ScopedTransaction twice";
    return false;
  }

  pending_ = false;

  if (!db_->commit()) {
    error_ = db_->lastError().text();
    qLog(Error) << "Could not commit transaction:" << error_;
    db_->rollback();
    return false;
  }

  return true;

}
