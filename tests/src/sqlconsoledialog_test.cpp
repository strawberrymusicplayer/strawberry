/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include "gtest_include.h"

#include <memory>
#include <functional>

#include <QString>
#include <QStringList>
#include <QLineEdit>
#include <QPushButton>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QFont>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QThread>
#include <QSemaphore>
#include <QScopeGuard>
#include <QMetaObject>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QCoreApplication>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "dialogs/sqlconsoledialog.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

class SqlConsoleDialogTest : public ::testing::Test {
 protected:
  void SetUp() override {

    ASSERT_TRUE(temp_dir_.isValid());
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    // The database has its own thread, like in the application.
    database_->moveToThread(&database_thread_);
    database_thread_.start();
    sql_console_dialog_ = std::make_unique<SqlConsoleDialog>(database_);

    query_ = sql_console_dialog_->findChild<QLineEdit*>(u"query"_s);
    ASSERT_TRUE(query_);
    run_ = sql_console_dialog_->findChild<QPushButton*>(u"run"_s);
    ASSERT_TRUE(run_);
    output_ = sql_console_dialog_->findChild<QTextBrowser*>(u"output"_s);
    ASSERT_TRUE(output_);

  }

  void TearDown() override {

    sql_console_dialog_.reset();

    // The connection of the database thread is closed there, then the database is moved back to be deleted here.
    QThread *main_thread = QThread::currentThread();
    Database *database = &*database_;
    QMetaObject::invokeMethod(database, [database, main_thread]() {
      database->Close();
      database->moveToThread(main_thread);
    }, Qt::BlockingQueuedConnection);
    database_thread_.quit();
    database_thread_.wait();
    database_->Close();

  }

  static bool WaitFor(const std::function<bool()> &condition) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
      if (timer.elapsed() > 10000) return false;
      QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    return true;
  }

  // Runs the query, and waits for the result to be shown.
  bool RunQuery(const QString &query) {
    query_->setText(query);
    run_->click();
    return WaitFor([this]() { return run_->isEnabled(); });
  }

  QTemporaryDir temp_dir_;
  QThread database_thread_;
  SharedPtr<Database> database_;
  std::unique_ptr<SqlConsoleDialog> sql_console_dialog_;
  QLineEdit *query_ = nullptr;
  QPushButton *run_ = nullptr;
  QTextBrowser *output_ = nullptr;
};

// Regression test: the query was shown as HTML, so a query with a tag, "<", ">" or "&" was not shown as it was written.
TEST_F(SqlConsoleDialogTest, QueryIsShownAsWritten) {

  const QString query = u"SELECT 1 WHERE '<i>' <> '&amp;'"_s;
  QSignalSpy error_spy(&*sql_console_dialog_, &SqlConsoleDialog::Error);

  ASSERT_TRUE(RunQuery(query));

  EXPECT_TRUE(error_spy.isEmpty());
  const QStringList lines = output_->toPlainText().split(u'\n');
  ASSERT_EQ(2, lines.count());
  EXPECT_EQ(u"> "_s + query, lines[0]);
  EXPECT_EQ(u"1"_s, lines[1]);

}

// Regression test: the values were shown as HTML, so a value with a tag was shown formatted or as a link instead of as it is in the database.
TEST_F(SqlConsoleDialogTest, ValuesAreShownAsTheyAre) {

  QSignalSpy error_spy(&*sql_console_dialog_, &SqlConsoleDialog::Error);

  ASSERT_TRUE(RunQuery(u"SELECT '<b>bold</b>', '&amp;', '<a href=\"https://example.com\">link</a>'"_s));

  EXPECT_TRUE(error_spy.isEmpty());
  const QStringList lines = output_->toPlainText().split(u'\n');
  ASSERT_EQ(2, lines.count());
  EXPECT_EQ(u"<b>bold</b>|&amp;|<a href=\"https://example.com\">link</a>"_s, lines[1]);

  // The values are not shown in bold like the query, and are not a link.
  const QTextBlock block = output_->document()->lastBlock();
  for (QTextBlock::iterator it = block.begin(); !it.atEnd(); ++it) {
    const QTextCharFormat char_format = it.fragment().charFormat();
    EXPECT_NE(QFont::Bold, char_format.fontWeight());
    EXPECT_FALSE(char_format.isAnchor());
  }

}

