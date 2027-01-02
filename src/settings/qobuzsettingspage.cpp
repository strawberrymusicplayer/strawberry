/*
 * Strawberry Music Player
 * Copyright 2019-2027, Jonas Kvinge <jonas@jkvinge.net>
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
#include <QByteArray>
#include <QString>
#include <QMessageBox>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QEvent>

#include "settings.h"
#include "settingsdialog.h"
#include "qobuzsettingspage.h"
#include "ui_qobuzsettingspage.h"
#include "core/iconloader.h"
#include "widgets/loginstatewidget.h"
#include "qobuz/qobuzservice.h"
#include "qobuz/qobuzapicredentialfetcher.h"
#include "constants/qobuzsettings.h"

using namespace Qt::Literals::StringLiterals;
using namespace QobuzSettings;

QobuzSettingsPage::QobuzSettingsPage(SettingsDialog *dialog, const SharedPtr<StreamingServices> streaming_services, const SharedPtr<NetworkAccessManager> network, QWidget *parent)
    : StreamingSettingsPage(dialog, streaming_services, Song::Source::Qobuz, parent),
      ui_(new Ui::QobuzSettingsPage),
      network_(network),
      api_credential_fetcher_(nullptr) {

  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load(u"qobuz"_s, true, 0, 32));

  QObject::connect(ui_->button_login, &QPushButton::clicked, this, &QobuzSettingsPage::LoginClicked);
  QObject::connect(ui_->login_state, &LoginStateWidget::LogoutClicked, this, &QobuzSettingsPage::LogoutClicked);
  QObject::connect(ui_->button_fetch_api_credentials, &QPushButton::clicked, this, &QobuzSettingsPage::FetchApiCredentialsClicked);

  if (dialog) dialog->installEventFilter(this);

  ui_->format->addItem(u"MP3 320"_s, 5);
  ui_->format->addItem(u"FLAC Lossless"_s, 6);
  ui_->format->addItem(u"FLAC Hi-Res <= 96kHz"_s, 7);
  ui_->format->addItem(u"FLAC Hi-Res > 96kHz"_s, 27);

  InitStreamingService(QList<QWidget*>() << ui_->button_login << ui_->login_state);

}

QobuzSettingsPage::~QobuzSettingsPage() { delete ui_; }

void QobuzSettingsPage::ConnectService(StreamingService *service) {

  QObject::connect(service, &StreamingService::LoginFailure, this, &QobuzSettingsPage::LoginFailure);
  QObject::connect(service, &StreamingService::LoginSuccess, this, &QobuzSettingsPage::LoginSuccess);

}

void QobuzSettingsPage::ServiceChanged() {

  UpdateLoginState();

}

void QobuzSettingsPage::UpdateLoginState() {

  const SharedPtr<QobuzService> qobuz_service = service<QobuzService>();
  ui_->login_state->SetLoggedIn(qobuz_service && qobuz_service->authenticated() ? LoginStateWidget::State::LoggedIn : LoginStateWidget::State::LoggedOut);

}

void QobuzSettingsPage::showEvent(QShowEvent *e) {

  UpdateLoginState();
  SettingsPage::showEvent(e);

}

void QobuzSettingsPage::Load() {

  Settings s;
  if (!s.contains(kSettingsGroup)) set_changed();

  s.beginGroup(kSettingsGroup);
  ui_->enable->setChecked(s.value(kEnabled, kDefaultEnabled).toBool());
  ui_->app_id->setText(s.value(kAppId).toString());
  ui_->app_secret->setText(s.value(kAppSecret).toString());
  ui_->private_key->setText(s.value(kPrivateKey).toString());

  ComboBoxLoadFromSettings(s, ui_->format, QLatin1String(kFormat), kDefaultFormat);
  ui_->searchdelay->setValue(s.value(kSearchDelay, kDefaultSearchDelay).toInt());
  ui_->artistssearchlimit->setValue(s.value(kArtistsSearchLimit, kDefaultArtistsSearchLimit).toInt());
  ui_->albumssearchlimit->setValue(s.value(kAlbumsSearchLimit, kDefaultAlbumsSearchLimit).toInt());
  ui_->songssearchlimit->setValue(s.value(kSongsSearchLimit, kDefaultSongsSearchLimit).toInt());
  ui_->checkbox_download_album_covers->setChecked(s.value(kDownloadAlbumCovers, kDefaultDownloadAlbumCovers).toBool());
  ui_->checkbox_remove_remastered->setChecked(s.value(kRemoveRemastered, kDefaultRemoveRemastered).toBool());
  ui_->checkbox_show_search_album_quality->setChecked(s.value(kShowSearchAlbumQuality, kDefaultShowSearchAlbumQuality).toBool());
  ui_->checkbox_show_search_album_edition->setChecked(s.value(kShowSearchAlbumEdition, kDefaultShowSearchAlbumEdition).toBool());

  s.endGroup();

  const SharedPtr<QobuzService> qobuz_service = service<QobuzService>();
  if (qobuz_service && qobuz_service->authenticated()) ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedIn);

  Init(ui_->layout_qobuzsettingspage->parentWidget());

  if (!Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

}

void QobuzSettingsPage::Save() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kEnabled, ui_->enable->isChecked());
  s.setValue(kAppId, ui_->app_id->text());
  s.setValue(kAppSecret, ui_->app_secret->text());
  s.setValue(kPrivateKey, ui_->private_key->text());

  s.setValue(kFormat, ui_->format->itemData(ui_->format->currentIndex()));
  s.setValue(kSearchDelay, ui_->searchdelay->value());
  s.setValue(kArtistsSearchLimit, ui_->artistssearchlimit->value());
  s.setValue(kAlbumsSearchLimit, ui_->albumssearchlimit->value());
  s.setValue(kSongsSearchLimit, ui_->songssearchlimit->value());
  s.setValue(kDownloadAlbumCovers, ui_->checkbox_download_album_covers->isChecked());
  s.setValue(kRemoveRemastered, ui_->checkbox_remove_remastered->isChecked());
  s.setValue(kShowSearchAlbumQuality, ui_->checkbox_show_search_album_quality->isChecked());
  s.setValue(kShowSearchAlbumEdition, ui_->checkbox_show_search_album_edition->isChecked());
  s.endGroup();

}

// The API credentials shown are saved and loaded into the service first, since the session is saved by the login even if the dialog is cancelled, and can only be used with the API credentials it was granted for.
void QobuzSettingsPage::LoginClicked() {

  if (ui_->app_id->text().isEmpty()) {
    QMessageBox::critical(this, tr("Configuration incomplete"), tr("Missing app id. Please fetch API credentials first."));
    return;
  }
  if (ui_->app_secret->text().isEmpty()) {
    QMessageBox::critical(this, tr("Configuration incomplete"), tr("Missing app secret. Please fetch API credentials first."));
    return;
  }
  if (ui_->private_key->text().isEmpty()) {
    QMessageBox::critical(this, tr("Configuration incomplete"), tr("Missing private key. Please fetch API credentials first."));
    return;
  }

  const SharedPtr<QobuzService> qobuz_service = service<QobuzService>();
  if (!qobuz_service) return;

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kAppId, ui_->app_id->text());
  s.setValue(kAppSecret, ui_->app_secret->text());
  s.setValue(kPrivateKey, ui_->private_key->text());
  s.endGroup();
  qobuz_service->ReloadSettings();

  ui_->button_login->setEnabled(false);
  qobuz_service->Authenticate();

}

bool QobuzSettingsPage::eventFilter(QObject *object, QEvent *event) {

  if (object == dialog() && event->type() == QEvent::Enter) {
    ui_->button_login->setEnabled(service_running());
  }

  return SettingsPage::eventFilter(object, event);

}

void QobuzSettingsPage::LogoutClicked() {

  if (const SharedPtr<QobuzService> qobuz_service = service<QobuzService>()) {
    qobuz_service->ClearSession();
  }
  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedOut);
  ui_->button_login->setEnabled(service_running());

}

void QobuzSettingsPage::LoginSuccess() {

  if (!isVisible()) return;
  ui_->login_state->SetLoggedIn(LoginStateWidget::State::LoggedIn);
  ui_->button_login->setEnabled(service_running());

}

void QobuzSettingsPage::LoginFailure(const QString &failure_reason) {

  if (!isVisible()) return;
  QMessageBox::warning(this, tr("Authentication failed"), failure_reason);
  ui_->button_login->setEnabled(service_running());

}

void QobuzSettingsPage::FetchApiCredentialsClicked() {

  ui_->button_fetch_api_credentials->setEnabled(false);
  ui_->button_fetch_api_credentials->setText(tr("Fetching..."));

  if (!api_credential_fetcher_) {
    api_credential_fetcher_ = new QobuzApiCredentialFetcher(network_, this);
    QObject::connect(api_credential_fetcher_, &QobuzApiCredentialFetcher::ApiCredentialsFetched, this, &QobuzSettingsPage::ApiCredentialsFetched);
    QObject::connect(api_credential_fetcher_, &QobuzApiCredentialFetcher::ApiCredentialsFetchError, this, &QobuzSettingsPage::ApiCredentialsFetchError);
  }

  api_credential_fetcher_->FetchApiCredentials();

}

void QobuzSettingsPage::ApiCredentialsFetched(const QString &app_id, const QString &app_secret, const QString &login_app_id, const QString &private_key) {

  Q_UNUSED(login_app_id)

  ui_->app_id->setText(app_id);
  ui_->app_secret->setText(app_secret);
  ui_->private_key->setText(private_key);

  ui_->button_fetch_api_credentials->setEnabled(true);
  ui_->button_fetch_api_credentials->setText(tr("Fetch API Credentials"));

  if (exiting() || !window()->isVisible()) return;

  QMessageBox::information(this, tr("API credentials fetched"), tr("API credentials have been successfully fetched. Click Login to authenticate via your browser."));

}

void QobuzSettingsPage::ApiCredentialsFetchError(const QString &error) {

  ui_->button_fetch_api_credentials->setEnabled(true);
  ui_->button_fetch_api_credentials->setText(tr("Fetch API Credentials"));

  if (exiting() || !window()->isVisible()) return;

  QMessageBox::warning(this, tr("Credential fetch failed"), error);

}
