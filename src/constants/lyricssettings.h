/*
 * Strawberry Music Player
 * Copyright 2024, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef LYRICSSETTINGS_H
#define LYRICSSETTINGS_H

namespace LyricsSettings {

constexpr char kSettingsGroup[] = "Lyrics";
constexpr char kProviders[] = "providers";

constexpr char kTranslation[] = "translation_enable";
constexpr char kTranslationService[] = "translation_service";
constexpr char kTranslationLanguage[] = "translation_language";
constexpr char kTranslationDeepLApiKey[] = "translation_deepl_api_key";

constexpr char kTranslationReplace[] = "translation_replace";
constexpr char kTranslationIgnoredLanguages[] = "translation_ignored_languages";

constexpr char kTranslationStorage[] = "translation_storage";
constexpr char kTranslationCacheSize[] = "translation_cache_size";

constexpr char kTranslationStorageNone[] = "none";
constexpr char kTranslationStorageCache[] = "cache";
constexpr char kTranslationStorageTags[] = "tags";
constexpr char kTranslationStorageLrc[] = "lrc";

constexpr char kTranslationServiceGoogle[] = "google";
constexpr char kTranslationServiceDeepL[] = "deepl";

constexpr bool kDefaultTranslation = false;
constexpr bool kDefaultTranslationReplace = false;
constexpr int kDefaultTranslationCacheSize = 50;  // MiB

}  // namespace LyricsSettings

#endif  // LYRICSSETTINGS_H
