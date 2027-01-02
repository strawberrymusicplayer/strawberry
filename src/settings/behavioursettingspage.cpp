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

#include <algorithm>
#include <utility>

#include <QVariant>
#include <QString>
#include <QStringList>
#include <QRegularExpression>
#include <QDir>
#include <QLocale>
#include <QCheckBox>
#include <QRadioButton>
#include <QSpinBox>
#include <QComboBox>
#include <QGroupBox>

#include "constants/behavioursettings.h"
#include "core/iconloader.h"
#include "core/translations.h"
#include "settings.h"
#include "settings/settingspage.h"
#include "credentialsmanager/credentialsmanager.h"
#include "behavioursettingspage.h"
#include "ui_behavioursettingspage.h"

using namespace Qt::Literals::StringLiterals;
using namespace BehaviourSettings;

class SettingsDialog;

#ifdef HAVE_TRANSLATIONS
namespace {
bool LocaleAwareCompare(const QString &a, const QString &b) {
  return a.localeAwareCompare(b) < 0;
}
}  // namespace
#endif

BehaviourSettingsPage::BehaviourSettingsPage(SettingsDialog *dialog, QWidget *parent)
    : SettingsPage(dialog, parent),
      ui_(new Ui_BehaviourSettingsPage),
      credentials_backend_(CredentialsManager::BackendType::Auto),
      credentials_auto_backend_(CredentialsManager::BackendType::Auto),
      credentials_backend_index_(0) {

  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load(u"strawberry"_s, true, 0, 32));

  QObject::connect(ui_->checkbox_showtrayicon, &QCheckBox::toggled, this, &BehaviourSettingsPage::ShowTrayIconToggled);

  ui_->combobox_credentials_backend->addItem(CredentialsManager::BackendDisplayName(CredentialsManager::BackendType::Auto), static_cast<int>(CredentialsManager::BackendType::Auto));
  const QList<CredentialsManager::BackendType> credentials_backends = CredentialsManager::SupportedBackends();
  for (const CredentialsManager::BackendType credentials_backend : credentials_backends) {
    ui_->combobox_credentials_backend->addItem(CredentialsManager::BackendDisplayName(credentials_backend), static_cast<int>(credentials_backend));
  }
  QObject::connect(ui_->combobox_credentials_backend, &QComboBox::currentIndexChanged, this, &BehaviourSettingsPage::CredentialsBackendChanged);

#ifdef Q_OS_MACOS
  ui_->checkbox_showtrayicon->hide();
  ui_->checkbox_trayicon_progress->hide();
  ui_->groupbox_startup->hide();
#endif

#if !defined(HAVE_DBUS) || defined(Q_OS_MACOS)
  ui_->checkbox_taskbar_progress->hide();
  ui_->checkbox_inhibit_sleep->hide();
#endif

#ifdef HAVE_TRANSLATIONS
  // Populate the language combo box.  We do this by looking at all the compiled in translations.
  QDir dir1(u":/i18n"_s);
  QDir dir2(QStringLiteral(TRANSLATIONS_DIR));
  QStringList codes = dir1.entryList(QStringList() << u"*.qm"_s);
  if (dir2.exists()) {
    codes << dir2.entryList(QStringList() << u"*.qm"_s);
  }
  static const QRegularExpression lang_re(u"^strawberry_(.*).qm$"_s);
  for (const QString &filename : std::as_const(codes)) {

    QRegularExpressionMatch re_match = lang_re.match(filename);

    // The regex captures the "ru" from "strawberry_ru.qm"
    if (!re_match.hasMatch()) continue;

    QString code = re_match.captured(1);
    QString lookup_code = QString(code).replace("@latin"_L1, "_Latn"_L1).replace("_CN"_L1, "_Hans_CN"_L1).replace("_TW"_L1, "_Hant_TW"_L1);

    QString language_name = QLocale::languageToString(QLocale(lookup_code).language());
    QString native_name = QLocale(lookup_code).nativeLanguageName();
    if (!native_name.isEmpty()) {
      language_name = native_name;
    }
    QString name = u"%1 (%2)"_s.arg(language_name, code);

    language_map_[name] = code;
  }

  // Sort the names and show them in the UI
  QStringList names = language_map_.keys();
  std::stable_sort(names.begin(), names.end(), LocaleAwareCompare);
  ui_->combobox_language->addItems(names);
