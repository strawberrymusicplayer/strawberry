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

#include <algorithm>
#include <functional>
#include <utility>

#include <QApplication>
#include <QWidget>
#include <QString>
#include <QStringList>
#include <QAction>
#include <QShortcut>
#include <QKeySequence>
#include <QKeyCombination>

#include "core/logging.h"
#include "settings/settings.h"

#include "globalshortcutsmanager.h"
#include "globalshortcutsbackend.h"

#ifdef HAVE_KGLOBALACCEL_GLOBALSHORTCUTS
#  include "globalshortcutsbackend-kglobalaccel.h"
#endif

#ifdef HAVE_X11_GLOBALSHORTCUTS
#  include "globalshortcutsbackend-x11.h"
#endif

#ifdef Q_OS_WIN32
#  include "globalshortcutsbackend-win.h"
#endif

#ifdef Q_OS_MACOS
#  include "globalshortcutsbackend-macos.h"
#endif

#include "constants/globalshortcutssettings.h"

using namespace Qt::Literals::StringLiterals;

GlobalShortcutsManager::GlobalShortcutsManager(QWidget *parent) : QWidget(parent) {

  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);

  // Create actions
  AddShortcut(s, u"play"_s, tr("Play"), std::bind(&GlobalShortcutsManager::Play, this));
  AddShortcut(s, u"pause"_s, tr("Pause"), std::bind(&GlobalShortcutsManager::Pause, this));
  AddShortcut(s, u"play_pause"_s, tr("Play/Pause"), std::bind(&GlobalShortcutsManager::PlayPause, this), QKeySequence(Qt::Key_MediaPlay));
  AddShortcut(s, u"stop"_s, tr("Stop"), std::bind(&GlobalShortcutsManager::Stop, this), QKeySequence(Qt::Key_MediaStop));
  AddShortcut(s, u"stop_after"_s, tr("Stop playing after current track"), std::bind(&GlobalShortcutsManager::StopAfter, this));
  AddShortcut(s, u"next_track"_s, tr("Next track"), std::bind(&GlobalShortcutsManager::Next, this), QKeySequence(Qt::Key_MediaNext));
  AddShortcut(s, u"prev_track"_s, tr("Previous track"), std::bind(&GlobalShortcutsManager::Previous, this), QKeySequence(Qt::Key_MediaPrevious));
  AddShortcut(s, u"restart_or_prev_track"_s, tr("Restart or previous track"), std::bind(&GlobalShortcutsManager::RestartOrPrevious, this));
  AddShortcut(s, u"inc_volume"_s, tr("Increase volume"), std::bind(&GlobalShortcutsManager::IncVolume, this));
  AddShortcut(s, u"dec_volume"_s, tr("Decrease volume"), std::bind(&GlobalShortcutsManager::DecVolume, this));
  AddShortcut(s, u"mute"_s, tr("Mute"), std::bind(&GlobalShortcutsManager::Mute, this));
  AddShortcut(s, u"seek_forward"_s, tr("Seek forward"), std::bind(&GlobalShortcutsManager::SeekForward, this));
  AddShortcut(s, u"seek_backward"_s, tr("Seek backward"), std::bind(&GlobalShortcutsManager::SeekBackward, this));
  AddShortcut(s, u"show_hide"_s, tr("Show/Hide"), std::bind(&GlobalShortcutsManager::ShowHide, this));
  AddShortcut(s, u"show_osd"_s, tr("Show OSD"), std::bind(&GlobalShortcutsManager::ShowOSD, this));
  AddShortcut(s, u"toggle_pretty_osd"_s, tr("Toggle Pretty OSD"), std::bind(&GlobalShortcutsManager::TogglePrettyOSD, this));  // Toggling possible only for pretty OSD
  AddShortcut(s, u"shuffle_mode"_s, tr("Change shuffle mode"), std::bind(&GlobalShortcutsManager::CycleShuffleMode, this));
  AddShortcut(s, u"repeat_mode"_s, tr("Change repeat mode"), std::bind(&GlobalShortcutsManager::CycleRepeatMode, this));
  AddShortcut(s, u"toggle_scrobbling"_s, tr("Enable/disable scrobbling"), std::bind(&GlobalShortcutsManager::ToggleScrobbling, this));
  AddShortcut(s, u"love"_s, tr("Love"), std::bind(&GlobalShortcutsManager::Love, this));

  s.endGroup();

  // The shortcuts changed in the settings which KGlobalAccel didn't set before the restart, and the shortcuts whose key was not released from the other shortcuts yet, are also taken as changed.
  LoadKGlobalAccelPendingShortcutIds();

  // Create backends - these do the actual shortcut registration

