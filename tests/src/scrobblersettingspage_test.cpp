/*
 * Strawberry Music Player
 * Copyright 2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <memory>

#include <QApplication>
#include <QCheckBox>
#include <QDesktopServices>
#include <QLineEdit>
#include <QList>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariant>
#include <QWidget>

#include "test_utils.h"
#include "messageboxreader.h"
#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "constants/lastfmsettings.h"
#include "constants/listenbrainzsettings.h"
#include "constants/scrobblersettings.h"
#include "scrobbler/audioscrobbler.h"
#include "scrobbler/lastfmscrobbler.h"
#include "scrobbler/listenbrainzscrobbler.h"
#include "settings/scrobblersettingspage.h"
#include "widgets/loginstatewidget.h"

using std::make_shared;
using std::make_unique;
using namespace Qt::Literals::StringLiterals;

namespace {

constexpr int kSavedSubmitDelay = 10;
constexpr int kChangedSubmitDelay = 25;

class ScrobblerSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    RemoveSettings();
    Settings s;
    s.beginGroup(ScrobblerSettings::kSettingsGroup);
    s.setValue(ScrobblerSettings::kSubmit, kSavedSubmitDelay);
    s.endGroup();
    s.beginGroup(LastFMScrobbler::kSettingsGroup);
    s.setValue(LastFMSettings::kUseCustomApiCredentials, true);
    s.setValue(LastFMSettings::kClientId, u"id"_s);
    s.setValue(LastFMSettings::kClientSecret, u"secret"_s);
    s.endGroup();
    s.beginGroup(ListenBrainzScrobbler::kSettingsGroup);
    s.setValue(ListenBrainzSettings::kUseCustomApiCredentials, true);
    s.setValue(ListenBrainzSettings::kClientId, u"id"_s);
    s.setValue(ListenBrainzSettings::kClientSecret, u"secret"_s);
    s.endGroup();
    s.sync();

    // The login page must not be opened in a real web browser.
    QDesktopServices::setUrlHandler(u"https"_s, &url_handler_, "OpenUrl");

    scrobbler_ = make_shared<AudioScrobbler>();
    lastfm_scrobbler_ = make_shared<LastFMScrobbler>(scrobbler_->settings(), nullptr);
    listenbrainz_scrobbler_ = make_shared<ListenBrainzScrobbler>(scrobbler_->settings(), nullptr);
    scrobbler_->AddService(lastfm_scrobbler_);
    scrobbler_->AddService(listenbrainz_scrobbler_);

    page_ = make_unique<ScrobblerSettingsPage>(nullptr, scrobbler_);
    page_->Load();
    submit_delay_ = page_->findChild<QSpinBox*>(u"spinbox_submit"_s);
    ASSERT_NE(nullptr, submit_delay_);
    ASSERT_EQ(kSavedSubmitDelay, submit_delay_->value());
  }

  void TearDown() override {
    page_.reset();
    QDesktopServices::unsetUrlHandler(u"https"_s);
    RemoveSettings();
  }

  static void RemoveSettings() {
    Settings s;
    s.remove(QLatin1String(ScrobblerSettings::kSettingsGroup));
    s.remove(QLatin1String(LastFMScrobbler::kSettingsGroup));
    s.remove(QLatin1String(ListenBrainzScrobbler::kSettingsGroup));
  }

  static int SavedSubmitDelay() {
    Settings s;
    s.beginGroup(ScrobblerSettings::kSettingsGroup);
    return s.value(ScrobblerSettings::kSubmit).toInt();
  }

  // Starts a login, which waits for the web browser afterwards.
  void Login(const QString &button_name) {
    QPushButton *button = page_->findChild<QPushButton*>(button_name);
    ASSERT_NE(nullptr, button);
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &timer, []() {
      QMessageBox *messagebox = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
      if (messagebox) messagebox->button(QMessageBox::Open)->click();
    });
    timer.start(10);
    const qsizetype urls_count = url_handler_.urls().count();
    button->click();
    ASSERT_EQ(urls_count + 1, url_handler_.urls().count());
  }

  void TestLoginAfterCancel() {
    page_->Reject();
    Q_EMIT lastfm_scrobbler_->AuthenticationComplete(true);
    Q_EMIT listenbrainz_scrobbler_->AuthenticationComplete(true);
    EXPECT_EQ(kSavedSubmitDelay, SavedSubmitDelay());
    page_->Load();
    EXPECT_EQ(kSavedSubmitDelay, submit_delay_->value());
  }

  void TestLoginBeforeApply() {
    Q_EMIT lastfm_scrobbler_->AuthenticationComplete(true);
    Q_EMIT listenbrainz_scrobbler_->AuthenticationComplete(true);
    EXPECT_EQ(kSavedSubmitDelay, SavedSubmitDelay());
    EXPECT_EQ(kChangedSubmitDelay, submit_delay_->value());
    page_->Apply();
    EXPECT_EQ(kChangedSubmitDelay, SavedSubmitDelay());
  }

  // Fails the logins which are waiting, and returns how many message boxes were shown.
  int FailLogins() const {
    int messageboxes = 0;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &timer, [&messageboxes]() {
      QMessageBox *messagebox = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
      if (!messagebox) return;
      ++messageboxes;
      messagebox->accept();
    });
    timer.start(10);
    Q_EMIT lastfm_scrobbler_->AuthenticationComplete(false, u"Error"_s);
    Q_EMIT listenbrainz_scrobbler_->AuthenticationComplete(false, u"Error"_s);
    return messageboxes;
  }

  void TestLoginFailure(const QString &button_name) {

    // The page is not shown when another page is selected in the dialog.
    QWidget dialog;
    page_->setParent(&dialog);
    page_->hide();

    dialog.show();
    ASSERT_NO_FATAL_FAILURE(Login(button_name));
    EXPECT_FALSE(page_->isVisible());
    EXPECT_EQ(1, FailLogins());

    page_->show();
    ASSERT_NO_FATAL_FAILURE(Login(button_name));
    EXPECT_TRUE(page_->isVisible());
    EXPECT_EQ(1, FailLogins());

    ASSERT_NO_FATAL_FAILURE(Login(button_name));
    const QPushButton *login_button = page_->findChild<QPushButton*>(button_name);
    EXPECT_FALSE(login_button->isEnabledTo(&*page_));
    dialog.hide();
    EXPECT_EQ(0, FailLogins());

    // The login is finished, so it can be started again when the dialog is opened again.
    EXPECT_TRUE(login_button->isEnabledTo(&*page_));

    page_->setParent(nullptr);

  }

  // Creates the services and the page again with saved sessions.
  void LoadWithSessions() {
    Settings s;
    s.beginGroup(LastFMScrobbler::kSettingsGroup);
    s.setValue("username", u"user"_s);
    s.setValue("session_key", u"key"_s);
    s.endGroup();
    s.beginGroup(ListenBrainzScrobbler::kSettingsGroup);
    s.setValue("token_type", u"Bearer"_s);
    s.setValue("access_token", u"access_token"_s);
    s.setValue(ScrobblerSettings::kUserToken, u"token"_s);
    s.endGroup();
    s.sync();
    page_.reset();
    scrobbler_ = make_shared<AudioScrobbler>();
    lastfm_scrobbler_ = make_shared<LastFMScrobbler>(scrobbler_->settings(), nullptr);
    listenbrainz_scrobbler_ = make_shared<ListenBrainzScrobbler>(scrobbler_->settings(), nullptr);
    scrobbler_->AddService(lastfm_scrobbler_);
    scrobbler_->AddService(listenbrainz_scrobbler_);
    page_ = make_unique<ScrobblerSettingsPage>(nullptr, scrobbler_);
    page_->Load();
  }

  bool ShowsSignedIn(const QString &login_state_name) const {
    return !page_->findChild<LoginStateWidget*>(login_state_name)->findChild<QWidget*>(u"signed_in"_s)->isHidden();
  }

  // The warning that ListenBrainz also needs the user token.
  bool ShowsUserTokenWarning() const {
    return !page_->findChild<LoginStateWidget*>(u"widget_listenbrainz_login_state"_s)->findChild<QWidget*>(u"account_type"_s)->isHidden();
  }

  void SetText(const QString &name, const QString &text) const { page_->findChild<QLineEdit*>(name)->setText(text); }

  TestUrlHandler url_handler_;
  SharedPtr<AudioScrobbler> scrobbler_;
  SharedPtr<LastFMScrobbler> lastfm_scrobbler_;
  SharedPtr<ListenBrainzScrobbler> listenbrainz_scrobbler_;
  std::unique_ptr<ScrobblerSettingsPage> page_;
  QSpinBox *submit_delay_ = nullptr;
};

// Regression test: all options on the page were saved when a login was finished, also when the dialog was cancelled in the meantime.
TEST_F(ScrobblerSettingsPageTest, LastFMLoginFinishedAfterCancelDoesNotSave) {

  submit_delay_->setValue(kChangedSubmitDelay);
  ASSERT_NO_FATAL_FAILURE(Login(u"button_lastfm_login"_s));
  TestLoginAfterCancel();

}

TEST_F(ScrobblerSettingsPageTest, ListenBrainzLoginFinishedAfterCancelDoesNotSave) {

  submit_delay_->setValue(kChangedSubmitDelay);
  ASSERT_NO_FATAL_FAILURE(Login(u"button_listenbrainz_login"_s));
  TestLoginAfterCancel();

}

// Options changed before the login was finished are kept, and saved when the settings are applied.
TEST_F(ScrobblerSettingsPageTest, LastFMLoginKeepsChangesUntilApply) {

  submit_delay_->setValue(kChangedSubmitDelay);
  ASSERT_NO_FATAL_FAILURE(Login(u"button_lastfm_login"_s));
  TestLoginBeforeApply();

}

TEST_F(ScrobblerSettingsPageTest, ListenBrainzLoginKeepsChangesUntilApply) {

  submit_delay_->setValue(kChangedSubmitDelay);
  ASSERT_NO_FATAL_FAILURE(Login(u"button_listenbrainz_login"_s));
  TestLoginBeforeApply();

}

// Regression test: the message box for a failed login was also shown after the dialog was closed.
TEST_F(ScrobblerSettingsPageTest, LastFMLoginFailureIsOnlyShownWithDialog) {
  TestLoginFailure(u"button_lastfm_login"_s);
}

TEST_F(ScrobblerSettingsPageTest, ListenBrainzLoginFailureIsOnlyShownWithDialog) {
  TestLoginFailure(u"button_listenbrainz_login"_s);
}

// Regression test: turning scrobbling on or off in the main window while the settings dialog was open was changed back when another option on the page was saved.
TEST_F(ScrobblerSettingsPageTest, ScrobblingToggledOutsideThePageIsKept) {

  QCheckBox *checkbox_enable = page_->findChild<QCheckBox*>(u"checkbox_enable"_s);
  QCheckBox *checkbox_offline = page_->findChild<QCheckBox*>(u"checkbox_offline"_s);
  ASSERT_NE(nullptr, checkbox_enable);
  ASSERT_NE(nullptr, checkbox_offline);
  ASSERT_FALSE(scrobbler_->enabled());
  ASSERT_FALSE(scrobbler_->offline());

  scrobbler_->ToggleScrobbling();
  scrobbler_->ToggleOffline();
  ASSERT_TRUE(scrobbler_->enabled());
  submit_delay_->setValue(kChangedSubmitDelay);
  page_->Apply();
  EXPECT_EQ(kChangedSubmitDelay, SavedSubmitDelay());
  EXPECT_TRUE(scrobbler_->enabled());
  EXPECT_TRUE(scrobbler_->offline());
  EXPECT_TRUE(checkbox_enable->isChecked());
  EXPECT_TRUE(checkbox_offline->isChecked());

  // Changing it on the page is saved.
  checkbox_enable->setChecked(false);
  checkbox_offline->setChecked(false);
  page_->Apply();
  EXPECT_FALSE(scrobbler_->enabled());
  EXPECT_FALSE(scrobbler_->offline());

}

// Regression test: the error of a failed login can have text from the web browser or the server, and was shown as HTML when it had HTML tags.
TEST_F(ScrobblerSettingsPageTest, LoginErrorIsShownAsPlainText) {

  page_->show();
  ASSERT_NO_FATAL_FAILURE(Login(u"button_lastfm_login"_s));
  ASSERT_NO_FATAL_FAILURE(Login(u"button_listenbrainz_login"_s));

  const QString error = u"Access denied, <a href=\"https://example.com/\">log in here</a>"_s;
  const MessageBoxReader messagebox_reader;
  Q_EMIT lastfm_scrobbler_->AuthenticationComplete(false, error);
  Q_EMIT listenbrainz_scrobbler_->AuthenticationComplete(false, error);
  EXPECT_EQ(QStringList() << error << error, messagebox_reader.texts());
  EXPECT_EQ(QList<Qt::TextFormat>() << Qt::PlainText << Qt::PlainText, messagebox_reader.text_formats());

}

// Regression test: the page still showed that the user was signed in after the session was cleared by applying other API credentials, and the login button stayed hidden.
TEST_F(ScrobblerSettingsPageTest, LoginStateIsUpdatedWhenCredentialsAreApplied) {

  const QString lastfm = u"widget_lastfm_login_state"_s;
  const QString listenbrainz = u"widget_listenbrainz_login_state"_s;

  LoadWithSessions();
  ASSERT_TRUE(ShowsSignedIn(lastfm));
  ASSERT_TRUE(ShowsSignedIn(listenbrainz));

  SetText(u"lineedit_lastfm_client_id"_s, u"other_id"_s);
  SetText(u"lineedit_listenbrainz_client_id"_s, u"other_id"_s);
  page_->Apply();
  EXPECT_FALSE(lastfm_scrobbler_->authenticated());
  EXPECT_FALSE(listenbrainz_scrobbler_->authenticated());
  EXPECT_FALSE(ShowsSignedIn(lastfm));
  EXPECT_FALSE(ShowsSignedIn(listenbrainz));
  EXPECT_TRUE(page_->findChild<QPushButton*>(u"button_lastfm_login"_s)->isVisibleTo(&*page_));
  EXPECT_TRUE(page_->findChild<QPushButton*>(u"button_listenbrainz_login"_s)->isVisibleTo(&*page_));

}

// A login which is waiting for the web browser is still shown as in progress when the settings are applied.
TEST_F(ScrobblerSettingsPageTest, ApplyKeepsLoginInProgress) {

  for (const QString &button_name : QStringList{u"button_lastfm_login"_s, u"button_listenbrainz_login"_s}) {
    ASSERT_NO_FATAL_FAILURE(Login(button_name));
    submit_delay_->setValue(submit_delay_->value() + 1);
    page_->Apply();
    EXPECT_FALSE(page_->findChild<QPushButton*>(button_name)->isEnabledTo(&*page_)) << button_name.toStdString();
  }

}

// Regression test: ListenBrainz needs both the login and the user token, but the page only showed that the user was signed in after a login without the user token, and that the user was not signed in when the settings were opened again.
TEST_F(ScrobblerSettingsPageTest, MissingListenBrainzUserTokenIsShown) {

  const QString listenbrainz = u"widget_listenbrainz_login_state"_s;
  const QString user_token = u"lineedit_listenbrainz_user_token"_s;

  // The warning is only shown when the user is signed in.
  EXPECT_FALSE(ShowsSignedIn(listenbrainz));
  EXPECT_FALSE(ShowsUserTokenWarning());

  ASSERT_NO_FATAL_FAILURE(Login(u"button_listenbrainz_login"_s));
  EXPECT_FALSE(ShowsUserTokenWarning());
  Q_EMIT listenbrainz_scrobbler_->AuthenticationComplete(true);
  EXPECT_TRUE(ShowsSignedIn(listenbrainz));
  EXPECT_TRUE(ShowsUserTokenWarning());
  SetText(user_token, u"token"_s);
  EXPECT_FALSE(ShowsUserTokenWarning());

  LoadWithSessions();
  EXPECT_TRUE(ShowsSignedIn(listenbrainz));
  EXPECT_FALSE(ShowsUserTokenWarning());

  // The session is kept without the user token.
  SetText(user_token, QString());
  page_->Apply();
  EXPECT_FALSE(listenbrainz_scrobbler_->authenticated());
  EXPECT_TRUE(ShowsSignedIn(listenbrainz));
  EXPECT_TRUE(ShowsUserTokenWarning());
  page_->Load();
  EXPECT_TRUE(ShowsSignedIn(listenbrainz));
  EXPECT_TRUE(ShowsUserTokenWarning());

  SetText(user_token, u"token"_s);
  page_->Apply();
  EXPECT_TRUE(listenbrainz_scrobbler_->authenticated());
  EXPECT_TRUE(ShowsSignedIn(listenbrainz));
  EXPECT_FALSE(ShowsUserTokenWarning());

  SetText(user_token, QString());
  EXPECT_TRUE(ShowsUserTokenWarning());
  page_->findChild<LoginStateWidget*>(listenbrainz)->findChild<QPushButton*>(u"sign_out"_s)->click();
  EXPECT_FALSE(ShowsSignedIn(listenbrainz));
  EXPECT_FALSE(ShowsUserTokenWarning());

}

}  // namespace
