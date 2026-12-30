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

#ifndef GLOBALSHORTCUTSSETTINGS_H
#define GLOBALSHORTCUTSSETTINGS_H

namespace GlobalShortcutsSettings {

constexpr char kSettingsGroup[] = "GlobalShortcuts";
constexpr char kUseKGlobalAccel[] = "use_kglobalaccel";
constexpr char kUseX11[] = "use_x11";
constexpr char kKGlobalAccelRegisteredGroup[] = "KGlobalAccelRegistered";
constexpr char kKGlobalAccelChanged[] = "KGlobalAccelChanged";
constexpr char kKGlobalAccelPendingReleasesGroup[] = "KGlobalAccelPendingReleases";
constexpr char kChangeOrder[] = "ChangeOrder";

constexpr bool kDefaultUseKGlobalAccel = true;
constexpr bool kDefaultUseX11 = false;

}  // namespace GlobalShortcutsSettings

#endif  // GLOBALSHORTCUTSSETTINGS_H
