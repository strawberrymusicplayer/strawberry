/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QWidget>
#include <QList>
#include <QStringList>
#include <QAction>
#include <QHeaderView>
#include <QMessageBox>
#include <QProcess>
#include <QTreeWidget>
#include <QKeySequence>
#include <QShortcut>
#include <QSettings>
#include <QCheckBox>
#include <QGroupBox>
#include <QPushButton>
#include <QRadioButton>
#include <QLabel>

#include "core/iconloader.h"
#include "core/logging.h"
#include "core/settings.h"
#include "constants/globalshortcutssettings.h"
#include "globalshortcuts/globalshortcutgrabber.h"
#include "globalshortcuts/globalshortcutsmanager.h"
#include "settingspage.h"
#include "settingsdialog.h"
#include "globalshortcutssettingspage.h"
#include "ui_globalshortcutssettingspage.h"

using namespace Qt::Literals::StringLiterals;

using namespace GlobalShortcutsSettings;

GlobalShortcutsSettingsPage::GlobalShortcutsSettingsPage(SettingsDialog *dialog, GlobalShortcutsManager *global_shortcuts_manager, QWidget *parent)
    : SettingsPage(dialog, parent),
      ui_(new Ui_GlobalShortcutsSettingsPage),
      global_shortcuts_manager_(global_shortcuts_manager),
      initialized_(false),
      grabber_(new GlobalShortcutGrabber()) {

  ui_->setupUi(this);
  ui_->shortcut_options->setEnabled(false);
  ui_->list->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
  setWindowIcon(IconLoader::Load(u"keyboard"_s, true, 0, 32));

  QObject::connect(ui_->list, &QTreeWidget::currentItemChanged, this, &GlobalShortcutsSettingsPage::ItemClicked);
  QObject::connect(ui_->radio_none, &QRadioButton::clicked, this, &GlobalShortcutsSettingsPage::NoneClicked);
  QObject::connect(ui_->radio_default, &QRadioButton::clicked, this, &GlobalShortcutsSettingsPage::DefaultClicked);
  QObject::connect(ui_->radio_custom, &QRadioButton::clicked, this, &GlobalShortcutsSettingsPage::ChangeClicked);
  QObject::connect(ui_->button_change, &QPushButton::clicked, this, &GlobalShortcutsSettingsPage::ChangeClicked);

#ifdef HAVE_KGLOBALACCEL_GLOBALSHORTCUTS
  QObject::connect(ui_->checkbox_kglobalaccel, &QCheckBox::toggled, this, &GlobalShortcutsSettingsPage::ShortcutOptionsChanged);
#else
  ui_->widget_kglobalaccel->hide();
#endif

#ifdef HAVE_X11_GLOBALSHORTCUTS
  QObject::connect(ui_->checkbox_x11, &QCheckBox::toggled, this, &GlobalShortcutsSettingsPage::ShortcutOptionsChanged);
#else
  ui_->widget_x11->hide();
#endif

#ifndef Q_OS_MACOS
  ui_->widget_macos_access->hide();
#endif

}

GlobalShortcutsSettingsPage::~GlobalShortcutsSettingsPage() { delete ui_; }

