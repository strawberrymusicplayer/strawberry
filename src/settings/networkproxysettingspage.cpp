/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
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

#include <QVariant>
#include <QNetworkProxy>
#include <QComboBox>
#include <QGroupBox>
#include <QLineEdit>
#include <QRadioButton>
#include <QSpinBox>

#include "settings.h"
#include "core/iconloader.h"
#include "network/networkproxyfactory.h"
#include "networkproxysettingspage.h"
#include "settings/settingspage.h"
#include "constants/networkproxysettings.h"
#include "ui_networkproxysettingspage.h"

using namespace Qt::Literals::StringLiterals;
using namespace NetworkProxySettings;

class SettingsDialog;

NetworkProxySettingsPage::NetworkProxySettingsPage(SettingsDialog *dialog, QWidget *parent)
    : SettingsPage(dialog, parent),
      ui_(new Ui_NetworkProxySettingsPage) {

  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load(u"applications-internet"_s, true, 0, 32));

}

NetworkProxySettingsPage::~NetworkProxySettingsPage() { delete ui_; }

// Port 0 is not a valid port, but it was saved by previous versions when no port was set, so the default port is shown instead, and saved the next time.
void NetworkProxySettingsPage::Load() {

  Settings s;
  s.beginGroup(kSettingsGroup);

  const Mode mode = static_cast<Mode>(s.value(kMode, static_cast<int>(kDefaultMode)).toInt());
  switch (mode) {
    case Mode::Manual:
      ui_->proxy_manual->setChecked(true);
      break;
    case Mode::Direct:
      ui_->proxy_direct->setChecked(true);
      break;
    case Mode::System:
      ui_->proxy_system->setChecked(true);
      break;
  }

  ui_->proxy_type->setCurrentIndex(s.value(kType, kDefaultType).toInt() == QNetworkProxy::HttpProxy ? 0 : 1);
  ui_->proxy_hostname->setText(s.value(kHostname).toString());
  const int port = s.value(kPort).toInt();
  ui_->proxy_port->setValue(port > 0 ? port : static_cast<int>(kDefaultPort));
  ui_->proxy_auth->setChecked(s.value(kUseAuthentication, kDefaultUseAuthentication).toBool());
  ui_->proxy_username->setText(s.value(kUsername).toString());
  ui_->proxy_password->setText(s.value(kPassword).toString());
  ui_->proxy_engine->setChecked(s.value(kEngine, kDefaultEngine).toBool());

  s.endGroup();

  Init(ui_->layout_networkproxysettingspage->parentWidget());

  if (port <= 0 || !Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

}

void NetworkProxySettingsPage::Save() {

  Settings s;

  Mode mode = Mode::System;
  if (ui_->proxy_direct->isChecked()) mode = Mode::Direct;
  else if (ui_->proxy_system->isChecked()) mode = Mode::System;
  else if (ui_->proxy_manual->isChecked()) mode = Mode::Manual;

  s.beginGroup(NetworkProxySettings::kSettingsGroup);
  s.setValue(kMode, static_cast<int>(mode));
  s.setValue(kType, ui_->proxy_type->currentIndex() == 0 ? QNetworkProxy::HttpProxy : QNetworkProxy::Socks5Proxy);
  s.setValue(kHostname, ui_->proxy_hostname->text());
  s.setValue(kPort, ui_->proxy_port->value());
  s.setValue(kUseAuthentication, ui_->proxy_auth->isChecked());
  s.setValue(kUsername, ui_->proxy_username->text());
  s.setValue(kPassword, ui_->proxy_password->text());
  s.setValue(kEngine, ui_->proxy_engine->isChecked());
  s.endGroup();

  NetworkProxyFactory::Instance()->ReloadSettings();

}
