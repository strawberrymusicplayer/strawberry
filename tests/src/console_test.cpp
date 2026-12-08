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

#include "gtest_include.h"

#include <memory>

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

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "dialogs/console.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

class ConsoleTest : public ::testing::Test {
 protected:
  void SetUp() override {

    ASSERT_TRUE(temp_dir_.isValid());
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    console_ = std::make_unique<Console>(database_);

    query_ = console_->findChild<QLineEdit*>(u"query"_s);
    ASSERT_TRUE(query_);
    run_ = console_->findChild<QPushButton*>(u"run"_s);
    ASSERT_TRUE(run_);
    output_ = console_->findChild<QTextBrowser*>(u"output"_s);
    ASSERT_TRUE(output_);

  }

  void TearDown() override {
    console_.reset();
    database_->Close();
  }

  QTemporaryDir temp_dir_;
  SharedPtr<Database> database_;
  std::unique_ptr<Console> console_;
  QLineEdit *query_ = nullptr;
  QPushButton *run_ = nullptr;
  QTextBrowser *output_ = nullptr;
};

// Regression test: the query was shown as HTML, so a query with a tag, "<", ">" or "&" was not shown as it was written.
TEST_F(ConsoleTest, QueryIsShownAsWritten) {

  const QString query = u"SELECT 1 WHERE '<i>' <> '&amp;'"_s;
  QSignalSpy error_spy(&*console_, &Console::Error);

  query_->setText(query);
  run_->click();

  EXPECT_TRUE(error_spy.isEmpty());
  const QStringList lines = output_->toPlainText().split(u'\n');
  ASSERT_EQ(2, lines.count());
  EXPECT_EQ(u"> "_s + query, lines[0]);
  EXPECT_EQ(u"1"_s, lines[1]);

}

// Regression test: the values were shown as HTML, so a value with a tag was shown formatted or as a link instead of as it is in the database.
TEST_F(ConsoleTest, ValuesAreShownAsTheyAre) {

  QSignalSpy error_spy(&*console_, &Console::Error);

  query_->setText(u"SELECT '<b>bold</b>', '&amp;', '<a href=\"https://example.com\">link</a>'"_s);
  run_->click();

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

}  // namespace
