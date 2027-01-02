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

#include "config.h"

#include <QObject>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QString>
#include <QStringList>
#include <QImage>

#include "osdbase.h"
#include "osdpretty.h"

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "settings/settings.h"
#include "systemtrayicon/systemtrayiconinterface.h"
#include "utilities/strutils.h"
#include "constants/notificationssettings.h"
#include "widgets/expliciticon.h"

using namespace Qt::Literals::StringLiterals;

OSDBase::OSDBase(const SharedPtr<SystemTrayIconInterface> tray_icon, QObject *parent)
    : QObject(parent),
      tray_icon_(tray_icon),
      pretty_popup_(new OSDPretty(OSDPretty::Mode::Popup)),
      timeout_msec_(OSDSettings::kDefaultTimeout),
      type_(OSDSettings::kDefaultType),
      show_on_volume_change_(OSDSettings::kDefaultShowOnVolumeChange),
      show_art_(OSDSettings::kDefaultShowArt),
      show_on_play_mode_change_(OSDSettings::kDefaultShowOnPlayModeChange),
      show_on_pause_(OSDSettings::kDefaultShowOnPausePlayback),
      show_on_resume_(OSDSettings::kDefaultShowOnResumePlayback),
      show_on_stream_title_change_(OSDSettings::kDefaultShowOnStreamTitleChange),
      use_custom_text_(OSDSettings::kDefaultCustomTextEnabled),
      show_explicit_(false),
      force_show_next_(false),
      ignore_next_stopped_(false),
      playing_(false) {}

OSDBase::~OSDBase() {
  delete pretty_popup_;
}

void OSDBase::ReloadSettings() {

  Settings s;
  s.beginGroup(OSDSettings::kSettingsGroup);
  type_ = static_cast<OSDSettings::Type>(s.value(OSDSettings::kType, static_cast<int>(OSDSettings::kDefaultType)).toInt());
  timeout_msec_ = s.value(OSDSettings::kTimeout, OSDSettings::kDefaultTimeout).toInt();
  show_on_volume_change_ = s.value(OSDSettings::kShowOnVolumeChange, OSDSettings::kDefaultShowOnVolumeChange).toBool();
  show_art_ = s.value(OSDSettings::kShowArt, OSDSettings::kDefaultShowArt).toBool();
  show_on_play_mode_change_ = s.value(OSDSettings::kShowOnPlayModeChange, OSDSettings::kDefaultShowOnPlayModeChange).toBool();
  show_on_pause_ = s.value(OSDSettings::kShowOnPausePlayback, OSDSettings::kDefaultShowOnPausePlayback).toBool();
  show_on_resume_ = s.value(OSDSettings::kShowOnResumePlayback, OSDSettings::kDefaultShowOnResumePlayback).toBool();
  show_on_stream_title_change_ = s.value(OSDSettings::kShowOnStreamTitleChange, OSDSettings::kDefaultShowOnStreamTitleChange).toBool();
  use_custom_text_ = s.value(OSDSettings::kCustomTextEnabled, OSDSettings::kDefaultCustomTextEnabled).toBool();
  custom_text1_ = s.value(OSDSettings::kCustomText1).toString();
  custom_text2_ = s.value(OSDSettings::kCustomText2).toString();
  s.endGroup();

  show_explicit_ = ExplicitIcon::IsEnabled();

  ReloadPrettyOSDSettings();

}

OSDSettings::Type OSDBase::GetSupportedType() const {

  if (SupportsNativeNotifications()) {
    return OSDSettings::Type::Native;
  }
  if (SupportsOSDPretty()) {
    return OSDSettings::Type::Pretty;
  }
  if (SupportsTrayPopups()) {
    return OSDSettings::Type::TrayPopup;
  }

  return OSDSettings::Type::Disabled;

}

bool OSDBase::IsTypeSupported(const OSDSettings::Type type) const {

  switch (type) {
    case OSDSettings::Type::Native:
      return SupportsNativeNotifications();
    case OSDSettings::Type::TrayPopup:
      return SupportsTrayPopups();
    case OSDSettings::Type::Pretty:
      return SupportsOSDPretty();
    case OSDSettings::Type::Disabled:
      return true;
  }

  return false;

}

// Reload just Pretty OSD settings, not everything
void OSDBase::ReloadPrettyOSDSettings() {

  pretty_popup_->set_popup_duration(timeout_msec_);
  pretty_popup_->ReloadSettings();

}

void OSDBase::ReshowCurrentSong() {

  // The pretty OSD is shown for this message also when notifications are disabled.
  // The flag is only used for this message, it's not used by the other types of notifications, so it would otherwise still be set for a later message.
  force_show_next_ = true;
  ShowPlaying(song_playing_, last_image_uri_, last_image_);
  force_show_next_ = false;

}

