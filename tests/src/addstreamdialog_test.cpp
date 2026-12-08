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

#include <QString>
#include <QUrl>
#include <QLineEdit>
#include <QPushButton>
#include <QDialogButtonBox>

#include "dialogs/addstreamdialog.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class AddStreamDialogTest : public ::testing::Test {
 protected:
  void SetUp() override {

    url_ = dialog_.findChild<QLineEdit*>(u"url"_s);
    ASSERT_TRUE(url_);
    QDialogButtonBox *button_box = dialog_.findChild<QDialogButtonBox*>(u"button_box"_s);
    ASSERT_TRUE(button_box);
    ok_ = button_box->button(QDialogButtonBox::Ok);
    ASSERT_TRUE(ok_);

  }

  AddStreamDialog dialog_;
  QLineEdit *url_ = nullptr;
  QPushButton *ok_ = nullptr;
};

TEST_F(AddStreamDialogTest, UrlIsAccepted) {

  url_->setText(u"https://example.com/stream"_s);

  EXPECT_TRUE(ok_->isEnabled());
  EXPECT_EQ(QUrl(u"https://example.com/stream"_s), dialog_.url());

}

TEST_F(AddStreamDialogTest, TextWhichIsNotAUrlIsNotAccepted) {

  EXPECT_FALSE(ok_->isEnabled());

  url_->setText(u"example.com/stream"_s);
  EXPECT_FALSE(ok_->isEnabled());

  url_->setText(u"   "_s);
  EXPECT_FALSE(ok_->isEnabled());

}

// Regression test: a URL with spaces around it, like a URL which is pasted, was not accepted.
TEST_F(AddStreamDialogTest, SpacesAroundUrlAreIgnored) {

  url_->setText(u"  https://example.com/stream \t"_s);

  EXPECT_TRUE(ok_->isEnabled());
  EXPECT_EQ(QUrl(u"https://example.com/stream"_s), dialog_.url());

}

}  // namespace
