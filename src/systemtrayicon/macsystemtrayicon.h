/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef MACSYSTEMTRAYICON_H
#define MACSYSTEMTRAYICON_H

#include "config.h"

#include <QObject>
#include <QString>
#include <QUrl>
#include <QPixmap>
#include <QAction>

#include "includes/scoped_ptr.h"
#include "core/song.h"
#include "systemtrayiconinterface.h"

class MacSystemTrayIconPrivate;

class MacSystemTrayIcon : public SystemTrayIconInterface {
  Q_OBJECT

 public:
  explicit MacSystemTrayIcon(QObject *parent = nullptr);
  ~MacSystemTrayIcon() override;

  bool IsSystemTrayAvailable() const override { return true; }

  bool isVisible() const override { return true; }
  void setVisible(const bool visible) override;

  void SetTrayiconProgress(const bool enabled) override;

  void SetupMenu(QAction *previous, QAction *play, QAction *stop, QAction *stop_after, QAction *next, QAction *mute, QAction *love, QAction *quit) override;
  void ShowPopup(const QString &summary, const QString &message, const int timeout) override;

  bool MuteEnabled() const override;
  void SetMuteEnabled(const bool enabled) override;
  void MuteButtonStateChanged(const bool value) override;

  void SetPlaying(const bool enable_play_pause) override;
  void SetPaused() override;
  void SetStopped() override;

  void SetNowPlaying(const Song &song, const QUrl &url) override;
  void ClearNowPlaying() override;

  void SetProgress(const int percentage) override;

  void LoveVisibilityChanged(const bool value) override;
  void LoveStateChanged(const bool value) override;

 private:
  void SetupMenuItem(QAction *action);
  void UpdateIcon();

 private Q_SLOTS:
  void ActionChanged();

 private:
  ScopedPtr<MacSystemTrayIconPrivate> p_;

  QPixmap normal_icon_;
  QPixmap grey_icon_;
  QPixmap playing_icon_;
  QPixmap paused_icon_;
  QPixmap current_state_icon_;
  bool trayicon_progress_;
  int song_progress_;
  Q_DISABLE_COPY(MacSystemTrayIcon);
};

#endif  // MACSYSTEMTRAYICON_H
