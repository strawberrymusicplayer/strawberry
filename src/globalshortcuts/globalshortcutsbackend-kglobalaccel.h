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
  QDBusPendingCallWatcher *component_watcher_;
  QMultiHash<QString, QAction*> actions_;
  QMap<QString, QKeySequence> registered_shortcuts_;
  QSet<QString> registered_ids_;
  QSet<QString> changed_shortcut_ids_;
  QSet<QString> newly_changed_shortcut_ids_;
  bool shortcut_keys_available_;
  bool reading_keys_failed_;
  bool not_replying_;
  bool set_shortcut_not_replying_;
  QSet<QString> release_failed_ids_;
  struct DeferredRelease {
    GlobalShortcutsManager::Shortcut other_shortcut;
    QKeySequence key_sequence;
    QList<QKeySequence> keys_kept;
  };
  QMap<QString, QList<DeferredRelease>> deferred_releases_;
  QMap<QString, QList<QKeySequence>> other_shortcut_keys_;
  QMap<QString, QKeySequence> pending_releases_;
};

#endif  // GLOBALSHORTCUTSBACKEND_KDE_H