void GlobalShortcutsSettingsPage::Load() {

  Settings s;
  s.beginGroup(kSettingsGroup);

  if (!initialized_) {
    initialized_ = true;

    ui_->widget_warning->hide();

#ifdef Q_OS_MACOS
    QObject::connect(ui_->button_macos_preferences, &QPushButton::clicked, global_shortcuts_manager_, &GlobalShortcutsManager::ShowMacAccessibilityDialog);
#endif

#ifdef HAVE_KGLOBALACCEL_GLOBALSHORTCUTS
    if (GlobalShortcutsManager::IsKGlobalAccelAvailable()) {
      qLog(Debug) << "KGlobalAccel backend is available.";
      ui_->widget_kglobalaccel->show();
    }
    else {
      qLog(Debug) << "KGlobalAccel backend is unavailable.";
      ui_->widget_kglobalaccel->hide();
    }
#endif

#ifdef HAVE_X11_GLOBALSHORTCUTS
    if (GlobalShortcutsManager::IsX11Available()) {
      qLog(Debug) << "X11 backend is available.";
      ui_->widget_x11->show();
    }
    else {
      qLog(Debug) << "X11 backend is unavailable.";
      ui_->widget_x11->hide();
    }
#endif

    for (const GlobalShortcutsManager::Shortcut &i : global_shortcuts_manager_->shortcuts()) {
      Shortcut shortcut;
      shortcut.s = i;
      shortcut.key = i.action->shortcut();
      shortcut.item = new QTreeWidgetItem(ui_->list, QStringList() << i.action->text() << i.action->shortcut().toString(QKeySequence::NativeText));
      shortcut.item->setData(0, Qt::UserRole, i.id);
      shortcuts_[i.id] = shortcut;
    }

    ui_->list->sortItems(0, Qt::AscendingOrder);
    ItemClicked(ui_->list->topLevelItem(0));
  }

  const QStringList shortcut_ids = shortcuts_.keys();
  for (const QString &id : shortcut_ids) {
    ResetShortcut(id);
  }
  // The shortcuts changed before the dialog was cancelled are restored.
  UpdateShortcutOptions();

#ifdef HAVE_KGLOBALACCEL_GLOBALSHORTCUTS
  if (ui_->widget_kglobalaccel->isVisibleTo(this)) {
    ui_->checkbox_kglobalaccel->setChecked(s.value(kUseKGlobalAccel, kDefaultUseKGlobalAccel).toBool());
  }
#endif

#ifdef HAVE_X11_GLOBALSHORTCUTS
  if (ui_->widget_x11->isVisibleTo(this)) {
    ui_->checkbox_x11->setChecked(s.value(kUseX11, kDefaultUseX11).toBool());
  }
#endif

#if defined(HAVE_KGLOBALACCEL_GLOBALSHORTCUTS) || defined(HAVE_X11_GLOBALSHORTCUTS)
  ShortcutOptionsChanged();
#endif

#ifdef Q_OS_MACOS
  ui_->widget_macos_access->setVisible(!GlobalShortcutsManager::IsMacAccessibilityEnabled());
#endif  // Q_OS_MACOS

  s.endGroup();

  Init(ui_->layout_globalshortcutssettingspage->parentWidget());

  if (!Settings().childGroups().contains(QLatin1String(kSettingsGroup))) set_changed();

}

void GlobalShortcutsSettingsPage::Save() {

  Settings s;
  s.beginGroup(kSettingsGroup);

  const QList<Shortcut> shortcuts = shortcuts_.values();
  // KGlobalAccel can also have stopped since the settings were loaded, then the shortcuts are registered with the other backends.
  const bool use_kglobalaccel = UseKGlobalAccel();
  QStringList edited_ids;
  for (const Shortcut &shortcut : shortcuts) {
    // A shortcut not changed here keeps its key with KGlobalAccel, also when the key is not shown because a shortcut changed here has the same key, then only that key is released from it, its other keys in the KDE settings are kept.
    // Otherwise the key is removed from the shortcut when a shortcut changed here has the same key with the rule of the other backends, so two shortcuts don't have the same key, also when it was not shown with the rule of KGlobalAccel.
    QKeySequence key = shortcut.edited ? shortcut.key : shortcut.s.action->shortcut();
    if (!shortcut.edited && !use_kglobalaccel && KeyOfEditedShortcut(shortcut.s.id, key, false)) {
      key = QKeySequence();
    }
    shortcut.s.action->setShortcut(key);
    shortcut.s.shortcut->setKeys(GlobalShortcutsManager::ApplicationKeySequences(key));
    s.setValue(shortcut.s.id, key.toString());
    if (shortcut.edited) edited_ids << shortcut.s.id;
  }

  // The shortcuts changed here are set, also when the key is the same as the registered key, like when None is clicked for a shortcut without a key, but a key was set in the KDE settings since.
  global_shortcuts_manager_->MarkShortcutsChanged(edited_ids);

#ifdef HAVE_KGLOBALACCEL_GLOBALSHORTCUTS
  s.setValue(kUseKGlobalAccel, ui_->checkbox_kglobalaccel->isChecked());
#endif

#ifdef HAVE_X11_GLOBALSHORTCUTS
  s.setValue(kUseX11, ui_->checkbox_x11->isChecked());
#endif

  s.endGroup();

  global_shortcuts_manager_->ReloadSettings();

  // Registering the shortcuts can change them, like to the shortcuts changed in the KDE settings, so the shortcuts are shown as they are now, otherwise saving again would set the shortcuts shown before.
  for (const Shortcut &shortcut : shortcuts) {
    ResetShortcut(shortcut.s.id);
  }
  UpdateShortcutOptions();

}

