/*
 * Strawberry Music Player
 * Copyright 2026, Strawberry Music Player contributors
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


#ifndef JELLYFINFAVORITEREQUEST_H
#define JELLYFINFAVORITEREQUEST_H

#include "config.h"

#include <QList>
#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>

#include "includes/shared_ptr.h"
#include "jellyfinbaserequest.h"
#include "jellyfinservice.h"

class QNetworkReply;
class NetworkAccessManager;

class JellyfinFavoriteRequest : public JellyfinBaseRequest {
  Q_OBJECT

 public:
  explicit JellyfinFavoriteRequest(JellyfinService *service, const SharedPtr<NetworkAccessManager> network, QObject *parent = nullptr);

  void SendChanges(const JellyfinFavoriteChangeList &changes);

  void Clear();

 Q_SIGNALS:
  void FavoritesChanged(const int catalog, const QString &error);
  void FavoritesUnauthorized(const QString &access_token, const JellyfinFavoriteChangeList &changes);

 private:
  void SendChange(const JellyfinFavoriteChange &change);
  void ReplyReceived(QNetworkReply *reply, const JellyfinFavoriteChange &change);

  QHash<int, int> requests_active_;
  QHash<int, QStringList> errors_;
  QSet<QString> items_in_flight_;
  JellyfinFavoriteChangeList waiting_changes_;
  QString unauthorized_access_token_;
  JellyfinFavoriteChangeList unauthorized_changes_;
};

#endif  // JELLYFINFAVORITEREQUEST_H
