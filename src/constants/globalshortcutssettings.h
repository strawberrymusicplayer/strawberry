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
// The shortcuts last registered with KGlobalAccel, in a group in kSettingsGroup.
constexpr char kKGlobalAccelRegisteredGroup[] = "KGlobalAccelRegistered";
// The shortcuts taken as changed in Strawberry until they're set in KGlobalAccel, in kSettingsGroup.
constexpr char kKGlobalAccelChanged[] = "KGlobalAccelChanged";
// The keys of the shortcuts set in KGlobalAccel which are still released from the other shortcuts, in a group in kSettingsGroup.
constexpr char kKGlobalAccelPendingReleasesGroup[] = "KGlobalAccelPendingReleases";
// The IDs of the shortcuts changed in the settings, the last changed is last, in kSettingsGroup.
constexpr char kChangeOrder[] = "ChangeOrder";

constexpr bool kDefaultUseKGlobalAccel = true;
constexpr bool kDefaultUseX11 = false;

}  // namespace GlobalShortcutsSettings

#endif  // GLOBALSHORTCUTSSETTINGS_H
