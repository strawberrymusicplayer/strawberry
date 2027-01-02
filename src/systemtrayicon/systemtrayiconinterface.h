/*
 * Strawberry Music Player
 * Copyright 2027, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef SYSTEMTRAYICONINTERFACE_H
#define SYSTEMTRAYICONINTERFACE_H

#include <QObject>
#include <QString>
#include <QUrl>

class QAction;

class Song;

class SystemTrayIconInterface : public QObject {
  Q_OBJECT

 public:
  explicit SystemTrayIconInterface(QObject *parent = nullptr);

  virtual bool IsSystemTrayAvailable() const = 0;

  virtual bool isVisible() const = 0;
  virtual void setVisible(const bool visible) = 0;

  virtual void SetTrayiconProgress(const bool enabled) = 0;

  virtual void SetupMenu(QAction *previous, QAction *play, QAction *stop, QAction *stop_after, QAction *next, QAction *mute, QAction *love, QAction *quit) = 0;
  virtual void ShowPopup(const QString &summary, const QString &message, const int timeout) = 0;

  virtual void SetPlaying(const bool enable_play_pause) = 0;
  virtual void SetPaused() = 0;
  virtual void SetStopped() = 0;
  virtual void SetProgress(const int percentage) = 0;
  virtual void SetNowPlaying(const Song &song, const QUrl &url) = 0;
  virtual void ClearNowPlaying() = 0;

  virtual bool MuteEnabled() const = 0;
  virtual void SetMuteEnabled(const bool enabled) = 0;
  virtual void MuteButtonStateChanged(const bool value) = 0;

  virtual void LoveVisibilityChanged(const bool value) = 0;
  virtual void LoveStateChanged(const bool value) = 0;

 Q_SIGNALS:
  void ShowHide();
  void PlayPause();
};

#endif  // SYSTEMTRAYICONINTERFACE_H
