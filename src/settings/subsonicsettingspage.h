/*
 * Strawberry Music Player
 * Copyright 2019-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef SUBSONICSETTINGSPAGE_H
#define SUBSONICSETTINGSPAGE_H

#include "config.h"

#include <QObject>
#include <QString>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "constants/subsonicsettings.h"
#include "settings/streamingsettingspage.h"
#include "credentialsmanager/credentialsreply.h"

class QEvent;
class SettingsDialog;
class StreamingService;
class StreamingServices;
class CredentialsManager;
class Ui_SubsonicSettingsPage;

class SubsonicSettingsPage : public StreamingSettingsPage {
  Q_OBJECT

 public:
  explicit SubsonicSettingsPage(SettingsDialog *dialog, const SharedPtr<StreamingServices> streaming_services, const SharedPtr<CredentialsManager> credentials_manager, QWidget *parent = nullptr);
  ~SubsonicSettingsPage() override;

  void Load() override;
  void Save() override;
  bool IsChanged() const override;

  bool eventFilter(QObject *object, QEvent *event) override;

 protected:
  void ConnectService(StreamingService *service) override;

 private Q_SLOTS:
  void DeleteSongsClicked();
  void CheckboxDownloadAlbumCoversToggled(bool enabled);
  void TestClicked();
  void TestSuccess();
  void TestFailure(const QString &failure_reason);
  void ReadPasswordFinished();
  void SavePasswordFinished();

 private:
  bool PasswordBackendChanged() const;
  void StartPasswordRead();
  void SavePassword(const QString &password);

 private:
  Ui_SubsonicSettingsPage *ui_;
  const SharedPtr<CredentialsManager> credentials_manager_;
  QString loaded_password_;
  // The credentials backend the password was loaded from, see CredentialsManager::BackendSelection().
  QString loaded_password_backend_;
  QString previous_backend_password_;  // The password read from the previous backend when another backend was selected meanwhile, it's saved in the new backend when no password is stored there.
  QUrl read_password_server_url_;  // The server URL and username the password is read for.
  QString read_password_username_;
  QString saving_password_;  // The password being written to the credentials manager, empty to remove it.
  bool password_save_failed_;  // Writing the password failed, the password is written again on the next save until it succeeds.
  QString unsaved_password_;  // The password that failed to be written, it's shown in the password field when the page is loaded again.
  bool password_deleted_;  // The password was deleted by this page, also before the page was loaded again, so it's also deleted from another credentials backend selected since, until a password is loaded or saved.
  CredentialsReplyPtr read_password_reply_;
  CredentialsReplyPtr save_password_reply_;
};

#endif  // SUBSONICSETTINGSPAGE_H
