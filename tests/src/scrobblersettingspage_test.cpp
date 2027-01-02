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
#include <QDesktopServices>
#include <QList>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QString>
#include <QTimer>
#include <QVariant>

#include "test_utils.h"
#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "constants/lastfmsettings.h"
#include "constants/listenbrainzsettings.h"
#include "constants/scrobblersettings.h"
#include "scrobbler/audioscrobbler.h"
#include "scrobbler/lastfmscrobbler.h"
#include "scrobbler/listenbrainzscrobbler.h"
#include "settings/scrobblersettingspage.h"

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
    button->click();
    ASSERT_EQ(1, url_handler_.urls().count());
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

}  // namespace