#ifdef HAVE_KGLOBALACCEL_GLOBALSHORTCUTS
  backends_ << new GlobalShortcutsBackendKGlobalAccel(this, this);
#endif

#ifdef Q_OS_MACOS
  backends_ << new GlobalShortcutsBackendMacOS(this, this);
#endif

#ifdef Q_OS_WIN32
  backends_ << new GlobalShortcutsBackendWin(this, this);
#endif

#ifdef HAVE_X11_GLOBALSHORTCUTS
  backends_ << new GlobalShortcutsBackendX11(this, this);
#endif

  ReloadSettings();

}

void GlobalShortcutsManager::ReloadSettings() {

  backends_enabled_.clear();

#ifdef Q_OS_MACOS
  backends_enabled_ << GlobalShortcutsBackend::Type::macOS;
#endif

#ifdef Q_OS_WIN32
  backends_enabled_ << GlobalShortcutsBackend::Type::Win;
#endif

  {
    Settings s;
    s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
#ifdef HAVE_KGLOBALACCEL_GLOBALSHORTCUTS
    if (s.value(GlobalShortcutsSettings::kUseKGlobalAccel, GlobalShortcutsSettings::kDefaultUseKGlobalAccel).toBool()) {
      backends_enabled_ << GlobalShortcutsBackend::Type::KGlobalAccel;
    }
#endif
#ifdef HAVE_X11_GLOBALSHORTCUTS
    if (s.value(GlobalShortcutsSettings::kUseX11, GlobalShortcutsSettings::kDefaultUseX11).toBool()) {
      backends_enabled_ << GlobalShortcutsBackend::Type::X11;
    }
#endif
    s.endGroup();
  }

  Unregister();
  Register();

}

void GlobalShortcutsManager::AddShortcut(Settings &s, const QString &id, const QString &name, std::function<void()> signal, const QKeySequence &default_key) {  // clazy:exclude=function-args-by-ref

  Shortcut shortcut = AddShortcut(s, id, name, default_key);
  QObject::connect(shortcut.action, &QAction::triggered, this, signal);

}

GlobalShortcutsManager::Shortcut GlobalShortcutsManager::AddShortcut(Settings &s, const QString &id, const QString &name, const QKeySequence &default_key) {

  Shortcut shortcut;
  shortcut.action = new QAction(name, this);
  // Shortcuts saved before the play/pause key was normalized are normalized when they are loaded, so the settings find the key when it's used for another action.
  const QKeySequence key_sequence = NormalizeKeySequence(QKeySequence::fromString(s.value(id, default_key.toString()).toString()));
  shortcut.action->setShortcut(key_sequence);
  shortcut.id = id;
  shortcut.default_key = default_key;

  // Create application wide QShortcut to hide keyevents mapped to global shortcuts from widgets.
  shortcut.shortcut = new QShortcut(this);
  shortcut.shortcut->setKeys(ApplicationKeySequences(key_sequence));
  shortcut.shortcut->setContext(Qt::ApplicationShortcut);

  shortcuts_[id] = shortcut;

  return shortcut;

}

namespace {

// KGlobalAccel takes Backtab as Shift+Tab.
QKeyCombination KGlobalAccelKey(const QKeyCombination key_combination) {

  if (key_combination.key() == Qt::Key_Backtab) {
    return QKeyCombination(key_combination.keyboardModifiers() | Qt::ShiftModifier, Qt::Key_Tab);
  }

  return key_combination;

}

}  // namespace

// Returns whether KGlobalAccel takes the key sequences as the same, it takes Backtab as Shift+Tab, like KeySequencesConflict().
bool GlobalShortcutsManager::KeySequencesEqual(const QKeySequence &key_sequence1, const QKeySequence &key_sequence2) {

  if (key_sequence1.count() != key_sequence2.count()) return false;

  for (int i = 0; i < key_sequence1.count(); ++i) {
    if (KGlobalAccelKey(key_sequence1[static_cast<uint>(i)]) != KGlobalAccelKey(key_sequence2[static_cast<uint>(i)])) return false;
  }

  return true;

}

