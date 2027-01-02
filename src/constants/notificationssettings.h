/*
 * Strawberry Music Player
 * Copyright 2024-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef NOTIFICATIONSSETTINGS_H
#define NOTIFICATIONSSETTINGS_H

#include <QtGlobal>
#include <QRgb>

namespace OSDSettings {

constexpr char kSettingsGroup[] = "OSD";

constexpr char kType[] = "behaviour";

enum class Type {
  Disabled = 0,
  Native,
  TrayPopup,
  Pretty
};

constexpr char kTimeout[] = "timeout";
constexpr char kShowOnVolumeChange[] = "show_on_volume_change";
constexpr char kShowOnPlayModeChange[] = "show_on_play_mode_change";
constexpr char kShowOnPausePlayback[] = "show_on_pause_playback";
constexpr char kShowOnResumePlayback[] = "show_on_resume_playback";
constexpr char kShowOnStreamTitleChange[] = "show_on_stream_title_change";
constexpr char kShowArt[] = "show_art";
constexpr char kCustomTextEnabled[] = "custom_text_enabled";
constexpr char kCustomText1[] = "custom_text1";
constexpr char kCustomText2[] = "custom_text2";

constexpr Type kDefaultType = Type::Native;
constexpr int kDefaultTimeout = 5000;
constexpr bool kDefaultShowOnVolumeChange = false;
constexpr bool kDefaultShowOnPlayModeChange = true;
constexpr bool kDefaultShowOnPausePlayback = true;
constexpr bool kDefaultShowOnResumePlayback = false;
constexpr bool kDefaultShowOnStreamTitleChange = true;
constexpr bool kDefaultShowArt = true;
constexpr bool kDefaultCustomTextEnabled = false;

}  // namespace OSDSettings

namespace OSDPrettySettings {

constexpr char kSettingsGroup[] = "OSDPretty";

constexpr char kForegroundColor[] = "foreground_color";
constexpr char kBackgroundColor[] = "background_color";
constexpr char kBackgroundAlbumCoverColor[] = "background_album_cover_color";
constexpr char kBackgroundOpacity[] = "background_opacity";
constexpr char kPopupScreen[] = "popup_screen";
constexpr char kPopupPos[] = "popup_pos";
constexpr char kFont[] = "font";
constexpr char kDisableDuration[] = "disable_duration";
constexpr char kFading[] = "fading";

constexpr QRgb kPresetBlue = qRgb(102, 150, 227);
constexpr QRgb kPresetRed = qRgb(202, 22, 16);

constexpr QRgb kDefaultForegroundColor = 0;
constexpr QRgb kDefaultBackgroundColor = kPresetBlue;
constexpr double kDefaultBackgroundOpacity = 0.85;
constexpr char kDefaultFont[] = "Verdana,9,-1,5,50,0,0,0,0,0";
constexpr bool kDefaultDisableDuration = false;
#ifdef Q_OS_WIN32
constexpr bool kDefaultFading = true;
#else
constexpr bool kDefaultFading = false;
#endif

}  // namespace OSDPrettySettings

namespace DiscordRPCSettings {

enum class StatusDisplayType {
  App = 0,
  Artist,
  Song
};

constexpr char kSettingsGroup[] = "DiscordRPC";
constexpr char kEnabled[] = "enabled";
constexpr char kStatusDisplayType[] = "status_display_type";

constexpr bool kDefaultEnabled = false;
constexpr StatusDisplayType kDefaultStatusDisplayType = StatusDisplayType::App;

}  // namespace DiscordRPCSettings

#endif  // NOTIFICATIONSSETTINGS_H