// Regression test: the query was run in the thread of the window, so the window was blocked while the query waited for the database.
TEST_F(SqlConsoleDialogTest, QueryDoesNotBlockWindow) {

  // The database thread is kept busy, the query has to wait for it.
  QSemaphore database_busy;
  QSemaphore database_released;
  QMetaObject::invokeMethod(&*database_, [&database_busy, &database_released]() {
    database_busy.release();
    database_released.acquire();
  }, Qt::QueuedConnection);
  const auto release_database = qScopeGuard([&database_released]() { database_released.release(); });
  ASSERT_TRUE(database_busy.tryAcquire(1, 10000));

  query_->setText(u"SELECT 1"_s);
  run_->click();

  // The window keeps handling events while the query waits for the database.
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < 200) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }

  // There is no result yet, and the query can't be run again until there is.
  EXPECT_FALSE(run_->isEnabled());
  EXPECT_TRUE(output_->toPlainText().isEmpty());

  database_released.release();
  EXPECT_TRUE(WaitFor([this]() { return run_->isEnabled(); }));
  EXPECT_EQ(u"> SELECT 1\n1"_s, output_->toPlainText());

}

TEST_F(SqlConsoleDialogTest, RowsAreLimited) {

  ASSERT_TRUE(RunQuery(QStringLiteral("WITH RECURSIVE numbers(n) AS (SELECT 1 UNION ALL SELECT n + 1 FROM numbers WHERE n < %1) SELECT n FROM numbers").arg(SqlConsoleDialog::kMaxRows + 5)));

  const QStringList lines = output_->toPlainText().split(u'\n');
  ASSERT_EQ(SqlConsoleDialog::kMaxRows + 2, lines.count());
  EXPECT_EQ(u"1"_s, lines[1]);
  EXPECT_EQ(QString::number(SqlConsoleDialog::kMaxRows), lines[SqlConsoleDialog::kMaxRows]);
  EXPECT_EQ(SqlConsoleDialog::tr("Only the first %n rows are shown.", nullptr, SqlConsoleDialog::kMaxRows), lines.last());

}

TEST_F(SqlConsoleDialogTest, RowsAffectedAreShown) {

  ASSERT_TRUE(RunQuery(u"CREATE TABLE test (value INTEGER)"_s));
  ASSERT_TRUE(RunQuery(u"INSERT INTO test (value) VALUES (1), (2)"_s));

  const QStringList lines = output_->toPlainText().split(u'\n');
  ASSERT_FALSE(lines.isEmpty());
  EXPECT_EQ(SqlConsoleDialog::tr("%n rows affected.", nullptr, 2), lines.last());

}

// Regression test: an error after the first row was ignored, so the rows before it were shown as if they were the whole result.
TEST_F(SqlConsoleDialogTest, ErrorAfterFirstRowIsReported) {

  QSignalSpy error_spy(&*sql_console_dialog_, &SqlConsoleDialog::Error);

  // The absolute value of the smallest integer can't be stored.
  const QString query = u"SELECT abs(column1) FROM (VALUES (1), (2), (-9223372036854775807 - 1), (4))"_s;
  ASSERT_TRUE(RunQuery(query));

  ASSERT_EQ(1, error_spy.count());
  EXPECT_FALSE(error_spy.first().first().toString().isEmpty());
  EXPECT_EQ(QStringList() << u"> "_s + query << u"1"_s << u"2"_s, output_->toPlainText().split(u'\n'));

  // The next query has no error.
  error_spy.clear();
  ASSERT_TRUE(RunQuery(u"SELECT 3"_s));
  EXPECT_TRUE(error_spy.isEmpty());
  EXPECT_TRUE(output_->toPlainText().endsWith(u"\n3"_s));

}

}  // namespace
