/*
 * Strawberry Music Player
 * Copyright 2024-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef LETRASLYRICSPROVIDER_H
#define LETRASLYRICSPROVIDER_H

#include <QString>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "htmllyricsprovider.h"
#include "lyricssearchrequest.h"

class QNetworkReply;

class LetrasLyricsProvider : public HtmlLyricsProvider {
  Q_OBJECT

 public:
  explicit LetrasLyricsProvider(const SharedPtr<NetworkAccessManager> network, QObject *parent = nullptr);

  static QString PageTrackName(const QString &content);

  static bool TitleMatches(const QString &requested_title, const QString &page_title);

 protected:
  QUrl Url(const LyricsSearchRequest &request) override;

  bool UseFakeUserAgent() const override { return true; }

 protected Q_SLOTS:
  void StartSearch(const int id, const LyricsSearchRequest &request) override;
  void HandleLyricsReply(QNetworkReply *reply, const int id, const LyricsSearchRequest &request) override;

 private:
  static QString StringFixup(const QString &text);
};

#endif  // LETRASLYRICSPROVIDER_H
