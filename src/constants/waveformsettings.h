/*
 * Strawberry Music Player
 * Copyright 2026, Strawberry contributors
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

#ifndef WAVEFORMSETTINGS_H
#define WAVEFORMSETTINGS_H

namespace WaveformSettings {

constexpr char kSettingsGroup[] = "Waveform";

constexpr char kColor[] = "color";
constexpr char kAlbumCoverColor[] = "album_cover_color";
constexpr char kSave[] = "save";

constexpr bool kDefaultSave = false;

}  // namespace WaveformSettings

#endif  // WAVEFORMSETTINGS_H
