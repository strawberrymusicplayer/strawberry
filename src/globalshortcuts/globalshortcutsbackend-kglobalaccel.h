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

#ifndef GLOBALSHORTCUTSBACKEND_KDE_H
#define GLOBALSHORTCUTSBACKEND_KDE_H

#include "config.h"

#include <QList>
#include <QMap>
#include <QMultiHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QKeySequence>

#include "globalshortcutsbackend.h"
#include "globalshortcutsmanager.h"

class QDBusPendingCallWatcher;
class QDBusError;
class QAction;

class OrgKdeKGlobalAccelInterface;
class OrgKdeKglobalaccelComponentInterface;

class GlobalShortcutsBackendKGlobalAccel : public GlobalShortcutsBackend {
  Q_OBJECT

 public:
  explicit GlobalShortcutsBackendKGlobalAccel(GlobalShortcutsManager *manager, QObject *parent = nullptr);

  bool IsAvailable() const override;
  void MarkShortcutsChanged(const QStringList &ids) override;
  static bool IsKGlobalAccelAvailable();

 protected:
  bool DoRegister() override;
  void DoUnregister() override;

 private:
  bool IsMediaShortcut(const GlobalShortcutsManager::Shortcut &shortcut) const;
  bool ShortcutChanged(const GlobalShortcutsManager::Shortcut &shortcut) const;
  void ReleaseShortcut(const GlobalShortcutsManager::Shortcut &shortcut);
  void SupersedeChangedShortcuts(const QMap<QString, GlobalShortcutsManager::Shortcut> &shortcuts);
  bool ReleaseKeyFromOtherShortcuts(const GlobalShortcutsManager::Shortcut &shortcut, const QKeySequence &key_sequence, const QMap<QString, GlobalShortcutsManager::Shortcut> &shortcuts, const bool defer_local_releases);
  bool ReleaseOtherShortcutWithoutShortcutKeys(const QString &id, const GlobalShortcutsManager::Shortcut &other_shortcut, const QKeySequence &key_sequence, const bool defer_local_release);
  void ReleasedKeyFromOtherShortcut(const GlobalShortcutsManager::Shortcut &other_shortcut, const QKeySequence &key_sequence, const QList<QKeySequence> &keys_kept);
  void ReleasedKeyFromOtherShortcutLocally(const QString &id, const GlobalShortcutsManager::Shortcut &other_shortcut, const QKeySequence &key_sequence, const QList<QKeySequence> &keys_kept, const bool defer);
  void RetryPendingReleases(const QMap<QString, GlobalShortcutsManager::Shortcut> &shortcuts);
  bool ReadKeys(const GlobalShortcutsManager::Shortcut &shortcut, QList<QKeySequence> &key_sequences);
  static bool KeySequenceListsEqual(const QList<QKeySequence> &key_sequences1, const QList<QKeySequence> &key_sequences2);
  void SavePendingReleases() const;
  void SetRegisteredShortcut(const QString &id, const QKeySequence &key_sequence);
  void SaveChangedShortcutIds() const;
  static void SetShortcutFromKGlobalAccel(const GlobalShortcutsManager::Shortcut &shortcut, const QKeySequence &key_sequence);
  bool RegisterShortcut(const GlobalShortcutsManager::Shortcut &shortcut);
  static QStringList GetActionId(const QString &id, const QAction *action);
  static QList<int> ToIntList(const QList<QKeySequence> &sequence_list);
  static QList<QKeySequence> ToKeySequenceList(const QList<int> &sequence_list);
  void CheckNotReplying(const QDBusError &error);
  void GetComponent();

 private Q_SLOTS:
  void RegisterFinished(QDBusPendingCallWatcher *watcher);
  void GlobalShortcutPressed(const QString &component_unique, const QString &shortcut_unique, const qint64 timestamp);

 private:
  OrgKdeKGlobalAccelInterface *interface_;
  OrgKdeKglobalaccelComponentInterface *component_;
  // The pending request for the component, the component of an earlier registration is not used.
  QDBusPendingCallWatcher *component_watcher_;
  QMultiHash<QString, QAction*> actions_;
  QMap<QString, QKeySequence> registered_shortcuts_;
  // The IDs of the shortcuts which were registered with KGlobalAccel, also in earlier runs.
  QSet<QString> registered_ids_;
  // The IDs of the shortcuts taken as changed in Strawberry until they're set in KGlobalAccel: the shortcuts changed in the settings, also when the key is the same as the registered key, and the shortcuts KGlobalAccel returned an error for, it can still have set the keys, so it's not known which keys it has.
  // They're saved, so they're also taken as changed after a restart.
  QSet<QString> changed_shortcut_ids_;
  // The IDs of the shortcuts changed in the settings since the shortcuts were registered, they supersede a shortcut changed before which is still not set, when it has the same key.
  QSet<QString> newly_changed_shortcut_ids_;
  // The following are reset when the shortcuts are registered again.
  // Whether shortcutKeys() and setShortcutKeys() can be used, KGlobalAccel before KDE Frameworks 5.90 doesn't have them, then the legacy methods are used, which only have the first key of each key sequence.
  bool shortcut_keys_available_;
  // Reading the keys of another shortcut failed, like when KGlobalAccel doesn't reply, then they're not read again, otherwise each call would wait until it times out, and keys are not released from other shortcuts, since their keys are not known.
  bool reading_keys_failed_;
  // KGlobalAccel didn't reply when setting a shortcut, then the other shortcuts are not set, otherwise each call would wait until it times out.
  bool not_replying_;
  // KGlobalAccel didn't reply when setting a shortcut, then it can still have set it, and made it active, so the shortcuts are kept, otherwise the key would be taken without triggering the action.
  bool set_shortcut_not_replying_;
  // The shortcuts changed in Strawberry for which the key could not be released from the other shortcuts, KGlobalAccel can set a key which another shortcut has, so they're still taken as changed when they're set, and the key is released again the next time.
  QSet<QString> release_failed_ids_;
  // A key KGlobalAccel didn't have for the other shortcut is only removed from Strawberry's key of the other shortcut when the shortcut changed in Strawberry is set, otherwise the other shortcut would lose it, like a media key, when setting the shortcut fails, by the ID of the shortcut changed.
  struct DeferredRelease {
    GlobalShortcutsManager::Shortcut other_shortcut;
    QKeySequence key_sequence;
    QList<QKeySequence> keys_kept;
  };
  QMap<QString, QList<DeferredRelease>> deferred_releases_;
  // The keys KGlobalAccel has for the other shortcuts, from the last time they were read or set while registering, by the ID of the other shortcut, a deferred release uses them, since a key can have been released from the other shortcut since, or the shortcut can have been changed in the KDE settings.
  QMap<QString, QList<QKeySequence>> other_shortcut_keys_;
  // The keys of the shortcuts set in KGlobalAccel which could not be released from the other shortcuts, they're released the next time, when the shortcut still has the key, they're saved.
  // The shortcuts are not taken as changed, otherwise a key changed in the KDE settings since would be replaced.
  QMap<QString, QKeySequence> pending_releases_;
};

#endif  // GLOBALSHORTCUTSBACKEND_KDE_H
