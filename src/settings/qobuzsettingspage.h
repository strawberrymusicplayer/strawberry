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

#ifndef QOBUZSETTINGSPAGE_H
#define QOBUZSETTINGSPAGE_H

#include <QObject>
#include <QString>

#include "includes/shared_ptr.h"
#include "settings/streamingsettingspage.h"

class QShowEvent;
class QEvent;
class SettingsDialog;
class StreamingService;
class StreamingServices;
class NetworkAccessManager;
class QobuzApiCredentialFetcher;
class Ui_QobuzSettingsPage;

class QobuzSettingsPage : public StreamingSettingsPage {
  Q_OBJECT

 public:
  explicit QobuzSettingsPage(SettingsDialog *dialog, const SharedPtr<StreamingServices> streaming_services, const SharedPtr<NetworkAccessManager> network, QWidget *parent = nullptr);
  ~QobuzSettingsPage() override;

  void Load() override;
  void Save() override;

  bool eventFilter(QObject *object, QEvent *event) override;

 protected:
  void showEvent(QShowEvent *e) override;
  void ConnectService(StreamingService *service) override;
  void ServiceChanged() override;

 private Q_SLOTS:
  void LoginClicked();
  void LogoutClicked();
  void LoginSuccess();
  void LoginFailure(const QString &failure_reason);
  void FetchApiCredentialsClicked();
  void ApiCredentialsFetched(const QString &app_id, const QString &app_secret, const QString &login_app_id, const QString &private_key);
  void ApiCredentialsFetchError(const QString &error);

 private:
  void UpdateLoginState();

 private:
  Ui_QobuzSettingsPage *ui_;
  const SharedPtr<NetworkAccessManager> network_;
  QobuzApiCredentialFetcher *api_credential_fetcher_;
};

#endif  // QOBUZSETTINGSPAGE_H
