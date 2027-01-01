/*
 * Strawberry Music Player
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
#include <QList>
#include <QString>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "lyricsprovider.h"

// synced_lyrics is whether the provider can return synchronized lyrics, only those providers are used when searching for synchronized lyrics.
LyricsProvider::LyricsProvider(const QString &name, const bool enabled, const bool authentication_required, const bool synced_lyrics, const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : HttpBaseRequest(network, parent), network_(network), name_(name), enabled_(enabled), order_(0), authentication_required_(authentication_required), synced_lyrics_(synced_lyrics) {}

// The search is started from the event loop, unless it's canceled before that.
bool LyricsProvider::StartSearchAsync(const int id, const LyricsSearchRequest &request) {

  queued_searches_.insert(id);
  QMetaObject::invokeMethod(this, [this, id, request]() {
    if (queued_searches_.remove(id)) StartSearch(id, request);
  }, Qt::QueuedConnection);

  return true;

}

// Aborts the requests of the search, SearchFinished isn't emitted for them.
void LyricsProvider::CancelSearch(const int id) {

  queued_searches_.remove(id);

  const QList<QNetworkReply*> replies = search_replies_.values(id);
  search_replies_.remove(id);
  for (QNetworkReply *reply : replies) {
    if (!replies_.removeOne(reply)) continue;
    QObject::disconnect(reply, nullptr, this, nullptr);
    reply->abort();
    reply->deleteLater();
  }

}

// Providers must add the replies of a search, so they are aborted when the search is canceled.
void LyricsProvider::AddSearchReply(const int id, QNetworkReply *reply) {

  search_replies_.insert(id, reply);
  QObject::connect(reply, &QNetworkReply::finished, this, [this, id, reply]() { search_replies_.remove(id, reply); });

}
