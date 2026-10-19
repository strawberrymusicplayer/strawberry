/*
 * Strawberry Music Player
 * Copyright 2026, Strawberry Music Player contributors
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

#ifndef JELLYFINSETTINGSPAGE_H
#define JELLYFINSETTINGSPAGE_H

#include "config.h"

#include <QUrl>
#include <QString>

#include "includes/shared_ptr.h"
#include "settings/streamingsettingspage.h"
#include "credentialsmanager/credentialsreply.h"

class QEvent;
class StreamingService;
class StreamingServices;
class CredentialsManager;
class Ui_JellyfinSettingsPage;

class JellyfinSettingsPage : public StreamingSettingsPage {
  Q_OBJECT

 public:
  explicit JellyfinSettingsPage(SettingsDialog *dialog, const SharedPtr<StreamingServices> streaming_services, const SharedPtr<CredentialsManager> credentials_manager, QWidget *parent = nullptr);
  ~JellyfinSettingsPage() override;

  void Load() override;
  void Save() override;
  bool IsChanged() const override;

 private Q_SLOTS:
  void TestClicked();
  void TestSuccess();
  void TestFailure(const QString &failure_reason);
  void ReadPasswordFinished();
  void SavePasswordFinished();
  void EnableToggled(const bool enabled);

 protected:
  bool eventFilter(QObject *object, QEvent *event) override;
  void ConnectService(StreamingService *service) override;
  void ServiceChanged() override;

 private:
  static bool IsValidServerUrl(const QUrl &server_url);
  void ReadPassword();
  bool PasswordBackendChanged() const;
  void StartPasswordRead();
  void SavePassword(const QString &password);
  bool ConfirmServerUrl(const QUrl &server_url);
  Ui_JellyfinSettingsPage *ui_;
  const SharedPtr<CredentialsManager> credentials_manager_;
  bool test_pending_;
  CredentialsReplyPtr read_password_reply_;
  CredentialsReplyPtr save_password_reply_;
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
  bool password_requested_;  // The password was read, or is being read, from the credentials manager.
  QUrl confirmed_server_url_;  // HTTP server URL the user accepted sending the credentials unencrypted to.
};

#endif  // JELLYFINSETTINGSPAGE_H
