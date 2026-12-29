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

#include <QCoreApplication>
#include <QWidget>
#include <QLineEdit>
#include <QLabel>

#include "widgets/loginstatewidget.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Regression test: when a login failed, the last credential field was focused right away, not after returning to the event loop, like when the user might have just closed a dialog and the widget is not active yet.
TEST(LoginStateWidgetTest, CredentialFieldFocusedAfterReturningToEventLoop) {

  QWidget window;
  LoginStateWidget *login_state = new LoginStateWidget(&window);
  QLineEdit *password = new QLineEdit(&window);
  password->setText(u"secret"_s);
  login_state->AddCredentialField(password);

  login_state->SetLoggedIn(LoginStateWidget::State::LoginInProgress);
  login_state->SetLoggedIn(LoginStateWidget::State::LoggedOut);
  EXPECT_FALSE(password->hasSelectedText());

  QCoreApplication::processEvents();
  EXPECT_TRUE(password->hasSelectedText());

}

// Regression test: the account name was put in the rich text label without escaping it, so characters like < changed the label.
TEST(LoginStateWidgetTest, AccountNameIsEscaped) {

  LoginStateWidget login_state;
  login_state.SetLoggedIn(LoginStateWidget::State::LoggedIn, u"<i>x"_s);

  QLabel *signed_in_label = login_state.findChild<QLabel*>(u"signed_in_label"_s);
  ASSERT_NE(nullptr, signed_in_label);
  EXPECT_TRUE(signed_in_label->text().contains(u"<b>&lt;i&gt;x</b>"_s)) << signed_in_label->text().toStdString();

}

}  // namespace