// Returns whether KGlobalAccel takes the key sequences as the same shortcut, like the KDE settings, which don't set a key sequence which another action has, or which is a part of a key sequence of another action, or the other way around, like Ctrl+K and Ctrl+K, Ctrl+C.
// KGlobalAccel also takes Backtab as Shift+Tab, Qt triggers both when Shift+Tab is pressed.
bool GlobalShortcutsManager::KeySequencesConflict(const QKeySequence &key_sequence1, const QKeySequence &key_sequence2) {

  const QKeySequence &shorter = key_sequence1.count() <= key_sequence2.count() ? key_sequence1 : key_sequence2;
  const QKeySequence &longer = key_sequence1.count() <= key_sequence2.count() ? key_sequence2 : key_sequence1;
  if (shorter.isEmpty()) return false;

  for (int start = 0; start + shorter.count() <= longer.count(); ++start) {
    bool match = true;
    for (int i = 0; i < shorter.count(); ++i) {
      if (KGlobalAccelKey(shorter[static_cast<uint>(i)]) != KGlobalAccelKey(longer[static_cast<uint>(start + i)])) {
        match = false;
        break;
      }
    }
    if (match) return true;
  }

  return false;

}

// Returns whether the key sequences start with the same key, the other backends only use the first key of a key sequence.
// Shift+Backtab is taken as Shift+Tab, Qt triggers a shortcut with Shift+Tab for it.
bool GlobalShortcutsManager::FirstKeysConflict(const QKeySequence &key_sequence1, const QKeySequence &key_sequence2) {

  if (key_sequence1.isEmpty() || key_sequence2.isEmpty()) return false;

  // Qt also tries Shift+Tab for Shift+Backtab when no shortcut has it, so a shortcut with Shift+Backtab takes the key from a shortcut with Shift+Tab, Backtab without Shift is not tried as Shift+Tab.
  const auto qt_key = [](const QKeyCombination key_combination) {
    if (key_combination.key() == Qt::Key_Backtab && key_combination.keyboardModifiers().testFlag(Qt::ShiftModifier)) {
      return QKeyCombination(key_combination.keyboardModifiers(), Qt::Key_Tab);
    }
    return key_combination;
  };

  return qt_key(key_sequence1[0]) == qt_key(key_sequence2[0]);

}

// Qt reports the play/pause media key as Key_MediaTogglePlayPause on Windows, it's replaced with Key_MediaPlay, the key of the default Play/Pause shortcut, so the same key is always the same key sequence.
QKeySequence GlobalShortcutsManager::NormalizeKeySequence(const QKeySequence &key_sequence) {

  QList<QKeyCombination> key_combinations;
  key_combinations.reserve(key_sequence.count());
  for (int i = 0; i < key_sequence.count(); ++i) {
    const QKeyCombination key_combination = key_sequence[static_cast<uint>(i)];
    if (key_combination.key() == Qt::Key_MediaTogglePlayPause) {
      key_combinations << QKeyCombination(key_combination.keyboardModifiers(), Qt::Key_MediaPlay);
    }
    else {
      key_combinations << key_combination;
    }
  }

  switch (key_combinations.count()) {
    case 1:
      return QKeySequence(key_combinations[0]);
    case 2:
      return QKeySequence(key_combinations[0], key_combinations[1]);
    case 3:
      return QKeySequence(key_combinations[0], key_combinations[1], key_combinations[2]);
    case 4:
      return QKeySequence(key_combinations[0], key_combinations[1], key_combinations[2], key_combinations[3]);
    default:
      return key_sequence;
  }

}

// Returns the key sequences for the application wide shortcut of a normalized key sequence, with Key_MediaPlay it's also Key_MediaTogglePlayPause, so the play/pause key is caught in Strawberry windows on Windows.
QList<QKeySequence> GlobalShortcutsManager::ApplicationKeySequences(const QKeySequence &key_sequence) {

  QList<QKeySequence> key_sequences = QList<QKeySequence>() << key_sequence;

  if (key_sequence.count() == 1 && key_sequence[0].key() == Qt::Key_MediaPlay) {
    key_sequences << QKeySequence(QKeyCombination(key_sequence[0].keyboardModifiers(), Qt::Key_MediaTogglePlayPause));
  }

  return key_sequences;

}

