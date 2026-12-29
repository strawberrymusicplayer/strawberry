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

#ifndef OSDBASE_H
#define OSDBASE_H

#include "config.h"

#include <QtGlobal>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QImage>
#include <QColor>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "playlist/playlistsequence.h"
#include "constants/notificationssettings.h"

class OSDPretty;
class SystemTrayIcon;

class OSDBase : public QObject {
  Q_OBJECT

 public:
  explicit OSDBase(const SharedPtr<SystemTrayIcon> tray_icon, QObject *parent = nullptr);
  ~OSDBase() override;

  QColor album_cover_color() const;

  int timeout_msec() const { return timeout_msec_; }
  void SetPrettyOSDToggleMode(bool toggle);

  OSDSettings::Type GetSupportedType() const;
  bool IsTypeSupported(const OSDSettings::Type type) const;
  virtual bool SupportsNativeNotifications() const;
  virtual bool SupportsTrayPopups() const;
  virtual bool SupportsOSDPretty() const;
  virtual bool NativeNotificationsSupportMarkup() const;

 public Q_SLOTS:
  void ReloadSettings();

  void SongChanged(const Song &song);
  void Paused();
  void Resumed();
  void Stopped();
  void StopAfterToggle(const bool stop);
  void PlaylistFinished();
  void VolumeChanged(const uint value);
  void MuteChanged(const bool mute);
  void RepeatModeChanged(const PlaylistSequence::RepeatMode mode);
  void ShuffleModeChanged(const PlaylistSequence::ShuffleMode mode);

  void ReshowCurrentSong();

  void ShowPreview(const OSDSettings::Type type, const QString &line1, const QString &line2, const Song &song);

  void AlbumCoverLoaded(const Song &song, const QUrl &cover_url, const QImage &image);
  void SetAlbumCoverColor(const QColor &color);

 Q_SIGNALS:
  void AlbumCoverColorChanged(const QColor &color);

 protected:
  void UpdateType();

 private:
  enum class MessageType {
    Summary,
    Message
  };
  void ReloadPrettyOSDSettings();
  void ShowPlaying(const Song &song, const QUrl &cover_url, const QImage &image, const bool preview = false);
  void ShowMessage(const QString &summary, const QString &message = QString(), const QString &icon = QStringLiteral("strawberry"), const QImage &image = QImage());
  QString ReplaceMessage(const MessageType type, const QString &message, const Song &song);
  // Returns the type of notification the next message is shown with, which is used to escape the message for it.
  OSDSettings::Type ShownType() const;
  // Returns the summary for the song, the custom text or "artist - title", escaped for the type of notification it's shown with.
  QString SongSummary(const Song &song);
  // Returns the message escaped for the type of notification it's shown with, the message is shown as HTML by the pretty OSD and by D-Bus notifications.
  QString EscapeMessage(const QString &message) const;
  virtual void ShowMessageNative(const QString &summary, const QString &message, const QString &icon = QString(), const QImage &image = QImage());

 private:
  const SharedPtr<SystemTrayIcon> tray_icon_;
  OSDPretty *pretty_popup_;

  int timeout_msec_;
  OSDSettings::Type configured_type_;
  OSDSettings::Type type_;
  bool show_on_volume_change_;
  bool show_art_;
  bool show_on_play_mode_change_;
  bool show_on_pause_;
  bool show_on_resume_;
  bool show_on_stream_title_change_;
  bool use_custom_text_;
  QString custom_text1_;
  QString custom_text2_;

  bool force_show_next_;
  bool ignore_next_stopped_;
  bool playing_;

  Song song_playing_;
  Song last_song_;
  QUrl last_image_uri_;
  QImage last_image_;
};

#endif  // OSDBASE_H