// The playing song is shown instead of the song the cover was loaded for, since it can have been edited while the cover was loaded.
void OSDBase::AlbumCoverLoaded(const Song &song, const QUrl &cover_url, const QImage &image) {

  if (song != song_playing_) return;

  // Radio streams can update the title every few seconds while the same stream keeps playing.
  const bool radio_stream_metadata_change = song.is_radio() && last_song_.is_radio() && last_song_.is_valid() && song.url() == last_song_.url();

  last_song_ = song;
  last_image_ = image;
  last_image_uri_ = cover_url;

  if (radio_stream_metadata_change && !show_on_stream_title_change_) {
    if (tray_icon_) tray_icon_->SetNowPlaying(song_playing_, cover_url);
  }
  else {
    ShowPlaying(song_playing_, cover_url, image);
  }

}

void OSDBase::ShowPlaying(const Song &song, const QUrl &cover_url, const QImage &image, const bool preview) {

  // Don't change tray icon details if it's a preview
  if (!preview && tray_icon_) tray_icon_->SetNowPlaying(song, cover_url);

  const QString summary = SongSummary(song);
  QString message;
  if (use_custom_text_) {
    // The custom text is escaped when the variables are replaced.
    message = ReplaceMessage(MessageType::Message, custom_text2_, song);
  }
  else {
    QStringList message_parts;
    if (!song.album().isEmpty()) {
      message_parts << song.album();
    }
    if (song.disc() > 0) {
      message_parts << tr("disc %1").arg(song.disc());
    }
    if (song.track() > 0) {
      message_parts << tr("track %1").arg(song.track());
    }
    message = EscapeMessage(message_parts.join(", "_L1));
  }

  if (show_art_) {
    ShowMessage(summary, message, u"notification-audio-play"_s, image);
  }
  else {
    ShowMessage(summary, message, u"notification-audio-play"_s, QImage());
  }

  // Reload the saved settings if they were changed for preview
  if (preview) {
    ReloadSettings();
  }

}

// The cover is loaded after the song changed, until then the cover of another song must not be shown with this song.
void OSDBase::SongChanged(const Song &song) {

  playing_ = true;
  song_playing_ = song;

  if (song != last_song_) {
    last_image_ = QImage();
    last_image_uri_.clear();
  }

}

// Only keeps the new metadata for the next notification, like an edited track number, it's not shown for a small change.
void OSDBase::SongMetadataChanged(const Song &song) {

  if (song != song_playing_) return;

  song_playing_ = song;

}

void OSDBase::Paused() {

  if (show_on_pause_) {
    const QString summary = SongSummary(song_playing_);
    const QString message = EscapeMessage(tr("Paused"));
    if (show_art_ && !last_image_.isNull()) {
      ShowMessage(summary, message, QString(), last_image_);
    }
    else {
      ShowMessage(summary, message);
    }
  }

}

void OSDBase::Resumed() {

  if (show_on_resume_) {
    ShowPlaying(song_playing_, last_image_uri_, last_image_);
  }

}

// The song is also cleared when the notification is not shown, otherwise the same radio stream is taken for a title change when it's started again.
void OSDBase::Stopped() {

  // The flag is also cleared when playback was already stopped, like after an error, otherwise it would hide the notification when playback is stopped the next time.
  const bool ignore_stopped = ignore_next_stopped_;
  ignore_next_stopped_ = false;

  if (!playing_) return;

  const Song song = song_playing_;
  const QImage image = last_image_;
  playing_ = false;
  song_playing_ = Song();
  last_song_ = Song();
  last_image_ = QImage();
  last_image_uri_.clear();

  if (tray_icon_) tray_icon_->ClearNowPlaying();
  if (ignore_stopped) return;

  const QString summary = SongSummary(song);
  const QString message = EscapeMessage(tr("Stopped"));
  if (show_art_ && !image.isNull()) {
    ShowMessage(summary, message, QString(), image);
  }
  else {
    ShowMessage(summary, message);
  }

}

void OSDBase::StopAfterToggle(const bool stop) {
  ShowMessage(QCoreApplication::applicationName(), tr("Stop playing after track: %1").arg(stop ? tr("On") : tr("Off")));
}

void OSDBase::PlaylistFinished() {

  // We get a PlaylistFinished followed by a Stopped from the player
  ignore_next_stopped_ = true;

  ShowMessage(QCoreApplication::applicationName(), tr("Playlist finished"));

}

void OSDBase::VolumeChanged(const uint value) {

  if (!show_on_volume_change_) return;

  ShowMessage(QCoreApplication::applicationName(), EscapeMessage(tr("Volume %1%").arg(value)));

}