#ifdef HAVE_KGLOBALACCEL_GLOBALSHORTCUTS

bool GlobalShortcutsManager::IsKGlobalAccelAvailable() {

  return GlobalShortcutsBackendKGlobalAccel::IsKGlobalAccelAvailable();

}

#endif

#ifdef HAVE_X11_GLOBALSHORTCUTS

bool GlobalShortcutsManager::IsX11Available() {

  return GlobalShortcutsBackendX11::IsX11Available();

}

#endif

bool GlobalShortcutsManager::Register() {

  bool registered = false;
  bool kglobalaccel_registered = false;
  for (GlobalShortcutsBackend *backend : std::as_const(backends_)) {
    if (backend->IsAvailable() && backends_enabled_.contains(backend->type())) {
      // The other backends don't release a key from another shortcut, see RemoveKeysOfChangedShortcuts().
      if (backend->type() != GlobalShortcutsBackend::Type::KGlobalAccel) {
        RemoveKeysOfChangedShortcuts();
      }
      // Use the first backend that registers successfully; fall back to the next one if it fails.
      if (backend->Register()) {
        registered = true;
        kglobalaccel_registered = backend->type() == GlobalShortcutsBackend::Type::KGlobalAccel;
        break;
      }
    }
  }

  // Without KGlobalAccel, also when no backend registered the shortcuts, the application shortcuts don't have the same key either.
  if (!kglobalaccel_registered) {
    RemoveKeysOfChangedShortcuts();
    changed_shortcut_ids_.clear();
    pending_release_keys_.clear();
  }
  else {
    // The shortcuts changed in the settings which KGlobalAccel didn't set yet, like when another shortcut still has the key, and the shortcuts whose key was not released from the other shortcuts yet, are still taken as changed, otherwise both shortcuts would have the key when KGlobalAccel is not used the next time.
    LoadKGlobalAccelPendingShortcutIds();
  }

  if (!registered) {
    qLog(Warning) << "No global shortcuts enabled.";
  }

  return registered;

}

// Loads the IDs of the shortcuts changed in the settings which KGlobalAccel didn't set yet, and of the shortcuts KGlobalAccel set, but whose key was not released from the other shortcuts yet, they're taken as changed when KGlobalAccel is not used.
void GlobalShortcutsManager::LoadKGlobalAccelPendingShortcutIds() {

  changed_shortcut_ids_.clear();
  pending_release_keys_.clear();

  // The KGlobalAccel backend saves the IDs of the shortcuts changed in the settings until they're set in KGlobalAccel.
  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  const QStringList ids = s.value(GlobalShortcutsSettings::kKGlobalAccelChanged).toStringList();

  // It also saves the keys of the shortcuts set in KGlobalAccel which were not released from the other shortcuts yet, the other shortcuts can still have the key, they're only taken as changed when the shortcut still has the key.
  // That's checked when the keys are removed from the other shortcuts, see RemoveKeysOfChangedShortcuts(), the shortcut can have another key now, and get the key from KGlobalAccel again before.
  s.beginGroup(GlobalShortcutsSettings::kKGlobalAccelPendingReleasesGroup);
  const QStringList pending_release_ids = s.childKeys();
  for (const QString &id : pending_release_ids) {
    if (ids.contains(id) || !shortcuts_.contains(id)) continue;
    const QKeySequence key_sequence = NormalizeKeySequence(QKeySequence::fromString(s.value(id).toString()));
    if (key_sequence.isEmpty()) continue;
    changed_shortcut_ids_ << id;
    pending_release_keys_.insert(id, key_sequence);
  }
  s.endGroup();

  const QStringList change_order = s.value(GlobalShortcutsSettings::kChangeOrder).toStringList();

  s.endGroup();

  for (const QString &id : ids) {
    if (shortcuts_.contains(id) && !changed_shortcut_ids_.contains(id)) changed_shortcut_ids_ << id;
  }

  // The last changed keeps the key when another changed shortcut has it too, see RemoveKeysOfChangedShortcuts(), so they're in the order they were changed in the settings.
  // The shortcuts changed before the order was saved are first, the shortcuts KGlobalAccel already set are before the shortcuts it didn't set yet then.
  std::stable_sort(changed_shortcut_ids_.begin(), changed_shortcut_ids_.end(), [&change_order](const QString &id1, const QString &id2) { return change_order.indexOf(id1) < change_order.indexOf(id2); });

}

