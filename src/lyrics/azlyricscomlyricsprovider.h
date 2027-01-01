/*
 * Strawberry Music Player
 * Copyright 2023-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef AZLYRICSCOMLYRICSPROVIDER_H
#define AZLYRICSCOMLYRICSPROVIDER_H

#include <QtGlobal>
#include <QObject>
#include <QString>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "htmllyricsprovider.h"
#include "lyricssearchrequest.h"

class AzLyricsComLyricsProvider : public HtmlLyricsProvider {
  Q_OBJECT

 public:
  explicit AzLyricsComLyricsProvider(const SharedPtr<NetworkAccessManager> network, QObject *parent = nullptr);

 protected:
  QUrl Url(const LyricsSearchRequest &request) override;

  bool UseFakeUserAgent() const override { return true; }

 private:
  static QString ArtistFixup(const QString &artist);
  static QString StringFixup(const QString &text);
};

#endif  // AZLYRICSCOMLYRICSPROVIDER_H