void GlobalShortcutsSettingsPage::ShortcutOptionsChanged() {

  bool configure_shortcuts = (ui_->widget_kglobalaccel->isVisibleTo(this) && ui_->checkbox_kglobalaccel->isChecked()) ||
                             (ui_->widget_x11->isVisibleTo(this) && ui_->checkbox_x11->isChecked());

  ui_->list->setEnabled(configure_shortcuts);
  ui_->shortcut_options->setEnabled(configure_shortcuts);

  if (ui_->widget_x11->isVisibleTo(this) && ui_->checkbox_x11->isChecked()) {
    ui_->widget_warning->show();
    X11Warning();
  }
  else {
    ui_->widget_warning->hide();
  }

  // Which keys are the same depends on the backend.
  // A key not shown for the selected shortcut can be shown again, so its options are updated too.
  UpdateUneditedShortcuts();
  UpdateShortcutOptions();

}

bool GlobalShortcutsSettingsPage::UseKGlobalAccel() const {

#ifdef HAVE_KGLOBALACCEL_GLOBALSHORTCUTS
  return ui_->widget_kglobalaccel->isVisibleTo(this) && ui_->checkbox_kglobalaccel->isChecked() && GlobalShortcutsManager::IsKGlobalAccelAvailable();
#else
  return false;
#endif

}

bool GlobalShortcutsSettingsPage::KeysConflict(const QKeySequence &key_sequence1, const QKeySequence &key_sequence2, const bool use_kglobalaccel) {

  // KGlobalAccel takes a key sequence which is a part of another key sequence as the same shortcut, the other backends only use the first key of a key sequence.
  return use_kglobalaccel ? GlobalShortcutsManager::KeySequencesConflict(key_sequence1, key_sequence2) : GlobalShortcutsManager::FirstKeysConflict(key_sequence1, key_sequence2);

}

bool GlobalShortcutsSettingsPage::KeyOfEditedShortcut(const QString &id, const QKeySequence &key, const bool use_kglobalaccel) const {

  for (const Shortcut &shortcut : shortcuts_) {
    if (shortcut.s.id != id && shortcut.edited && KeysConflict(shortcut.key, key, use_kglobalaccel)) return true;
  }

  return false;

}

void GlobalShortcutsSettingsPage::EditShortcut(const QString &id, const QKeySequence &key) {

  SetShortcut(id, key);
  shortcuts_[id].edited = true;

}

void GlobalShortcutsSettingsPage::ResetShortcut(const QString &id) {

  SetShortcut(id, shortcuts_.value(id).s.action->shortcut());
  shortcuts_[id].edited = false;

}

void GlobalShortcutsSettingsPage::SetShortcut(const QString &id, const QKeySequence &key) {

  Shortcut shortcut = shortcuts_.value(id);

  shortcut.key = key;
  shortcut.item->setText(1, key.toString(QKeySequence::NativeText));

  shortcuts_[id] = shortcut;

}

void GlobalShortcutsSettingsPage::ItemClicked(QTreeWidgetItem *item) {

  if (!item) return;
  current_id_ = item->data(0, Qt::UserRole).toString();

  // Enable options
  ui_->shortcut_options->setEnabled(true);
  ui_->shortcut_options->setTitle(tr("Shortcut for %1").arg(shortcuts_.value(current_id_).s.action->text()));

  UpdateShortcutOptions();

}

