/*
 * Strawberry Music Player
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

#include "config.h"

#include <QString>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "lyricsprovider.h"

// synced_lyrics is whether the provider can return synchronized lyrics, only those providers are used when searching for synchronized lyrics.
LyricsProvider::LyricsProvider(const QString &name, const bool enabled, const bool authentication_required, const bool synced_lyrics, const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : HttpBaseRequest(network, parent), network_(network), name_(name), enabled_(enabled), order_(0), authentication_required_(authentication_required), synced_lyrics_(synced_lyrics) {}

bool LyricsProvider::StartSearchAsync(const int id, const LyricsSearchRequest &request) {

  QMetaObject::invokeMethod(this, "StartSearch", Qt::QueuedConnection, Q_ARG(int, id), Q_ARG(LyricsSearchRequest, request));

  return true;

}