void OSDBase::MuteChanged(const bool mute) {

  if (!show_on_volume_change_) return;

  ShowMessage(QCoreApplication::applicationName(), EscapeMessage(mute ? tr("Muted") : tr("Unmuted")));

}

void OSDBase::ShowMessage(const QString &summary, const QString &message, const QString &icon, const QImage &image) {

  // When notifications are disabled, only the notification forced with ReshowCurrentSong() is shown.
  if (type_ == OSDSettings::Type::Disabled && !pretty_popup_->toggle_mode() && !force_show_next_) return;

  switch (ShownType()) {
    case OSDSettings::Type::Native:
#ifdef Q_OS_WIN32
      Q_UNUSED(icon)
      [[fallthrough]];
#else
      if (image.isNull()) {
        ShowMessageNative(ExplicitIcon::ReplaceMarkerWithText(summary), ExplicitIcon::ReplaceMarkerWithText(message), icon, QImage());
      }
      else {
        ShowMessageNative(ExplicitIcon::ReplaceMarkerWithText(summary), ExplicitIcon::ReplaceMarkerWithText(message), QString(), image);
      }
      break;
#endif
    case OSDSettings::Type::TrayPopup:
#ifdef Q_OS_MACOS
      break;
#else
      if (tray_icon_) tray_icon_->ShowPopup(ExplicitIcon::ReplaceMarkerWithText(summary), ExplicitIcon::ReplaceMarkerWithText(message), timeout_msec_);
      break;
#endif
    case OSDSettings::Type::Disabled:
      break;
    case OSDSettings::Type::Pretty:
      pretty_popup_->ShowMessage(summary, message, image);
      break;
  }

}

void OSDBase::ShuffleModeChanged(const PlaylistSequence::ShuffleMode mode) {

  if (show_on_play_mode_change_) {
    QString current_mode = QString();
    switch (mode) {
      case PlaylistSequence::ShuffleMode::Off:         current_mode = tr("Don't shuffle");   break;
      case PlaylistSequence::ShuffleMode::All:         current_mode = tr("Shuffle all");     break;
      case PlaylistSequence::ShuffleMode::InsideAlbum: current_mode = tr("Shuffle tracks in this album"); break;
      case PlaylistSequence::ShuffleMode::Albums:      current_mode = tr("Shuffle albums");  break;
      case PlaylistSequence::ShuffleMode::Grouping:    current_mode = tr("Shuffle grouping"); break;
    }
    ShowMessage(QCoreApplication::applicationName(), current_mode);
  }

}

void OSDBase::RepeatModeChanged(const PlaylistSequence::RepeatMode mode) {

  if (show_on_play_mode_change_) {
    QString current_mode = QString();
    switch (mode) {
      case PlaylistSequence::RepeatMode::Off:      current_mode = tr("Don't repeat");   break;
      case PlaylistSequence::RepeatMode::Track:    current_mode = tr("Repeat track");   break;
      case PlaylistSequence::RepeatMode::Album:    current_mode = tr("Repeat album"); break;
      case PlaylistSequence::RepeatMode::Playlist: current_mode = tr("Repeat playlist"); break;
      case PlaylistSequence::RepeatMode::OneByOne: current_mode = tr("Stop after every track"); break;
      case PlaylistSequence::RepeatMode::Scan: current_mode = tr("Scan tracks"); break;
    }
    ShowMessage(QCoreApplication::applicationName(), current_mode);
  }

}

QString OSDBase::ReplaceMessage(const MessageType type, const QString &message, const Song &song) {

#if !defined(HAVE_DBUS) || defined(Q_OS_MACOS)
  Q_UNUSED(type)
#endif

  bool html_escaped = false;
  QString newline = ""_L1;

  // We need different strings depending on notification type
  switch (ShownType()) {
    case OSDSettings::Type::Native:
#if defined(Q_OS_MACOS)
      html_escaped = false;
      newline = QLatin1String("\n");
      break;
#elif defined(HAVE_DBUS)
      switch (type) {
        case MessageType::Summary:{
          html_escaped = false;
          newline = " "_L1;
          break;
        }
        case MessageType::Message:{
          // The message is plain text when the notification server doesn't support markup.
          html_escaped = NativeNotificationsSupportMarkup();
          newline = html_escaped ? "<br />"_L1 : "\n"_L1;
          break;
        }
      }
      break;
#elif defined(Q_OS_WIN32)
      [[fallthrough]];
#else
      // Other OSes doesn't support native notifications.
      qLog(Debug) << "Native notifications are not supported on this OS.";
      break;
#endif
    case OSDSettings::Type::TrayPopup:
      qLog(Debug) << "New line not supported by this notification type.";
      html_escaped = false;
      newline = " "_L1;
      break;
    case OSDSettings::Type::Disabled:  // When notifications are disabled, we force the PrettyOSD
    case OSDSettings::Type::Pretty:
      html_escaped = true;
      newline = "<br />"_L1;
      break;
  }

  return song.ReplaceMessage(show_explicit_ && song.is_explicit() ? ExplicitIcon::MarkTitleVariable(message) : message, newline, html_escaped ? Song::HtmlEscape::Yes : Song::HtmlEscape::No);

}

