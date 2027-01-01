/*
 * Strawberry Music Player
 * Copyright 2020-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>
#include <utility>

#include <QCoreApplication>
#include <QList>
#include <QString>
#include <QStringList>
#include <QAction>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusError>
#include <QDBusArgument>
#include <QDBusMetaType>
#include <QDBusReply>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QKeySequence>
#include <QKeyCombination>
#include <QShortcut>

#include "core/logging.h"
#include "settings/settings.h"
#include "constants/globalshortcutssettings.h"

#include "globalshortcutsbackend-kglobalaccel.h"

#include "kglobalaccel.h"
#include "kglobalaccelcomponent.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char kKGlobalAccelService[] = "org.kde.kglobalaccel";
constexpr char kKGlobalAccelPath[] = "/kglobalaccel";
// The flags of setShortcut() from KGlobalAccel::SetShortcutFlag.
constexpr uint kSetShortcutFlagSetPresent = 0x2;
constexpr uint kSetShortcutFlagNoAutoloading = 0x4;

// A key sequence like KGlobalAccel sends it with shortcutKeys() and setShortcutKeys(), an array of the 4 keys in a structure, the keys not used are 0.
// shortcut() and setShortcut() only send the first key of each key sequence, so a key sequence with more keys would be changed.
struct KGlobalAccelKeySequence {
  QList<int> keys;
};

QDBusArgument &operator<<(QDBusArgument &argument, const KGlobalAccelKeySequence &key_sequence) {

  argument.beginStructure();
  argument.beginArray(QMetaType::fromType<int>());
  for (int i = 0; i < 4; ++i) {
    argument << key_sequence.keys.value(i, 0);
  }
  argument.endArray();
  argument.endStructure();

  return argument;

}

const QDBusArgument &operator>>(const QDBusArgument &argument, KGlobalAccelKeySequence &key_sequence) {

  key_sequence.keys.clear();
  argument.beginStructure();
  argument.beginArray();
  while (!argument.atEnd()) {
    int key = 0;
    argument >> key;
    key_sequence.keys << key;
  }
  argument.endArray();
  argument.endStructure();

  return argument;

}

QKeySequence ToKeySequence(const KGlobalAccelKeySequence &key_sequence) {

  return QKeySequence(key_sequence.keys.value(0, 0), key_sequence.keys.value(1, 0), key_sequence.keys.value(2, 0), key_sequence.keys.value(3, 0));

}

KGlobalAccelKeySequence ToKGlobalAccelKeySequence(const QKeySequence &key_sequence) {

  KGlobalAccelKeySequence kglobalaccel_key_sequence;
  for (int i = 0; i < key_sequence.count(); ++i) {
    kglobalaccel_key_sequence.keys << key_sequence[i].toCombined();
  }

  return kglobalaccel_key_sequence;

}

}  // namespace

Q_DECLARE_METATYPE(KGlobalAccelKeySequence)

GlobalShortcutsBackendKGlobalAccel::GlobalShortcutsBackendKGlobalAccel(GlobalShortcutsManager *manager, QObject *parent)
    : GlobalShortcutsBackend(manager, GlobalShortcutsBackend::Type::KGlobalAccel, parent),
      interface_(nullptr),
      component_(nullptr),
      component_watcher_(nullptr),
      shortcut_keys_available_(true),
      reading_keys_failed_(false),
      not_replying_(false),
      set_shortcut_not_replying_(false) {

  qDBusRegisterMetaType<KGlobalAccelKeySequence>();
  qDBusRegisterMetaType<QList<KGlobalAccelKeySequence>>();

  // A shortcut changed in Strawberry before the shortcuts are first registered, like when KGlobalAccel is enabled later, or a shortcut which was not set, is also set in KGlobalAccel.
  // The shortcuts last registered are saved, so a shortcut changed while KGlobalAccel was disabled is also set when it's enabled after a restart.
  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  s.beginGroup(GlobalShortcutsSettings::kKGlobalAccelRegisteredGroup);
  for (const GlobalShortcutsManager::Shortcut &shortcut : manager_->shortcuts()) {
    if (!shortcut.action) continue;
    if (s.contains(shortcut.id)) {
      // Normalized like the shortcut of the action, otherwise the play/pause key would be taken as changed.
      registered_shortcuts_.insert(shortcut.id, GlobalShortcutsManager::NormalizeKeySequence(QKeySequence::fromString(s.value(shortcut.id).toString())));
      registered_ids_.insert(shortcut.id);
    }
    else {
      registered_shortcuts_.insert(shortcut.id, shortcut.action->shortcut());
    }
  }
  s.endGroup();
  // The shortcuts taken as changed are also saved, a shortcut changed in the settings while KGlobalAccel was disabled can have the key it was registered with, so it would not be taken as changed after a restart.
  const QStringList changed_shortcut_ids = s.value(GlobalShortcutsSettings::kKGlobalAccelChanged).toStringList();
  for (const QString &id : changed_shortcut_ids) {
    if (manager_->shortcuts().contains(id)) {
      changed_shortcut_ids_.insert(id);
    }
  }
  s.beginGroup(GlobalShortcutsSettings::kKGlobalAccelPendingReleasesGroup);
  const QStringList pending_release_ids = s.childKeys();
  for (const QString &id : pending_release_ids) {
    if (manager_->shortcuts().contains(id)) {
      pending_releases_.insert(id, GlobalShortcutsManager::NormalizeKeySequence(QKeySequence::fromString(s.value(id).toString())));
    }
  }
  s.endGroup();
  s.endGroup();

}

bool GlobalShortcutsBackendKGlobalAccel::IsKGlobalAccelAvailable() {

  QDBusConnectionInterface *session_bus_interface = QDBusConnection::sessionBus().interface();
  return session_bus_interface && session_bus_interface->isServiceRegistered(QLatin1String(kKGlobalAccelService));

}

bool GlobalShortcutsBackendKGlobalAccel::IsAvailable() const {

  return IsKGlobalAccelAvailable();

}

void GlobalShortcutsBackendKGlobalAccel::MarkShortcutsChanged(const QStringList &ids) {

  for (const QString &id : ids) {
    changed_shortcut_ids_.insert(id);
    newly_changed_shortcut_ids_.insert(id);
  }
  SaveChangedShortcutIds();

}

bool GlobalShortcutsBackendKGlobalAccel::IsMediaShortcut(const GlobalShortcutsManager::Shortcut &shortcut) const {

  // Only the shortcuts with their default media key, another shortcut which got a media key from the KDE settings still gets the keys changed in the KDE settings later.
  return shortcut.action->shortcut() == shortcut.default_key &&
         (shortcut.default_key == QKeySequence(Qt::Key_MediaPlay) ||
          shortcut.default_key == QKeySequence(Qt::Key_MediaStop) ||
          shortcut.default_key == QKeySequence(Qt::Key_MediaNext) ||
          shortcut.default_key == QKeySequence(Qt::Key_MediaPrevious));

}


bool GlobalShortcutsBackendKGlobalAccel::DoRegister() {

  qLog(Debug) << "Registering";

  if (!IsKGlobalAccelAvailable()) {
    qLog(Warning) << "KGlobalAccel is not registered";
    return false;
  }

  if (!interface_) {
    interface_ = new OrgKdeKGlobalAccelInterface(QLatin1String(kKGlobalAccelService), QLatin1String(kKGlobalAccelPath), QDBusConnection::sessionBus(), this);
  }

  const QMap<QString, GlobalShortcutsManager::Shortcut> shortcuts = manager_->shortcuts();

  shortcut_keys_available_ = true;
  reading_keys_failed_ = false;
  not_replying_ = false;
  set_shortcut_not_replying_ = false;
  release_failed_ids_.clear();
  deferred_releases_.clear();
  other_shortcut_keys_.clear();

  SupersedeChangedShortcuts(shortcuts);

  // A shortcut changed in Strawberry again replaces the key which was still released.
  bool pending_releases_changed = false;
  for (const GlobalShortcutsManager::Shortcut &shortcut : shortcuts) {
    if (ShortcutChanged(shortcut) && pending_releases_.remove(shortcut.id) > 0) {
      pending_releases_changed = true;
    }
  }
  if (pending_releases_changed) SavePendingReleases();

  // KGlobalAccel doesn't set a key which another action has, also when that action is inactive, so the keys of the shortcuts changed in Strawberry are released first, like when a key is moved to another action.
  for (const GlobalShortcutsManager::Shortcut &shortcut : shortcuts) {
    if (ShortcutChanged(shortcut)) {
      ReleaseShortcut(shortcut);
    }
  }

  // The key can also be another key of a shortcut not changed in Strawberry, which Strawberry doesn't show, it's released from that shortcut, the other keys are kept.
  for (const GlobalShortcutsManager::Shortcut &shortcut : shortcuts) {
    if (ShortcutChanged(shortcut) && !shortcut.action->shortcut().isEmpty() && !ReleaseKeyFromOtherShortcuts(shortcut, shortcut.action->shortcut(), shortcuts, true)) {
      release_failed_ids_.insert(shortcut.id);
    }
  }

  int registered_shortcuts = 0;
  for (const GlobalShortcutsManager::Shortcut &shortcut : shortcuts) {
    if (RegisterShortcut(shortcut)) ++registered_shortcuts;
  }
  deferred_releases_.clear();

  RetryPendingReleases(shortcuts);
  other_shortcut_keys_.clear();

  // KGlobalAccel can have stopped while the shortcuts were set, then the shortcuts are registered with the other backends, the shortcuts not set are set the next time KGlobalAccel is used.
  // When KGlobalAccel didn't reply before any shortcut was set, they're all inactive, the other backends are also used then.
  // Otherwise the shortcuts which were set are active, they're kept, so their keys are not taken without triggering the actions, the other shortcuts are set the next time.
  // A shortcut KGlobalAccel didn't reply for when setting it can also be active, it's kept too.
  if (!IsKGlobalAccelAvailable() || (not_replying_ && registered_shortcuts == 0 && !set_shortcut_not_replying_)) {
    qLog(Warning) << (not_replying_ ? "KGlobalAccel didn't reply while registering the shortcuts" : "KGlobalAccel stopped while registering the shortcuts");
    // The actions are added again when the shortcuts are registered the next time, otherwise they would be triggered twice.
    actions_.clear();
    return false;
  }

  GetComponent();

  return true;

}

void GlobalShortcutsBackendKGlobalAccel::GetComponent() {

  QDBusPendingReply<QDBusObjectPath> reply = interface_->getComponent(QCoreApplication::applicationName());
  component_watcher_ = new QDBusPendingCallWatcher(reply, this);
  QObject::connect(component_watcher_, &QDBusPendingCallWatcher::finished, this, &GlobalShortcutsBackendKGlobalAccel::RegisterFinished);

}

void GlobalShortcutsBackendKGlobalAccel::RegisterFinished(QDBusPendingCallWatcher *watcher) {

  QDBusReply<QDBusObjectPath> reply = watcher->reply();
  watcher->deleteLater();

  // The reply for an earlier registration is not used, the shortcuts were unregistered or registered again since.
  if (watcher != component_watcher_) return;
  component_watcher_ = nullptr;

  if (!reply.isValid()) {
    if (reply.error().name() != u"org.kde.kglobalaccel.NoSuchComponent"_s) {
      qLog(Error) << "Failed to register:" << reply.error().name() << reply.error().message();
    }
    // The shortcuts set in KGlobalAccel are kept when it doesn't reply, so the component is requested again until it replies, otherwise the keys of the shortcuts would be taken without triggering the actions.
    const QDBusError::ErrorType error_type = reply.error().type();
    if (!actions_.isEmpty() && (error_type == QDBusError::NoReply || error_type == QDBusError::Timeout || error_type == QDBusError::TimedOut)) {
      qLog(Warning) << "KGlobalAccel didn't reply when getting the component, trying again";
      GetComponent();
    }
    return;
  }

  if (!component_) {
    component_ = new org::kde::kglobalaccel::Component(QLatin1String(kKGlobalAccelService), reply.value().path(), QDBusConnection::sessionBus(), interface_);
  }

  if (!component_->isValid()) {
    qLog(Error) << "Component is invalid:" << QDBusConnection::sessionBus().lastError();
    return;
  }

  QObject::connect(component_, &org::kde::kglobalaccel::Component::globalShortcutPressed, this, &GlobalShortcutsBackendKGlobalAccel::GlobalShortcutPressed, Qt::UniqueConnection);
  QObject::connect(component_, &org::kde::kglobalaccel::Component::globalShortcutRepeated, this, &GlobalShortcutsBackendKGlobalAccel::GlobalShortcutPressed, Qt::UniqueConnection);

  qLog(Debug) << "Registered.";

}

void GlobalShortcutsBackendKGlobalAccel::DoUnregister() {

  if (!interface_ || !interface_->isValid()) return;

  qLog(Debug) << "Unregistering";

  const QMap<QString, GlobalShortcutsManager::Shortcut> shortcuts = manager_->shortcuts();
  for (const GlobalShortcutsManager::Shortcut &shortcut : shortcuts) {
    if (actions_.contains(shortcut.id)) {
      // Unregistering the action would also remove the shortcut stored by KGlobalAccel, which can have been changed in the KDE settings, so the action is only made inactive.
      interface_->setInactive(GetActionId(shortcut.id, shortcut.action));
      actions_.remove(shortcut.id, shortcut.action);
      qLog(Info) << "Unregistered shortcut" << shortcut.id << shortcut.action->shortcut();
    }
  }

  if (component_) QObject::disconnect(component_, nullptr, this, nullptr);
  component_watcher_ = nullptr;

  qLog(Debug) << "Unregistered";

}

bool GlobalShortcutsBackendKGlobalAccel::ShortcutChanged(const GlobalShortcutsManager::Shortcut &shortcut) const {

  // A shortcut changed in the settings, or which KGlobalAccel returned an error for, is taken as changed, so its keys are released and set again, also when it's cleared or set back to the registered shortcut.
  // A shortcut without a key which was not changed in the settings is not cleared in KGlobalAccel, like when its key was not shown in the settings, because another shortcut has the key, and it was removed when saving without KGlobalAccel, then only that key is released from it.
  if (!shortcut.action) return false;
  if (changed_shortcut_ids_.contains(shortcut.id)) return true;
  return !shortcut.action->shortcut().isEmpty() && registered_shortcuts_.value(shortcut.id) != shortcut.action->shortcut();

}

void GlobalShortcutsBackendKGlobalAccel::ReleaseShortcut(const GlobalShortcutsManager::Shortcut &shortcut) {

  if (!interface_ || !interface_->isValid() || shortcut.id.isEmpty() || !shortcut.action) return;

  // KGlobalAccel didn't reply when releasing another shortcut, the shortcut is released the next time.
  if (not_replying_) {
    changed_shortcut_ids_.insert(shortcut.id);
    SaveChangedShortcutIds();
    return;
  }

  // The keys stored by KGlobalAccel are removed, a shortcut which was cleared in Strawberry is then also cleared in KGlobalAccel.
  // setShortcutKeys() is used like when setting the shortcuts, KGlobalAccel can be built without the deprecated setShortcut(), which is only used when KGlobalAccel is too old to have setShortcutKeys().
  const QStringList action_id = GetActionId(shortcut.id, shortcut.action);
  interface_->doRegister(action_id);
  QDBusError error;
  if (shortcut_keys_available_) {
    QDBusPendingReply<QList<KGlobalAccelKeySequence>> reply = interface_->asyncCall(u"setShortcutKeys"_s, action_id, QVariant::fromValue(QList<KGlobalAccelKeySequence>()), kSetShortcutFlagNoAutoloading);
    reply.waitForFinished();
    if (reply.isError() && reply.error().type() == QDBusError::UnknownMethod) {
      qLog(Warning) << "KGlobalAccel doesn't have setShortcutKeys(), only the first key of each key sequence is set";
      shortcut_keys_available_ = false;
    }
    else if (reply.isError()) {
      error = reply.error();
    }
  }
  if (!shortcut_keys_available_) {
    QDBusPendingReply<QList<int>> reply = interface_->setShortcut(action_id, QList<int>(), kSetShortcutFlagNoAutoloading);
    reply.waitForFinished();
    if (reply.isError()) {
      error = reply.error();
    }
  }
  if (error.isValid()) {
    qLog(Error) << "Failed to release shortcut" << shortcut.id << error.name() << error.message();
    CheckNotReplying(error);
    changed_shortcut_ids_.insert(shortcut.id);
    SaveChangedShortcutIds();
    return;
  }
  SetRegisteredShortcut(shortcut.id, QKeySequence());

  qLog(Info) << "Released shortcut" << shortcut.id;

}

void GlobalShortcutsBackendKGlobalAccel::SupersedeChangedShortcuts(const QMap<QString, GlobalShortcutsManager::Shortcut> &shortcuts) {

  // A shortcut changed before which is still not set, like when its key could not be released from the other shortcuts, is skipped when releasing the key of a shortcut changed in the settings since, since both are taken as changed.
  // When it has the same key, it's cleared, like when the key is moved to another shortcut in the settings, otherwise it would take the key back the next time.
  const QSet<QString> newly_changed_shortcut_ids = newly_changed_shortcut_ids_;
  newly_changed_shortcut_ids_.clear();

  for (const QString &id : newly_changed_shortcut_ids) {
    const GlobalShortcutsManager::Shortcut shortcut = shortcuts.value(id);
    if (!shortcut.action || shortcut.action->shortcut().isEmpty()) continue;
    for (const GlobalShortcutsManager::Shortcut &changed_shortcut : shortcuts) {
      if (newly_changed_shortcut_ids.contains(changed_shortcut.id) || !changed_shortcut.action || !ShortcutChanged(changed_shortcut)) continue;
      if (!GlobalShortcutsManager::KeySequencesConflict(changed_shortcut.action->shortcut(), shortcut.action->shortcut())) continue;
      qLog(Info) << "Shortcut" << changed_shortcut.id << "is cleared, its key" << changed_shortcut.action->shortcut() << "was set for shortcut" << id;
      SetShortcutFromKGlobalAccel(changed_shortcut, QKeySequence());
      changed_shortcut_ids_.insert(changed_shortcut.id);
      SaveChangedShortcutIds();
    }
  }

}

void GlobalShortcutsBackendKGlobalAccel::RetryPendingReleases(const QMap<QString, GlobalShortcutsManager::Shortcut> &shortcuts) {

  // The key is only released when the shortcut still has it, it can have been changed in the KDE settings since.
  if (pending_releases_.isEmpty()) return;

  // When two shortcuts have the same key, like when the key was set for another shortcut in the settings before it was released from the other shortcuts, the last changed keeps it, like without KGlobalAccel, see GlobalShortcutsManager::RemoveKeysOfChangedShortcuts().
  // So the shortcuts changed last are done first, the shortcuts changed before don't have the key anymore then, the shortcuts changed before the order was saved are last.
  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  const QStringList change_order = s.value(GlobalShortcutsSettings::kChangeOrder).toStringList();
  s.endGroup();
  QStringList ids = pending_releases_.keys();
  std::stable_sort(ids.begin(), ids.end(), [&change_order](const QString &id1, const QString &id2) { return change_order.indexOf(id1) > change_order.indexOf(id2); });

  for (const QString &id : std::as_const(ids)) {
    const GlobalShortcutsManager::Shortcut shortcut = shortcuts.value(id);
    const QKeySequence key_sequence = pending_releases_.value(id);
    if (!shortcut.action) {
      pending_releases_.remove(id);
      continue;
    }
    if (ShortcutChanged(shortcut)) continue;
    if (reading_keys_failed_ || not_replying_) break;
    // KGlobalAccel is asked whether the shortcut still has the key, Strawberry only has the first key of the shortcut, and the key of a media shortcut is not changed from the KDE settings, when the keys can't be read, the key is released the next time.
    QList<QKeySequence> key_sequences;
    if (!ReadKeys(shortcut, key_sequences)) break;
    bool has_key = false;
    for (const QKeySequence &shortcut_key_sequence : std::as_const(key_sequences)) {
      if (GlobalShortcutsManager::KeySequencesEqual(shortcut_key_sequence, key_sequence)) has_key = true;
    }
    if (!has_key) {
      qLog(Info) << "Shortcut" << id << "doesn't have key" << key_sequence << "anymore, it's not released from the other shortcuts";
      pending_releases_.remove(id);
      continue;
    }
    if (ReleaseKeyFromOtherShortcuts(shortcut, key_sequence, shortcuts, false)) {
      pending_releases_.remove(id);
    }
  }
  SavePendingReleases();

}

bool GlobalShortcutsBackendKGlobalAccel::ReadKeys(const GlobalShortcutsManager::Shortcut &shortcut, QList<QKeySequence> &key_sequences) {

  const QStringList action_id = GetActionId(shortcut.id, shortcut.action);
  QDBusError error;
  if (shortcut_keys_available_) {
    QDBusPendingReply<QList<KGlobalAccelKeySequence>> reply = interface_->asyncCall(u"shortcutKeys"_s, action_id);
    reply.waitForFinished();
    if (reply.isError() && reply.error().type() == QDBusError::UnknownMethod) {
      shortcut_keys_available_ = false;
    }
    else if (reply.isError()) {
      error = reply.error();
    }
    else {
      const QList<KGlobalAccelKeySequence> keys = reply.value();
      for (const KGlobalAccelKeySequence &key : keys) {
        key_sequences << GlobalShortcutsManager::NormalizeKeySequence(ToKeySequence(key));
      }
      return true;
    }
  }
  if (!error.isValid()) {
    QDBusPendingReply<QList<int>> reply = interface_->shortcut(action_id);
    reply.waitForFinished();
    if (reply.isError()) {
      error = reply.error();
    }
    else {
      const QList<QKeySequence> keys = ToKeySequenceList(reply.value());
      for (const QKeySequence &key : keys) {
        key_sequences << GlobalShortcutsManager::NormalizeKeySequence(key);
      }
      return true;
    }
  }

  qLog(Error) << "Failed to get the keys of shortcut" << shortcut.id << error.name() << error.message();
  reading_keys_failed_ = true;
  CheckNotReplying(error);

  return false;

}

bool GlobalShortcutsBackendKGlobalAccel::KeySequenceListsEqual(const QList<QKeySequence> &key_sequences1, const QList<QKeySequence> &key_sequences2) {

  if (key_sequences1.count() != key_sequences2.count()) return false;

  for (int i = 0; i < key_sequences1.count(); ++i) {
    if (!GlobalShortcutsManager::KeySequencesEqual(key_sequences1.at(i), key_sequences2.at(i))) return false;
  }

  return true;

}

void GlobalShortcutsBackendKGlobalAccel::SavePendingReleases() const {

  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  s.remove(QLatin1String(GlobalShortcutsSettings::kKGlobalAccelPendingReleasesGroup));
  s.beginGroup(GlobalShortcutsSettings::kKGlobalAccelPendingReleasesGroup);
  for (QMap<QString, QKeySequence>::const_iterator it = pending_releases_.constBegin(); it != pending_releases_.constEnd(); ++it) {
    s.setValue(it.key(), it.value().toString());
  }
  s.endGroup();
  s.endGroup();

}

bool GlobalShortcutsBackendKGlobalAccel::ReleaseKeyFromOtherShortcuts(const GlobalShortcutsManager::Shortcut &shortcut, const QKeySequence &key_sequence, const QMap<QString, GlobalShortcutsManager::Shortcut> &shortcuts, const bool defer_local_releases) {

  if (!interface_ || !interface_->isValid()) return false;

  for (const GlobalShortcutsManager::Shortcut &other_shortcut : shortcuts) {
    if (other_shortcut.id == shortcut.id || !other_shortcut.action || ShortcutChanged(other_shortcut)) continue;
    // After reading the keys or setting a shortcut failed, the keys are not read again, the shortcut changed in Strawberry is still taken as changed, so the key is released the next time.
    if (reading_keys_failed_ || not_replying_) return false;
    if (!shortcut_keys_available_) {
      // Without setShortcutKeys(), a key sequence with more keys is not set, see RegisterShortcut(), so the other shortcuts keep their keys.
      if (key_sequence.count() > 1) return false;
      if (!ReleaseOtherShortcutWithoutShortcutKeys(shortcut.id, other_shortcut, key_sequence, defer_local_releases)) return false;
      continue;
    }
    // The keys are read from KGlobalAccel, they can have been changed in the KDE settings since the shortcut was registered, those keys are kept.
    // The whole key sequences are read and set, since the legacy methods only have the first key of each key sequence, a key sequence with more keys would be changed.
    const QStringList action_id = GetActionId(other_shortcut.id, other_shortcut.action);
    QDBusPendingReply<QList<KGlobalAccelKeySequence>> keys_reply = interface_->asyncCall(u"shortcutKeys"_s, action_id);
    keys_reply.waitForFinished();
    if (keys_reply.isError()) {
      // KGlobalAccel is too old to have shortcutKeys(), it's before KDE Frameworks 5.90.
      if (keys_reply.error().type() == QDBusError::UnknownMethod) {
        shortcut_keys_available_ = false;
        qLog(Warning) << "KGlobalAccel doesn't have shortcutKeys(), the whole shortcut is released when it has the key";
        if (key_sequence.count() > 1) return false;
        if (!ReleaseOtherShortcutWithoutShortcutKeys(shortcut.id, other_shortcut, key_sequence, defer_local_releases)) return false;
        continue;
      }
      // The other shortcuts are not read either, KGlobalAccel doesn't reply, then each call would wait until it times out.
      // The whole other shortcuts are not released either, that's only done when KGlobalAccel is too old, otherwise their other keys would be removed.
      reading_keys_failed_ = true;
      qLog(Error) << "Failed to get the keys of shortcut" << other_shortcut.id << keys_reply.error().name() << keys_reply.error().message();
      // When KGlobalAccel doesn't reply, the shortcuts are not set either, otherwise the first call would also wait until it times out, they're set the next time.
      CheckNotReplying(keys_reply.error());
      return false;
    }
    const QList<KGlobalAccelKeySequence> keys = keys_reply.value();
    QList<KGlobalAccelKeySequence> keys_kept;
    QList<QKeySequence> key_sequences_kept;
    for (const KGlobalAccelKeySequence &key : keys) {
      const QKeySequence other_key_sequence = GlobalShortcutsManager::NormalizeKeySequence(ToKeySequence(key));
      if (!GlobalShortcutsManager::KeySequencesConflict(other_key_sequence, key_sequence)) {
        keys_kept << key;
        key_sequences_kept << other_key_sequence;
      }
    }
    // When KGlobalAccel doesn't have the key, like when it was removed in the KDE settings, Strawberry's key of the other shortcut can still be it, like a media key, it's also changed then.
    if (keys_kept.count() == keys.count()) {
      other_shortcut_keys_.insert(other_shortcut.id, key_sequences_kept);
      ReleasedKeyFromOtherShortcutLocally(shortcut.id, other_shortcut, key_sequence, key_sequences_kept, defer_local_releases);
      continue;
    }
    interface_->doRegister(action_id);
    QDBusPendingReply<QList<KGlobalAccelKeySequence>> reply = interface_->asyncCall(u"setShortcutKeys"_s, action_id, QVariant::fromValue(keys_kept), kSetShortcutFlagNoAutoloading);
    reply.waitForFinished();
    if (reply.isError()) {
      qLog(Error) << "Failed to release key" << key_sequence << "from shortcut" << other_shortcut.id << reply.error().name() << reply.error().message();
      CheckNotReplying(reply.error());
      return false;
    }
    qLog(Info) << "Released key" << key_sequence << "from shortcut" << other_shortcut.id;
    // The keys KGlobalAccel has now are used, it can leave out a key it doesn't set.
    key_sequences_kept.clear();
    const QList<KGlobalAccelKeySequence> reply_keys = reply.value();
    key_sequences_kept.reserve(reply_keys.count());
    for (const KGlobalAccelKeySequence &key : reply_keys) {
      key_sequences_kept << GlobalShortcutsManager::NormalizeKeySequence(ToKeySequence(key));
    }
    other_shortcut_keys_.insert(other_shortcut.id, key_sequences_kept);
    ReleasedKeyFromOtherShortcut(other_shortcut, key_sequence, key_sequences_kept);
  }

  return true;

}

bool GlobalShortcutsBackendKGlobalAccel::ReleaseOtherShortcutWithoutShortcutKeys(const QString &id, const GlobalShortcutsManager::Shortcut &other_shortcut, const QKeySequence &key_sequence, const bool defer_local_release) {

  // Without shortcutKeys(), only the first key of each key sequence can be read and set, so the other key sequences of the shortcut can't be kept, the shortcut is only released when the key is its only key, like it was cleared in the settings.
  const QStringList action_id = GetActionId(other_shortcut.id, other_shortcut.action);
  QDBusPendingReply<QList<int>> keys_reply = interface_->shortcut(action_id);
  keys_reply.waitForFinished();
  if (keys_reply.isError()) {
    qLog(Error) << "Failed to get the keys of shortcut" << other_shortcut.id << keys_reply.error().name() << keys_reply.error().message();
    // The keys of the other shortcuts are not read either, otherwise each call would wait until it times out when KGlobalAccel doesn't reply.
    reading_keys_failed_ = true;
    CheckNotReplying(keys_reply.error());
    return false;
  }

  const QList<QKeySequence> keys = ToKeySequenceList(keys_reply.value());
  QList<QKeySequence> normalized_keys;
  normalized_keys.reserve(keys.count());
  bool has_key = false;
  bool has_other_keys = false;
  for (const QKeySequence &key : keys) {
    const QKeySequence normalized_key = GlobalShortcutsManager::NormalizeKeySequence(key);
    normalized_keys << normalized_key;
    if (GlobalShortcutsManager::KeySequencesConflict(normalized_key, key_sequence)) {
      has_key = true;
    }
    else if (!normalized_key.isEmpty()) {
      has_other_keys = true;
    }
  }
  // When KGlobalAccel doesn't have the key, Strawberry's key of the other shortcut can still be it, like a media key, it's also changed then.
  if (!has_key) {
    other_shortcut_keys_.insert(other_shortcut.id, normalized_keys);
    ReleasedKeyFromOtherShortcutLocally(id, other_shortcut, key_sequence, normalized_keys, defer_local_release);
    return true;
  }

  // The other keys, like the keys set in the KDE settings, are kept, the key is not moved then, and it's tried again the next time.
  if (has_other_keys) {
    qLog(Warning) << "KGlobalAccel is too old to release key" << key_sequence << "from shortcut" << other_shortcut.id << "without removing its other keys" << normalized_keys << ", the key is not moved";
    return false;
  }

  interface_->doRegister(action_id);
  QDBusPendingReply<QList<int>> reply = interface_->setShortcut(action_id, QList<int>(), kSetShortcutFlagNoAutoloading);
  reply.waitForFinished();
  if (reply.isError()) {
    qLog(Error) << "Failed to release shortcut" << other_shortcut.id << "with key" << key_sequence << reply.error().name() << reply.error().message();
    CheckNotReplying(reply.error());
    return false;
  }
  qLog(Info) << "Released shortcut" << other_shortcut.id << "with key" << key_sequence;
  other_shortcut_keys_.insert(other_shortcut.id, QList<QKeySequence>());
  ReleasedKeyFromOtherShortcut(other_shortcut, key_sequence, QList<QKeySequence>());

  return true;

}

void GlobalShortcutsBackendKGlobalAccel::ReleasedKeyFromOtherShortcut(const GlobalShortcutsManager::Shortcut &other_shortcut, const QKeySequence &key_sequence, const QList<QKeySequence> &keys_kept) {

  // Strawberry's key of the other shortcut is changed to the first key kept, like when it's registered, also for the media keys, since the key was moved to the shortcut changed in Strawberry, otherwise both shortcuts would have it.
  if (!GlobalShortcutsManager::KeySequencesConflict(other_shortcut.action->shortcut(), key_sequence)) return;

  QKeySequence key_sequence_kept;
  for (const QKeySequence &key : keys_kept) {
    if (!key.isEmpty()) {
      key_sequence_kept = key;
      break;
    }
  }
  SetShortcutFromKGlobalAccel(other_shortcut, key_sequence_kept);
  SetRegisteredShortcut(other_shortcut.id, key_sequence_kept);

}

void GlobalShortcutsBackendKGlobalAccel::ReleasedKeyFromOtherShortcutLocally(const QString &id, const GlobalShortcutsManager::Shortcut &other_shortcut, const QKeySequence &key_sequence, const QList<QKeySequence> &keys_kept, const bool defer) {

  // KGlobalAccel didn't have the key for the other shortcut, so only Strawberry's key of the other shortcut is changed, after the shortcut changed in Strawberry is set, see RegisterShortcut().
  if (defer) {
    deferred_releases_[id] << DeferredRelease{other_shortcut, key_sequence, keys_kept};
  }
  else {
    ReleasedKeyFromOtherShortcut(other_shortcut, key_sequence, keys_kept);
  }

}

bool GlobalShortcutsBackendKGlobalAccel::RegisterShortcut(const GlobalShortcutsManager::Shortcut &shortcut) {

  if (!interface_ || !interface_->isValid() || shortcut.id.isEmpty() || !shortcut.action) return false;

  const bool changed = ShortcutChanged(shortcut);

  // A shortcut without a key is registered to load the shortcut set in the KDE settings, but only when it was registered before, so the actions without a shortcut are not added to KGlobalAccel.
  // A shortcut cleared in Strawberry is released first, when that failed, it's still taken as changed, and released again the next time.
  if (shortcut.action->shortcut().isEmpty() && (changed || !registered_ids_.contains(shortcut.id))) return false;

  QStringList action_id = GetActionId(shortcut.id, shortcut.action);
  if (!actions_.contains(shortcut.id, shortcut.action)) {
    actions_.insert(shortcut.id, shortcut.action);
  }
  interface_->doRegister(action_id);

  // KGlobalAccel didn't reply when setting another shortcut, the shortcut is set the next time, otherwise each call would wait until it times out.
  if (not_replying_) {
    if (changed) {
      changed_shortcut_ids_.insert(shortcut.id);
      SaveChangedShortcutIds();
    }
    return false;
  }

  QList<QKeySequence> active_shortcut;
  if (!shortcut.action->shortcut().isEmpty()) {
    active_shortcut << shortcut.action->shortcut();
  }

  // KGlobalAccel returns the shortcut it has stored for the action instead of setting the given shortcut, so a shortcut changed in the KDE settings is kept.
  // A shortcut changed in Strawberry since it was last registered is set without loading the stored shortcut.
  const uint flags = kSetShortcutFlagSetPresent | (changed ? kSetShortcutFlagNoAutoloading : 0U);

  // The shortcut is set with setShortcutKeys(), which sets and returns the whole key sequences, setShortcut() only has the first key of each key sequence, so a key sequence with more keys would be changed to its first key, like one set in Strawberry or in the KDE settings.
  // setShortcut() is only used when KGlobalAccel is too old to have setShortcutKeys(), it's before KDE Frameworks 5.90.
  QList<QKeySequence> result_sequence_reply;
  QDBusError error;
  if (shortcut_keys_available_) {
    QList<KGlobalAccelKeySequence> keys;
    keys.reserve(active_shortcut.count());
    for (const QKeySequence &key_sequence : std::as_const(active_shortcut)) {
      keys << ToKGlobalAccelKeySequence(key_sequence);
    }
    QDBusPendingReply<QList<KGlobalAccelKeySequence>> reply = interface_->asyncCall(u"setShortcutKeys"_s, action_id, QVariant::fromValue(keys), flags);
    reply.waitForFinished();
    if (reply.isError() && reply.error().type() == QDBusError::UnknownMethod) {
      qLog(Warning) << "KGlobalAccel doesn't have setShortcutKeys(), only the first key of each key sequence is set";
      shortcut_keys_available_ = false;
    }
    else if (reply.isError()) {
      error = reply.error();
    }
    else {
      const QList<KGlobalAccelKeySequence> reply_keys = reply.value();
      result_sequence_reply.reserve(reply_keys.count());
      for (const KGlobalAccelKeySequence &key : reply_keys) {
        result_sequence_reply << ToKeySequence(key);
      }
    }
  }
  if (!shortcut_keys_available_) {
    // A key sequence with more keys is not set as its first key, which would be another shortcut, it's set when KGlobalAccel has setShortcutKeys().
    // A shortcut not changed in Strawberry only loads the key stored by KGlobalAccel, like one set in the KDE settings, no key is given, so the first key is not set when KGlobalAccel has no key stored.
    const bool more_keys = shortcut.action->shortcut().count() > 1;
    if (more_keys && changed) {
      qLog(Error) << "KGlobalAccel is too old to set shortcut" << shortcut.id << "with the key sequence" << shortcut.action->shortcut() << "with more than one key";
      changed_shortcut_ids_.insert(shortcut.id);
      SaveChangedShortcutIds();
      return false;
    }
    QDBusPendingReply<QList<int>> reply = interface_->setShortcut(action_id, more_keys ? QList<int>() : ToIntList(active_shortcut), flags);
    reply.waitForFinished();
    if (reply.isError()) {
      error = reply.error();
    }
    else {
      result_sequence_reply = ToKeySequenceList(reply.value());
      bool has_stored_key = false;
      for (const QKeySequence &key_sequence : std::as_const(result_sequence_reply)) {
        if (!key_sequence.isEmpty()) has_stored_key = true;
      }
      if (more_keys && !has_stored_key) {
        qLog(Error) << "KGlobalAccel is too old to set shortcut" << shortcut.id << "with the key sequence" << shortcut.action->shortcut() << "with more than one key";
        return false;
      }
    }
  }

  if (error.isValid()) {
    // The shortcut is kept as it is, and taken as not registered, so it's set again the next time.
    // A shortcut changed in Strawberry can still have been set, a shortcut not changed only loads the shortcut KGlobalAccel has, so it's loaded again, and a shortcut changed in the KDE settings is kept.
    qLog(Error) << "Failed to set shortcut" << shortcut.id << error.name() << error.message();
    CheckNotReplying(error);
    if (not_replying_) set_shortcut_not_replying_ = true;
    // The keys KGlobalAccel has for the shortcut are not known now, they can have been changed in the KDE settings since they were read, so when a key is removed from Strawberry's key of the shortcut after another shortcut is set, the shortcut gets no key, and the key KGlobalAccel has is loaded the next time.
    other_shortcut_keys_.insert(shortcut.id, QList<QKeySequence>());
    if (changed) {
      changed_shortcut_ids_.insert(shortcut.id);
      SaveChangedShortcutIds();
    }
    return false;
  }

  // The play/pause key is normalized like the shortcuts loaded from the settings.
  QList<QKeySequence> result_sequence;
  result_sequence.reserve(result_sequence_reply.count());
  for (const QKeySequence &key_sequence : std::as_const(result_sequence_reply)) {
    result_sequence << GlobalShortcutsManager::NormalizeKeySequence(key_sequence);
  }

  // KGlobalAccel returns Shift+Tab for Shift+Backtab.
  // The keys KGlobalAccel has now are used when Strawberry's key of the shortcut is changed after another shortcut changed in Strawberry is set, they can have been changed in the KDE settings since they were read.
  other_shortcut_keys_.insert(shortcut.id, result_sequence);

  if (KeySequenceListsEqual(result_sequence, active_shortcut)) {
    qLog(Info) << "Registered shortcut" << shortcut.id << shortcut.action->shortcut();
    // The shortcut has the key now, so it's removed from Strawberry's key of the other shortcuts.
    const QList<DeferredRelease> deferred_releases = deferred_releases_.take(shortcut.id);
    for (const DeferredRelease &deferred_release : deferred_releases) {
      // The keys KGlobalAccel has now are used, a key can have been released from the other shortcut for another shortcut since.
      ReleasedKeyFromOtherShortcut(deferred_release.other_shortcut, deferred_release.key_sequence, other_shortcut_keys_.value(deferred_release.other_shortcut.id, deferred_release.keys_kept));
    }
  }
  else if (changed) {
    // The shortcut set in Strawberry is kept, and taken as not registered, so it's set again the next time, like when another action still has the key because releasing it failed.
    qLog(Error) << "KGlobalAccel returned" << result_sequence << "when setting shortcut" << active_shortcut;
    // It's still taken as changed, also after a restart, releasing the shortcut first removed it from the changed shortcuts.
    changed_shortcut_ids_.insert(shortcut.id);
    SaveChangedShortcutIds();
    return false;
  }
  else {
    qLog(Info) << "KGlobalAccel returned" << result_sequence << "for shortcut" << shortcut.id << active_shortcut;
    // The shortcut KGlobalAccel has is used, also when it was removed in the KDE settings, except for the media keys.
    // Strawberry only has one key for a shortcut, the first which is not empty is used, KGlobalAccel can return an empty key for a key it can't use.
    if (!IsMediaShortcut(shortcut)) {
      QKeySequence key_sequence_from_kglobalaccel;
      for (const QKeySequence &key_sequence : std::as_const(result_sequence)) {
        if (!key_sequence.isEmpty()) {
          key_sequence_from_kglobalaccel = key_sequence;
          break;
        }
      }
      SetShortcutFromKGlobalAccel(shortcut, key_sequence_from_kglobalaccel);
    }
  }

  SetRegisteredShortcut(shortcut.id, shortcut.action->shortcut());

  // KGlobalAccel can set a key which another shortcut has, so when the key could not be released from the other shortcuts, the key is released the next time, when the shortcut still has it.
  if (release_failed_ids_.contains(shortcut.id)) {
    qLog(Warning) << "The key of shortcut" << shortcut.id << "is released from the other shortcuts the next time";
    pending_releases_.insert(shortcut.id, shortcut.action->shortcut());
    SavePendingReleases();
  }

  return true;

}

void GlobalShortcutsBackendKGlobalAccel::SetRegisteredShortcut(const QString &id, const QKeySequence &key_sequence) {

  registered_shortcuts_.insert(id, key_sequence);
  registered_ids_.insert(id);

  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  s.beginGroup(GlobalShortcutsSettings::kKGlobalAccelRegisteredGroup);
  s.setValue(id, key_sequence.toString());
  s.endGroup();
  s.endGroup();

  if (changed_shortcut_ids_.remove(id)) {
    SaveChangedShortcutIds();
  }

}

void GlobalShortcutsBackendKGlobalAccel::SaveChangedShortcutIds() const {

  QStringList changed_shortcut_ids(changed_shortcut_ids_.constBegin(), changed_shortcut_ids_.constEnd());
  changed_shortcut_ids.sort();

  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  if (changed_shortcut_ids.isEmpty()) {
    s.remove(QLatin1String(GlobalShortcutsSettings::kKGlobalAccelChanged));
  }
  else {
    s.setValue(GlobalShortcutsSettings::kKGlobalAccelChanged, changed_shortcut_ids);
  }
  s.endGroup();

}

void GlobalShortcutsBackendKGlobalAccel::SetShortcutFromKGlobalAccel(const GlobalShortcutsManager::Shortcut &shortcut, const QKeySequence &key_sequence) {

  shortcut.action->setShortcut(key_sequence);
  if (shortcut.shortcut) {
    shortcut.shortcut->setKeys(GlobalShortcutsManager::ApplicationKeySequences(key_sequence));
  }

  // The shortcut is also saved, otherwise the shortcut saved before would be taken as changed in Strawberry after a restart, and replace the shortcut in KGlobalAccel.
  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  s.setValue(shortcut.id, key_sequence.toString());
  s.endGroup();

}

QStringList GlobalShortcutsBackendKGlobalAccel::GetActionId(const QString &id, const QAction *action) {

  QStringList ret;
  ret << QCoreApplication::applicationName();
  ret << id;
  ret << QCoreApplication::applicationName();
  ret << action->text().remove(u'&');
  if (ret.back().isEmpty()) ret.back() = id;

  return ret;

}

QList<int> GlobalShortcutsBackendKGlobalAccel::ToIntList(const QList<QKeySequence> &sequence_list) {

  QList<int> ret;
  ret.reserve(sequence_list.count());
  for (const QKeySequence &sequence : sequence_list) {
    ret.append(sequence[0].toCombined());
  }

  return ret;

}

void GlobalShortcutsBackendKGlobalAccel::CheckNotReplying(const QDBusError &error) {

  // KGlobalAccel can also have stopped, the calls fail then.
  if (error.type() == QDBusError::NoReply || error.type() == QDBusError::Timeout || error.type() == QDBusError::TimedOut || error.type() == QDBusError::ServiceUnknown || error.type() == QDBusError::Disconnected) {
    not_replying_ = true;
  }

}

QList<QKeySequence> GlobalShortcutsBackendKGlobalAccel::ToKeySequenceList(const QList<int> &sequence_list) {

  QList<QKeySequence> ret;
  ret.reserve(sequence_list.count());
  for (int sequence : sequence_list) {
    ret.append(sequence);
  }

  return ret;

}

void GlobalShortcutsBackendKGlobalAccel::GlobalShortcutPressed(const QString &component_unique, const QString &shortcut_unique, const qint64 timestamp) {

  Q_UNUSED(timestamp)

  if (QCoreApplication::applicationName() == component_unique && actions_.contains(shortcut_unique)) {
    const QList<QAction*> actions = actions_.values(shortcut_unique);
    for (QAction *action : actions) {
      qLog(Debug) << "Key" << action->shortcut() << "pressed.";
      if (action->isEnabled()) action->trigger();
    }
  }

}