void GlobalShortcutsSettingsPage::UpdateShortcutOptions() {

  const Shortcut shortcut = shortcuts_.value(current_id_);

  if (shortcut.key == shortcut.s.default_key) {
    ui_->radio_default->setChecked(true);
  }
  else if (shortcut.key.isEmpty()) {
    ui_->radio_none->setChecked(true);
  }
  else {
    ui_->radio_custom->setChecked(true);
  }

}

void GlobalShortcutsSettingsPage::NoneClicked() {

  EditShortcut(current_id_, QKeySequence());
  UpdateUneditedShortcuts();
  set_changed();

}

void GlobalShortcutsSettingsPage::DefaultClicked() {

  const QKeySequence default_key = shortcuts_.value(current_id_).s.default_key;
  RemoveKeyFromEditedShortcuts(default_key);
  EditShortcut(current_id_, default_key);
  UpdateUneditedShortcuts();
  set_changed();

}

void GlobalShortcutsSettingsPage::ChangeClicked() {

  global_shortcuts_manager_->Unregister();
  QKeySequence key = grabber_->GetKey(shortcuts_.value(current_id_).s.action->text());
  global_shortcuts_manager_->Register();

  // Registering the shortcuts again can change them, like to the shortcuts changed in the KDE settings, so the shortcuts not changed here are shown as they are now.
  UpdateUneditedShortcuts();

  if (!key.isEmpty()) {
    RemoveKeyFromEditedShortcuts(key);

    ui_->radio_custom->setChecked(true);
    EditShortcut(current_id_, key);

    set_changed();
  }

  // The keys are compared with the key from the key grabber.
  UpdateUneditedShortcuts();

  if (key.isEmpty()) {
    // The custom radio button is checked when it's clicked, the shortcut isn't changed.
    UpdateShortcutOptions();
  }

}

void GlobalShortcutsSettingsPage::X11Warning() {

  ui_->label_warn_text->setText(tr("Using X11 shortcuts is not recommended and can cause keyboard to become unresponsive! Shortcuts on should usually be used through MPRIS2 / KGlobalAccel."));
  ui_->widget_warning->show();

}

void GlobalShortcutsSettingsPage::UpdateUneditedShortcuts() {

  // The shortcuts not changed here are shown with the keys they have, this also shows the keys not shown below the last time again.
  const QStringList shortcut_ids = shortcuts_.keys();
  for (const QString &id : shortcut_ids) {
    if (!shortcuts_.value(id).edited) {
      ResetShortcut(id);
    }
  }

  // A key set in the KDE settings can be the same as a key changed here which isn't saved yet, or a part of it, or the other way around, the key changed here is kept, like when it's taken from another shortcut with the key grabber, otherwise KGlobalAccel would not set it.
  // The key is only not shown, it's not taken as changed here, so it's shown again when the shortcut changed here gets another key, and when saving, only this key is released from the shortcut.
  const bool use_kglobalaccel = UseKGlobalAccel();
  for (const QString &id : shortcut_ids) {
    const QKeySequence key_from_kde = shortcuts_.value(id).key;
    if (shortcuts_.value(id).edited || key_from_kde.isEmpty()) continue;
    if (KeyOfEditedShortcut(id, key_from_kde, use_kglobalaccel)) {
      SetShortcut(id, QKeySequence());
    }
  }

}

void GlobalShortcutsSettingsPage::RemoveKeyFromEditedShortcuts(const QKeySequence &key) {

  if (key.isEmpty()) return;

  // The key is removed from the other shortcuts changed here, also a key sequence which the backend takes as the same shortcut, like one which starts with the key.
  // A shortcut not changed here is not changed, the key is only not shown for it, see UpdateUneditedShortcuts(), so when saving, only this key is released from it, its other keys in the KDE settings are kept.
  const bool use_kglobalaccel = UseKGlobalAccel();
  const QStringList shortcut_ids = shortcuts_.keys();
  for (const QString &id : shortcut_ids) {
    if (id != current_id_ && shortcuts_.value(id).edited && KeysConflict(shortcuts_.value(id).key, key, use_kglobalaccel)) {
      EditShortcut(id, QKeySequence());
    }
  }

}