void OSDBase::ShowPreview(const OSDSettings::Type type, const QString &line1, const QString &line2, const Song &song) {

  type_ = type;
  custom_text1_ = line1;
  custom_text2_ = line2;
  if (!use_custom_text_) use_custom_text_ = true;

  // We want to reload the settings, but we can't do this here because the cover art loading is asynch
  ShowPlaying(song, QUrl(), QImage(), true);

}

// Returns the type of notification the next message is shown with, which is used to escape the message for it.
// What is supported can change while running, like when the system tray or the notification server is started later, so it's checked for each message.
OSDSettings::Type OSDBase::ShownType() const {

  // The pretty OSD is shown in toggle mode, which is only set when it's supported.
  if (pretty_popup_->toggle_mode()) {
    return OSDSettings::Type::Pretty;
  }

  // When notifications are disabled and the notification is forced, it's shown with the pretty OSD, or with another type of notification where the pretty OSD is not supported, see ShowMessage().
  if (type_ == OSDSettings::Type::Disabled) {
    return SupportsOSDPretty() ? OSDSettings::Type::Pretty : GetSupportedType();
  }

  return IsTypeSupported(type_) ? type_ : GetSupportedType();

}

// Returns the summary for the song, the custom text or "artist - title", escaped for the type of notification it's shown with.
QString OSDBase::SongSummary(const Song &song) {

  // The custom text is escaped when the variables are replaced.
  if (use_custom_text_) {
    return ReplaceMessage(MessageType::Summary, custom_text1_, song);
  }

  // The marker is replaced with the icon when the message is shown.
  QString summary = song.PrettyTitle();
  if (show_explicit_ && song.is_explicit()) summary.prepend(ExplicitIcon::Marker());
  if (!song.artist().isEmpty()) {
    summary = QStringLiteral("%1 - %2").arg(song.artist(), summary);
  }

  // The summary of D-Bus notifications is plain text, only the message can have markup.
  if (ShownType() == OSDSettings::Type::Pretty) {
    summary = summary.toHtmlEscaped();
  }

  return summary;

}

// Returns the message escaped for the type of notification it's shown with, the message is shown as HTML by the pretty OSD and by D-Bus notifications.
QString OSDBase::EscapeMessage(const QString &message) const {

  const OSDSettings::Type shown_type = ShownType();
  const bool html = shown_type == OSDSettings::Type::Pretty || (shown_type == OSDSettings::Type::Native && NativeNotificationsSupportMarkup());

  return html ? message.toHtmlEscaped() : message;

}

void OSDBase::SetPrettyOSDToggleMode(const bool toggle) {

  // The pretty OSD can't be shown where it's not supported, then the song is shown with the configured type of notification instead.
  if (toggle && !SupportsOSDPretty()) {
    qLog(Debug) << "The pretty OSD is not supported, it can't be toggled.";
    pretty_popup_->set_toggle_mode(false);
    return;
  }

  pretty_popup_->set_toggle_mode(toggle);

}

bool OSDBase::NativeNotificationsSupportMarkup() const { return false; }

bool OSDBase::SupportsNativeNotifications() const {

#ifdef Q_OS_WIN32
  return SupportsTrayPopups();
#else
  return false;
#endif

}

// The system tray only shows messages for a visible icon.
bool OSDBase::SupportsTrayPopups() const {
  return tray_icon_ && tray_icon_->isVisible() && tray_icon_->IsSystemTrayAvailable();
}

bool OSDBase::SupportsOSDPretty() const {

  // Wayland compositors don't let windows position themselves, there the OSD is shown as a layer shell surface, which not all compositors support.
  if (QGuiApplication::platformName().startsWith("wayland"_L1)) {
    return OSDPretty::IsLayerShellAvailable();
  }

  return true;

}

void OSDBase::ShowMessageNative(const QString &summary, const QString &message, const QString &icon, const QImage &image) {

  Q_UNUSED(summary)
  Q_UNUSED(message)
  Q_UNUSED(icon)
  Q_UNUSED(image)

  qLog(Warning) << "Native notifications are not supported on this OS.";

}