#else
  ui_->groupbox_language->setEnabled(false);
  ui_->groupbox_language->setVisible(false);
#endif

  ui_->combobox_menuplaymode->setItemData(0, static_cast<int>(PlayBehaviour::Never));
  ui_->combobox_menuplaymode->setItemData(1, static_cast<int>(PlayBehaviour::IfStopped));
  ui_->combobox_menuplaymode->setItemData(2, static_cast<int>(PlayBehaviour::Always));

  ui_->combobox_previousmode->setItemData(0, static_cast<int>(PreviousBehaviour::DontRestart));
  ui_->combobox_previousmode->setItemData(1, static_cast<int>(PreviousBehaviour::Restart));

  ui_->combobox_doubleclickaddmode->setItemData(0, static_cast<int>(AddBehaviour::Append));
  ui_->combobox_doubleclickaddmode->setItemData(1, static_cast<int>(AddBehaviour::Load));
  ui_->combobox_doubleclickaddmode->setItemData(2, static_cast<int>(AddBehaviour::OpenInNew));
  ui_->combobox_doubleclickaddmode->setItemData(3, static_cast<int>(AddBehaviour::Enqueue));

  ui_->combobox_doubleclickplaymode->setItemData(0, static_cast<int>(PlayBehaviour::Never));
  ui_->combobox_doubleclickplaymode->setItemData(1, static_cast<int>(PlayBehaviour::IfStopped));
  ui_->combobox_doubleclickplaymode->setItemData(2, static_cast<int>(PlayBehaviour::Always));

  ui_->combobox_doubleclickplaylistaddmode->setItemData(0, static_cast<int>(PlaylistAddBehaviour::Play));
  ui_->combobox_doubleclickplaylistaddmode->setItemData(1, static_cast<int>(PlaylistAddBehaviour::Enqueue));

}

BehaviourSettingsPage::~BehaviourSettingsPage() {
  delete ui_;
}

