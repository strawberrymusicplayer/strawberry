/*
 * Strawberry Music Player
 * Copyright 2025, Strawberry Music Player contributors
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

#include <QObject>
#include <QString>
#include <QUrl>
#include <QCheckBox>
#include <QComboBox>
#include <QPushButton>
#include <QMessageBox>
#include <QEvent>
#include <QShowEvent>

#include "includes/shared_ptr.h"
#include "settings.h"
#include "settingsdialog.h"
#include "plexsettingspage.h"
#include "ui_plexsettingspage.h"
#include "core/iconloader.h"
#include "plex/plexservice.h"
#include "widgets/loginstatewidget.h"
#include "constants/plexsettings.h"

using namespace Qt::Literals::StringLiterals;
using namespace PlexSettings;

namespace {
// Servers in the server list store the machine identifier, and the URL from plex.tv, which is only a guess and not tested for reachability.
constexpr int kMachineIdentifierRole = Qt::UserRole;
constexpr int kServerUrlRole = Qt::UserRole + 1;
}  // namespace

PlexSettingsPage::PlexSettingsPage(SettingsDialog *dialog, const SharedPtr<StreamingServices> streaming_services, QWidget *parent)
    : StreamingSettingsPage(dialog, streaming_services, Song::Source::Plex, parent),
      ui_(new Ui::PlexSettingsPage),
      login_pending_(false),
      test_pending_(false) {

  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load(u"plex"_s, true, 0, 32));

  QObject::connect(ui_->button_login, &QPushButton::clicked, this, &PlexSettingsPage::LoginClicked);
  QObject::connect(ui_->login_state, &LoginStateWidget::LogoutClicked, this, &PlexSettingsPage::LogoutClicked);
  QObject::connect(ui_->button_refresh_servers, &QPushButton::clicked, this, &PlexSettingsPage::RefreshServersClicked);
  QObject::connect(ui_->button_test, &QPushButton::clicked, this, &PlexSettingsPage::TestClicked);
  QObject::connect(ui_->button_deletesongs, &QPushButton::clicked, this, &PlexSettingsPage::DeleteSongsClicked);

  if (dialog) dialog->installEventFilter(this);

  InitStreamingService(QList<QWidget*>() << ui_->button_login << ui_->login_state << ui_->button_refresh_servers << ui_->button_test << ui_->button_deletesongs);

}

PlexSettingsPage::~PlexSettingsPage() { delete ui_; }

void PlexSettingsPage::ConnectService(StreamingService *service) {

  PlexService *plex_service = qobject_cast<PlexService*>(service);
  if (!plex_service) return;

  QObject::connect(plex_service, &StreamingService::LoginSuccess, this, &PlexSettingsPage::LoginSuccess);
  QObject::connect(plex_service, &StreamingService::LoginFailure, this, &PlexSettingsPage::LoginFailure);
  QObject::connect(plex_service, &PlexService::ServersFound, this, &PlexSettingsPage::ServersFound);
  QObject::connect(plex_service, &StreamingService::TestSuccess, this, &PlexSettingsPage::TestSuccess);
  QObject::connect(plex_service, &StreamingService::TestFailure, this, &PlexSettingsPage::TestFailure);

}

void PlexSettingsPage::ServiceChanged() {

  // The requests of a removed service are not finished.
  login_pending_ = false;
  test_pending_ = false;
  UpdateButtons();
  UpdateLoginState();

}

void PlexSettingsPage::UpdateButtons() {

  // Keep the buttons disabled while their request is pending.
  const bool running = service_running();
  ui_->button_login->setEnabled(running && !login_pending_);
  ui_->button_test->setEnabled(running && !test_pending_);

}

void PlexSettingsPage::UpdateLoginState() {

  const SharedPtr<PlexService> plex_service = service<PlexService>();
  ui_->login_state->SetLoggedIn(plex_service && plex_service->authenticated() ? LoginStateWidget::State::LoggedIn : LoginStateWidget::State::LoggedOut);

}

void PlexSettingsPage::showEvent(QShowEvent *e) {

  UpdateLoginState();
  SettingsPage::showEvent(e);

}

void PlexSettingsPage::DeleteSongsClicked() {

  if (const SharedPtr<PlexService> plex_service = service<PlexService>()) {
    plex_service->DeleteSongs();
  }

}

void PlexSettingsPage::Load() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  ui_->enable->setChecked(s.value(kEnabled, kDefaultEnabled).toBool());
  const QUrl server_url = s.value(kServerUrl).toUrl();
  const QString server_url_text = s.value(kServerUrl).toString();
  const QString server_name = s.value(kServerName).toString();
  const QString machine_identifier = s.value(kServerMachineIdentifier).toString();
  if (!machine_identifier.isEmpty()) {
    int idx = ui_->server_url->findData(machine_identifier, kMachineIdentifierRole);
    if (idx == -1) {
      ui_->server_url->addItem(server_name.isEmpty() ? server_url.toString() : server_name);
      idx = ui_->server_url->count() - 1;
      ui_->server_url->setItemData(idx, machine_identifier, kMachineIdentifierRole);
      ui_->server_url->setItemData(idx, server_url, kServerUrlRole);
    }
    ui_->server_url->setCurrentIndex(idx);
  }
  else if (!server_url_text.isEmpty()) {
    // A manually entered URL.
    ui_->server_url->setCurrentText(server_url_text);
  }
  else {
    ui_->server_url->setCurrentIndex(-1);
    ui_->server_url->clearEditText();
  }
  ui_->checkbox_verify_certificate->setChecked(s.value(kVerifyCertificate, kDefaultVerifyCertificate).toBool());
  ui_->checkbox_download_album_covers->setChecked(s.value(kDownloadAlbumCovers, kDefaultDownloadAlbumCovers).toBool());
  s.endGroup();

  const SharedPtr<PlexService> plex_service = service<PlexService>();
  if (plex_service && plex_service->authenticated()) ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedIn);

  Init(ui_->layout_plexsettingspage->parentWidget());

  if (!Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

}

QString PlexSettingsPage::MachineIdentifierFromUi() const {

  // The text is different from the selected server when a URL is entered manually.
  const int idx = ui_->server_url->currentIndex();
  if (idx == -1 || ui_->server_url->itemText(idx) != ui_->server_url->currentText()) return QString();

  return ui_->server_url->itemData(idx, kMachineIdentifierRole).toString();

}

QUrl PlexSettingsPage::ServerUrlFromUi() const {

  const int idx = ui_->server_url->currentIndex();
  if (idx != -1 && ui_->server_url->itemText(idx) == ui_->server_url->currentText()) {
    // Prefer the connection the service tested for the configured server, the URL from the server list is only a guess.
    const QString machine_identifier = ui_->server_url->itemData(idx, kMachineIdentifierRole).toString();
    const SharedPtr<PlexService> plex_service = service<PlexService>();
    if (plex_service && !machine_identifier.isEmpty() && machine_identifier == plex_service->server_machine_identifier() && plex_service->server_url().isValid()) {
      return plex_service->server_url();
    }
    const QUrl server_url = ui_->server_url->itemData(idx, kServerUrlRole).toUrl();
    if (!server_url.isEmpty()) return server_url;
  }

  return QUrl(ui_->server_url->currentText().trimmed());

}

QString PlexSettingsPage::ServerTokenForMachineIdentifier(const QString &machine_identifier) const {

  for (const PlexService::Server &server : servers_) {
    if (server.machine_identifier == machine_identifier) {
      return server.owned ? QString() : server.access_token;
    }
  }

  const SharedPtr<PlexService> plex_service = service<PlexService>();
  return plex_service && plex_service->authenticated() && machine_identifier == plex_service->server_machine_identifier() ? plex_service->server_token() : QString();

}

QString PlexSettingsPage::ServerTokenForUrl(const QUrl &url) const {

  for (const PlexService::Server &server : servers_) {
    if (server.url == url) {
      return server.owned ? QString() : server.access_token;
    }
  }

  const SharedPtr<PlexService> plex_service = service<PlexService>();
  return plex_service && plex_service->authenticated() && url == plex_service->server_url() ? plex_service->server_token() : QString();

}

void PlexSettingsPage::Save() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kEnabled, ui_->enable->isChecked());

  const QString machine_identifier = MachineIdentifierFromUi();
  if (!machine_identifier.isEmpty()) {
    // A server from the server list, only save it when it changed and leave the URL empty, the service then selects a reachable connection for it.
    if (machine_identifier != s.value(kServerMachineIdentifier).toString()) {
      s.setValue(kServerMachineIdentifier, machine_identifier);
      s.setValue(kServerName, ui_->server_url->currentText());
      s.setValue(kServerToken, ServerTokenForMachineIdentifier(machine_identifier).toUtf8().toBase64());
      s.remove(kServerUrl);
    }
  }
  else {
    // A manually entered URL.
    const QUrl server_url = ServerUrlFromUi();
    const QVariant server_url_value = ServerUrlValue(server_url, ui_->server_url->currentText().trimmed());
    if (server_url_value.toString() != s.value(kServerUrl).toString() || s.contains(kServerMachineIdentifier)) {
      s.setValue(kServerUrl, server_url_value);
      s.remove(kServerName);
      s.remove(kServerMachineIdentifier);
      s.setValue(kServerToken, ServerTokenForUrl(server_url).toUtf8().toBase64());
    }
  }

  s.setValue(kVerifyCertificate, ui_->checkbox_verify_certificate->isChecked());
  s.setValue(kDownloadAlbumCovers, ui_->checkbox_download_album_covers->isChecked());
  s.endGroup();

}

void PlexSettingsPage::LoginClicked() {

  const SharedPtr<PlexService> plex_service = service<PlexService>();
  if (!plex_service) return;

  login_pending_ = true;
  plex_service->Authenticate();
  ui_->button_login->setEnabled(false);

}

void PlexSettingsPage::LogoutClicked() {

  login_pending_ = false;
  if (const SharedPtr<PlexService> plex_service = service<PlexService>()) {
    plex_service->Deauthenticate();
  }
  ui_->button_login->setEnabled(service_running());
  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedOut);

}

void PlexSettingsPage::LoginSuccess() {

  login_pending_ = false;
  ui_->button_login->setEnabled(service_running());
  if (!isVisible()) return;
  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedIn);

}

void PlexSettingsPage::LoginFailure(const QString &failure_reason) {

  login_pending_ = false;
  ui_->button_login->setEnabled(service_running());
  if (!isVisible()) return;
  ShowError(tr("Authentication failed"), failure_reason);

}

void PlexSettingsPage::ServersFound(const PlexService::ServerList &servers) {

  servers_ = servers;

  // Keep the selected server, or the manually entered URL.
  const QString current_machine_identifier = MachineIdentifierFromUi();
  const QString current_text = ui_->server_url->currentText();
  const QUrl current_server_url = ui_->server_url->currentData(kServerUrlRole).toUrl();

  ui_->server_url->clear();
  for (const PlexService::Server &server : servers) {
    ui_->server_url->addItem(server.name);
    const int idx = ui_->server_url->count() - 1;
    ui_->server_url->setItemData(idx, server.machine_identifier, kMachineIdentifierRole);
    ui_->server_url->setItemData(idx, server.url, kServerUrlRole);
  }

  int idx = current_machine_identifier.isEmpty() ? -1 : ui_->server_url->findData(current_machine_identifier, kMachineIdentifierRole);
  if (idx == -1 && !current_machine_identifier.isEmpty()) {
    // The selected server was not found, keep it selected instead of silently switching to another server when saving.
    ui_->server_url->addItem(current_text);
    idx = ui_->server_url->count() - 1;
    ui_->server_url->setItemData(idx, current_machine_identifier, kMachineIdentifierRole);
    ui_->server_url->setItemData(idx, current_server_url, kServerUrlRole);
  }
  if (idx != -1) {
    ui_->server_url->setCurrentIndex(idx);
  }
  else if (!current_text.isEmpty()) {
    ui_->server_url->setCurrentText(current_text);
  }
  else if (ui_->server_url->count() > 0) {
    ui_->server_url->setCurrentIndex(0);
  }

}

void PlexSettingsPage::RefreshServersClicked() {

  const SharedPtr<PlexService> plex_service = service<PlexService>();
  if (!plex_service) return;

  if (!plex_service->authenticated()) {
    QMessageBox::critical(this, tr("Not authenticated"), tr("Log in with Plex first."));
    return;
  }

  plex_service->GetServers();

}

void PlexSettingsPage::TestClicked() {

  const SharedPtr<PlexService> plex_service = service<PlexService>();
  if (!plex_service) return;

  if (!plex_service->authenticated()) {
    QMessageBox::critical(this, tr("Not authenticated"), tr("Log in with Plex first."));
    return;
  }

  QUrl server_url = ServerUrlFromUi();

  if (!server_url.isValid() || server_url.scheme().isEmpty() || server_url.host().isEmpty()) {
    QMessageBox::critical(this, tr("Configuration incorrect"), tr("Server URL is invalid."));
    return;
  }

  const QString machine_identifier = MachineIdentifierFromUi();
  const QString server_token = machine_identifier.isEmpty() ? ServerTokenForUrl(server_url) : ServerTokenForMachineIdentifier(machine_identifier);
  test_pending_ = true;
  plex_service->SendPingWithSettings(server_url, server_token.isEmpty() ? plex_service->token() : server_token, ui_->checkbox_verify_certificate->isChecked());
  ui_->button_test->setEnabled(false);

}

bool PlexSettingsPage::eventFilter(QObject *object, QEvent *event) {

  if (object == dialog() && event->type() == QEvent::Enter) {
    UpdateButtons();
  }

  return SettingsPage::eventFilter(object, event);

}

void PlexSettingsPage::TestSuccess() {

  test_pending_ = false;
  ui_->button_test->setEnabled(service_running());
  if (!isVisible()) return;

  QMessageBox::information(this, tr("Test successful!"), tr("Test successful!"));

}

void PlexSettingsPage::TestFailure(const QString &failure_reason) {

  test_pending_ = false;
  ui_->button_test->setEnabled(service_running());
  if (!isVisible()) return;

  QMessageBox messagebox(QMessageBox::Warning, tr("Test failed!"), failure_reason, QMessageBox::Ok, this);
  messagebox.setTextFormat(Qt::RichText);
  messagebox.exec();

}
