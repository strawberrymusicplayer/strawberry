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

#ifndef GLOBALSHORTCUTSMANAGER_H
#define GLOBALSHORTCUTSMANAGER_H

#include "config.h"

#include <functional>

#include <QObject>
#include <QWidget>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QKeySequence>

#include "globalshortcutsbackend.h"

class QShortcut;
class QAction;

class Settings;

class GlobalShortcutsManager : public QWidget {
  Q_OBJECT

 public:
  explicit GlobalShortcutsManager(QWidget *parent = nullptr);

  struct Shortcut {
    QString id;
    QKeySequence default_key;
    QAction *action;
    QShortcut *shortcut;
  };

  const QMap<QString, Shortcut> &shortcuts() const { return shortcuts_; }

  // Qt reports the play/pause media key as Key_MediaTogglePlayPause on Windows, it's replaced with Key_MediaPlay, the key of the default Play/Pause shortcut, so the same key is always the same key sequence.
  static QKeySequence NormalizeKeySequence(const QKeySequence &key_sequence);

  // Returns the key sequences for the application wide shortcut of a normalized key sequence, with Key_MediaPlay it's also Key_MediaTogglePlayPause, so the play/pause key is caught in Strawberry windows on Windows.
  static QList<QKeySequence> ApplicationKeySequences(const QKeySequence &key_sequence);

  // Returns whether KGlobalAccel takes the key sequences as the same shortcut, like the KDE settings, which don't set a key sequence which another action has, or which is a part of a key sequence of another action, or the other way around, like Ctrl+K and Ctrl+K, Ctrl+C.
  // KGlobalAccel also takes Backtab as Shift+Tab, Qt triggers both when Shift+Tab is pressed.
  static bool KeySequencesConflict(const QKeySequence &key_sequence1, const QKeySequence &key_sequence2);

  // Returns whether KGlobalAccel takes the key sequences as the same, it takes Backtab as Shift+Tab, like KeySequencesConflict().
  static bool KeySequencesEqual(const QKeySequence &key_sequence1, const QKeySequence &key_sequence2);

  // Returns whether the key sequences start with the same key, the other backends only use the first key of a key sequence.
  // Shift+Backtab is taken as Shift+Tab, Qt triggers a shortcut with Shift+Tab for it.
  static bool FirstKeysConflict(const QKeySequence &key_sequence1, const QKeySequence &key_sequence2);

#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS) && defined(HAVE_DBUS)
  static bool IsKGlobalAccelAvailable();
#endif

#ifdef HAVE_X11_GLOBALSHORTCUTS
  static bool IsX11Available();
#endif

#ifdef Q_OS_MACOS
  static bool IsMacAccessibilityEnabled();
#endif

  bool Register();
  void Unregister();

  // The shortcuts were changed in the settings, also when the key is the same as before, so they're set, instead of loaded from the system.
  void MarkShortcutsChanged(const QStringList &ids);

 public Q_SLOTS:
  void ReloadSettings();
  void ShowMacAccessibilityDialog();

 Q_SIGNALS:
  void Play();
  void Pause();
  void PlayPause();
  void Stop();
  void StopAfter();
  void Next();
  void Previous();
  void RestartOrPrevious();
  void IncVolume();
  void DecVolume();
  void Mute();
  void SeekForward();
  void SeekBackward();
  void ShowHide();
  void ShowOSD();
  void TogglePrettyOSD();
  void CycleShuffleMode();
  void CycleRepeatMode();
  void RemoveCurrentSong();
  void ToggleScrobbling();
  void Love();

 private:
  void AddShortcut(Settings &s, const QString &id, const QString &name, std::function<void()> signal, const QKeySequence &default_key = QKeySequence(0));
  Shortcut AddShortcut(Settings &s, const QString &id, const QString &name, const QKeySequence &default_key);
  // Loads the IDs of the shortcuts changed in the settings which KGlobalAccel didn't set yet, and of the shortcuts KGlobalAccel set, but whose key was not released from the other shortcuts yet, they're taken as changed when KGlobalAccel is not used.
  void LoadKGlobalAccelPendingShortcutIds();
  void RemoveKeysOfChangedShortcuts();

 private:
  QList<GlobalShortcutsBackend*> backends_;
  QList<GlobalShortcutsBackend::Type> backends_enabled_;
  QMap<QString, Shortcut> shortcuts_;
  // The IDs of the shortcuts changed in the settings since the shortcuts were registered, and the shortcuts KGlobalAccel didn't set yet, or whose key it didn't release from the other shortcuts yet, see LoadKGlobalAccelPendingShortcutIds().
  // The last changed is last, it keeps the key when another changed shortcut has it too.
  QStringList changed_shortcut_ids_;
  // The keys of the shortcuts only taken as changed because their key was not released from the other shortcuts yet, they're only taken as changed while they still have the key.
  QMap<QString, QKeySequence> pending_release_keys_;
};

#endif  // GLOBALSHORTCUTSMANAGER_H