void BehaviourSettingsPage::Load() {

  Settings s;
  s.beginGroup(kSettingsGroup);

#ifdef Q_OS_MACOS
  ui_->checkbox_keeprunning->setEnabled(true);
  ui_->checkbox_keeprunning->setChecked(s.value(kKeepRunning, kDefaultKeepRunning).toBool());
#else
  ui_->checkbox_showtrayicon->setChecked(s.value(kShowTrayIcon, kDefaultShowTrayIcon).toBool());
  ui_->checkbox_keeprunning->setEnabled(ui_->checkbox_showtrayicon->isChecked());
  ui_->checkbox_keeprunning->setChecked(s.value(kKeepRunning, kDefaultKeepRunning).toBool());
  ui_->checkbox_trayicon_progress->setEnabled(ui_->checkbox_showtrayicon->isChecked());
  ui_->checkbox_trayicon_progress->setChecked(s.value(kTrayIconProgress, kDefaultTrayIconProgress).toBool());
  ui_->radiobutton_hide->setEnabled(ui_->checkbox_showtrayicon->isChecked());
#endif

#if defined(HAVE_DBUS) && !defined(Q_OS_MACOS)
  ui_->checkbox_taskbar_progress->setChecked(s.value(kTaskbarProgress, kDefaultTaskbarProgress).toBool());
  ui_->checkbox_inhibit_sleep->setChecked(s.value(kInhibitSleep, kDefaultInhibitSleep).toBool());
#endif

  ui_->checkbox_resumeplayback->setChecked(s.value(kResumePlayback, kDefaultResumePlayback).toBool());
  ui_->checkbox_playingwidget->setChecked(s.value(kPlayingWidget, kDefaultPlayingWidget).toBool());

#ifndef Q_OS_MACOS
  const StartupBehaviour startup_behaviour = static_cast<StartupBehaviour>(s.value(kStartupBehaviour, static_cast<int>(kDefaultStartupBehaviour)).toInt());
  switch (startup_behaviour) {
    case StartupBehaviour::Show:
      ui_->radiobutton_show->setChecked(true);
      break;
    case StartupBehaviour::ShowMaximized:
      ui_->radiobutton_show_maximized->setChecked(true);
      break;
    case StartupBehaviour::ShowMinimized:
      ui_->radiobutton_show_minimized->setChecked(true);
      break;
    case StartupBehaviour::Hide:
      if (ui_->checkbox_showtrayicon->isChecked()) {
        ui_->radiobutton_hide->setChecked(true);
        break;
      }
      ;
      [[fallthrough]];
    case StartupBehaviour::Remember:
      ui_->radiobutton_remember->setChecked(true);
      break;
  }
#endif

  // The same translation is shown as the one used when starting, since the saved language can be without a region, like "de", which older versions saved.
  QStringList available_languages = language_map_.values();
  available_languages.sort();
  const QString language = Translations::FindLanguage(QStringList() << s.value(kLanguage).toString(), available_languages);
  const QString name = language_map_.key(language);
  if (name.isEmpty()) {
    ui_->combobox_language->setCurrentIndex(0);
  }
  else {
    ui_->combobox_language->setCurrentIndex(ui_->combobox_language->findText(name));
  }

  ui_->combobox_menuplaymode->setCurrentIndex(ui_->combobox_menuplaymode->findData(s.value(kMenuPlayMode, static_cast<int>(kDefaultMenuPlayMode)).toInt()));

  ui_->combobox_previousmode->setCurrentIndex(ui_->combobox_previousmode->findData(s.value(kMenuPreviousMode, static_cast<int>(kDefaultMenuPreviousMode)).toInt()));

  ui_->combobox_doubleclickaddmode->setCurrentIndex(ui_->combobox_doubleclickaddmode->findData(s.value(kDoubleClickAddMode, static_cast<int>(kDefaultDoubleClickAddMode)).toInt()));

  ui_->combobox_doubleclickplaymode->setCurrentIndex(ui_->combobox_doubleclickplaymode->findData(s.value(kDoubleClickPlayMode, static_cast<int>(kDefaultDoubleClickPlayMode)).toInt()));

  ui_->combobox_doubleclickplaylistaddmode->setCurrentIndex(ui_->combobox_doubleclickplaylistaddmode->findData(s.value(kDoubleClickPlaylistAddMode, static_cast<int>(kDefaultDoubleClickPlaylistAddMode)).toInt()));

  ui_->spinbox_seekstepsec->setValue(s.value(kSeekStepSec, kDefaultSeekStepSec).toInt());

  ui_->spinbox_volumeincrement->setValue(s.value(kVolumeIncrement, kDefaultVolumeIncrement).toInt());

  s.endGroup();

  s.beginGroup(CredentialsManager::kSettingsGroup);
  credentials_backend_ = CredentialsManager::BackendFromString(s.value(CredentialsManager::kBackend, CredentialsManager::BackendToString(CredentialsManager::BackendType::Auto)).toString());
  credentials_auto_backend_ = CredentialsManager::BackendFromString(s.value(CredentialsManager::kAutoBackend, CredentialsManager::BackendToString(CredentialsManager::BackendType::Auto)).toString());
  s.endGroup();
  // A selected backend which is not supported in this build is shown as its own item, so selecting Auto is a change, the item of a previous load is removed.
  const QList<CredentialsManager::BackendType> supported_credentials_backends = CredentialsManager::SupportedBackends();
  for (int i = ui_->combobox_credentials_backend->count() - 1; i >= 0; --i) {
    const CredentialsManager::BackendType credentials_backend = static_cast<CredentialsManager::BackendType>(ui_->combobox_credentials_backend->itemData(i).toInt());
    if (credentials_backend != CredentialsManager::BackendType::Auto && !supported_credentials_backends.contains(credentials_backend)) {
      ui_->combobox_credentials_backend->removeItem(i);
    }
  }
  if (ui_->combobox_credentials_backend->findData(static_cast<int>(credentials_backend_)) == -1) {
    ui_->combobox_credentials_backend->addItem(tr("%1 (not supported)").arg(CredentialsManager::BackendDisplayName(credentials_backend_)), static_cast<int>(credentials_backend_));
  }
  credentials_backend_index_ = ui_->combobox_credentials_backend->findData(static_cast<int>(credentials_backend_));
  ui_->combobox_credentials_backend->setCurrentIndex(credentials_backend_index_);
  CredentialsBackendChanged();

  Init(ui_->layout_behavioursettingspage->parentWidget());

  if (!Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

}

void BehaviourSettingsPage::Save() {

  Settings s;
  s.beginGroup(kSettingsGroup);

  s.setValue(kShowTrayIcon, ui_->checkbox_showtrayicon->isChecked());
  s.setValue(kKeepRunning, ui_->checkbox_keeprunning->isChecked());
  s.setValue(kTrayIconProgress, ui_->checkbox_trayicon_progress->isChecked());
#if defined(HAVE_DBUS) && !defined(Q_OS_MACOS)
  s.setValue(kTaskbarProgress, ui_->checkbox_taskbar_progress->isChecked());
  s.setValue(kInhibitSleep, ui_->checkbox_inhibit_sleep->isChecked());
#endif
  s.setValue(kResumePlayback, ui_->checkbox_resumeplayback->isChecked());
  s.setValue(kPlayingWidget, ui_->checkbox_playingwidget->isChecked());

  StartupBehaviour startup_behaviour = StartupBehaviour::Remember;
  if (ui_->radiobutton_remember->isChecked()) startup_behaviour = StartupBehaviour::Remember;
  if (ui_->radiobutton_show->isChecked()) startup_behaviour = StartupBehaviour::Show;
  if (ui_->radiobutton_hide->isChecked()) startup_behaviour = StartupBehaviour::Hide;
  if (ui_->radiobutton_show_maximized->isChecked()) startup_behaviour = StartupBehaviour::ShowMaximized;
  if (ui_->radiobutton_show_minimized->isChecked()) startup_behaviour = StartupBehaviour::ShowMinimized;
  s.setValue(kStartupBehaviour, static_cast<int>(startup_behaviour));

  s.setValue(kLanguage, language_map_.value(ui_->combobox_language->currentText()));

  const PlayBehaviour menu_playmode = static_cast<PlayBehaviour>(ui_->combobox_menuplaymode->currentData().toInt());

  const PreviousBehaviour menu_previousmode = static_cast<PreviousBehaviour>(ui_->combobox_previousmode->currentData().toInt());
  const AddBehaviour doubleclick_addmode = static_cast<AddBehaviour>(ui_->combobox_doubleclickaddmode->currentData().toInt());

  const PlayBehaviour doubleclick_playmode = static_cast<PlayBehaviour>(ui_->combobox_doubleclickplaymode->currentData().toInt());

  const PlaylistAddBehaviour doubleclick_playlist_addmode = static_cast<PlaylistAddBehaviour>(ui_->combobox_doubleclickplaylistaddmode->currentData().toInt());

  s.setValue(kMenuPlayMode, static_cast<int>(menu_playmode));
  s.setValue(kMenuPreviousMode, static_cast<int>(menu_previousmode));
  s.setValue(kDoubleClickAddMode, static_cast<int>(doubleclick_addmode));
  s.setValue(kDoubleClickPlayMode, static_cast<int>(doubleclick_playmode));
  s.setValue(kDoubleClickPlaylistAddMode, static_cast<int>(doubleclick_playlist_addmode));

  s.setValue(kSeekStepSec, ui_->spinbox_seekstepsec->value());

  s.setValue(kVolumeIncrement, ui_->spinbox_volumeincrement->value());

  s.endGroup();

  if (ui_->combobox_credentials_backend->currentIndex() != credentials_backend_index_) {
    CredentialsManager::SaveBackend(static_cast<CredentialsManager::BackendType>(ui_->combobox_credentials_backend->currentData().toInt()));
    // The dialog can stay open after applying the settings.
    s.beginGroup(CredentialsManager::kSettingsGroup);
    credentials_backend_ = CredentialsManager::BackendFromString(s.value(CredentialsManager::kBackend).toString());
    credentials_auto_backend_ = CredentialsManager::BackendFromString(s.value(CredentialsManager::kAutoBackend).toString());
    s.endGroup();
    credentials_backend_index_ = ui_->combobox_credentials_backend->currentIndex();
    CredentialsBackendChanged();
  }

}

void BehaviourSettingsPage::CredentialsBackendChanged() {

  const CredentialsManager::BackendType credentials_backend = static_cast<CredentialsManager::BackendType>(ui_->combobox_credentials_backend->currentData().toInt());

  // The backend which stores the passwords with the saved settings and with the selected backend, Auto when it's not known.
  // When Auto is selected, the remembered backend is used, see CredentialsManager::SaveBackend().
  const CredentialsManager::BackendType stored_backend = credentials_backend_ != CredentialsManager::BackendType::Auto ? credentials_backend_ : credentials_auto_backend_;
  const CredentialsManager::BackendType new_stored_backend = credentials_backend == CredentialsManager::BackendType::Auto ? credentials_auto_backend_ : credentials_backend;
  const bool backend_changed = ui_->combobox_credentials_backend->currentIndex() != credentials_backend_index_;

  QStringList info;
  if (credentials_backend == CredentialsManager::BackendType::Auto) {
    if (new_stored_backend != CredentialsManager::BackendType::Auto) {
      info << tr("%1 is used first, since it stores the passwords.").arg(CredentialsManager::BackendDisplayName(new_stored_backend));
    }
    else {
      info << tr("A backend is detected automatically, the settings file is only used when no system keyring is available.");
    }
  }
  else if (credentials_backend == CredentialsManager::BackendType::Settings) {
    info << tr("Passwords are stored obfuscated, but not encrypted in the settings file.");
  }
  else if (!CredentialsManager::SupportedBackends().contains(credentials_backend)) {
    info << tr("%1 is not supported, a backend is detected automatically instead.").arg(CredentialsManager::BackendDisplayName(credentials_backend));
  }

  // Passwords in the settings file are moved to the secure backend in Auto mode, but only when the secure backend has no password for the service, so not when a remembered backend can still have older passwords.
  if (backend_changed && stored_backend == CredentialsManager::BackendType::Settings && credentials_backend == CredentialsManager::BackendType::Auto && new_stored_backend == CredentialsManager::BackendType::Auto) {
    info << tr("Passwords are moved from the settings file to the detected backend when it has no password for the service, otherwise they need to be entered again.");
  }
  else if (backend_changed && new_stored_backend != stored_backend) {
    info << tr("Passwords are not moved to the other backend, they need to be entered again.");
  }

  ui_->label_credentials_backend_info->setText(info.join(u' '));

}

void BehaviourSettingsPage::ShowTrayIconToggled(const bool on) {

  ui_->radiobutton_hide->setEnabled(on);
  if (!on && ui_->radiobutton_hide->isChecked()) ui_->radiobutton_remember->setChecked(true);
  ui_->checkbox_keeprunning->setEnabled(on);
  ui_->checkbox_trayicon_progress->setEnabled(on);

}
