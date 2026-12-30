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

  static QKeySequence NormalizeKeySequence(const QKeySequence &key_sequence);

  static QList<QKeySequence> ApplicationKeySequences(const QKeySequence &key_sequence);

  static bool KeySequencesConflict(const QKeySequence &key_sequence1, const QKeySequence &key_sequence2);

  static bool KeySequencesEqual(const QKeySequence &key_sequence1, const QKeySequence &key_sequence2);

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
  void LoadKGlobalAccelPendingShortcutIds();
  void RemoveKeysOfChangedShortcuts();

 private:
  QList<GlobalShortcutsBackend*> backends_;
  QList<GlobalShortcutsBackend::Type> backends_enabled_;
  QMap<QString, Shortcut> shortcuts_;
  QStringList changed_shortcut_ids_;
  QMap<QString, QKeySequence> pending_release_keys_;
};

#endif  // GLOBALSHORTCUTSMANAGER_H