void GlobalShortcutsManager::RemoveKeysOfChangedShortcuts() {

  // With KGlobalAccel, a shortcut not changed in the settings keeps its key when a shortcut changed there gets it, KGlobalAccel releases only that key from it, so its other keys in the KDE settings are kept.
  // When KGlobalAccel is not used after all, like when it stopped while the settings were saved, the key is removed from the shortcut not changed, like the settings do without KGlobalAccel, otherwise both shortcuts would have it.
  if (changed_shortcut_ids_.isEmpty()) return;

  // When two changed shortcuts have the key, like when KGlobalAccel didn't release it from a shortcut set before yet, the last changed keeps it, so the last changed are done first, and the key is only kept for the shortcuts changed later.
  // A shortcut whose key was not released from the other shortcuts yet is only taken as changed while it still has the key, it can have got another key from KGlobalAccel since, which another shortcut can have in the settings, then it's like a shortcut not changed.
  const auto is_changed = [this](const QString &id) {
    const QAction *action = shortcuts_.value(id).action;
    return action && (!pending_release_keys_.contains(id) || KeySequencesEqual(action->shortcut(), pending_release_keys_.value(id)));
  };

  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  for (qsizetype i = changed_shortcut_ids_.count() - 1; i >= 0; --i) {
    const QString &changed_id = changed_shortcut_ids_[i];
    if (!is_changed(changed_id)) continue;
    const QKeySequence key_sequence = shortcuts_.value(changed_id).action->shortcut();
    if (key_sequence.isEmpty()) continue;
    for (const Shortcut &shortcut : std::as_const(shortcuts_)) {
      if (shortcut.id == changed_id || (changed_shortcut_ids_.indexOf(shortcut.id) > i && is_changed(shortcut.id)) || !shortcut.action || !FirstKeysConflict(shortcut.action->shortcut(), key_sequence)) continue;
      qLog(Info) << "Removing key" << shortcut.action->shortcut() << "from shortcut" << shortcut.id << ", it was set for shortcut" << changed_id;
      shortcut.action->setShortcut(QKeySequence());
      shortcut.shortcut->setKeys(QList<QKeySequence>());
      s.setValue(shortcut.id, QString());
    }
  }
  s.endGroup();

}

void GlobalShortcutsManager::Unregister() {

  for (GlobalShortcutsBackend *backend : std::as_const(backends_)) {
    if (backend->is_active()) {
      backend->Unregister();
    }
  }

}

// The shortcuts were changed in the settings, also when the key is the same as before, so they're set, instead of loaded from the system.
void GlobalShortcutsManager::MarkShortcutsChanged(const QStringList &ids) {

  // The shortcuts changed last are last, they keep the key when another changed shortcut has it too.
  for (const QString &id : ids) {
    changed_shortcut_ids_.removeAll(id);
    changed_shortcut_ids_ << id;
    pending_release_keys_.remove(id);
  }

  // The order is also saved, so it's kept when the IDs are loaded from the settings again, see LoadKGlobalAccelPendingShortcutIds().
  if (!ids.isEmpty()) {
    Settings s;
    s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
    QStringList change_order = s.value(GlobalShortcutsSettings::kChangeOrder).toStringList();
    for (const QString &id : ids) {
      change_order.removeAll(id);
      change_order << id;
    }
    s.setValue(GlobalShortcutsSettings::kChangeOrder, change_order);
    s.endGroup();
  }

  for (GlobalShortcutsBackend *backend : std::as_const(backends_)) {
    backend->MarkShortcutsChanged(ids);
  }

}

#ifdef Q_OS_MACOS

bool GlobalShortcutsManager::IsMacAccessibilityEnabled() {

  return GlobalShortcutsBackendMacOS::IsAccessibilityEnabled();

}

#endif

void GlobalShortcutsManager::ShowMacAccessibilityDialog() {

#ifdef Q_OS_MACOS
  GlobalShortcutsBackendMacOS::ShowAccessibilityDialog();
#endif

}
