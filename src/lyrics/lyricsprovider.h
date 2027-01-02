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

#ifndef LYRICSPROVIDER_H
#define LYRICSPROVIDER_H

#include "config.h"

#include <QtGlobal>
#include <QObject>
#include <QList>
#include <QSet>
#include <QMultiHash>
#include <QVariant>
#include <QString>
#include <QRegularExpression>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "network/httpbaserequest.h"
#include "lyricssearchrequest.h"
#include "lyricssearchresult.h"

class QNetworkReply;

class LyricsProvider : public HttpBaseRequest {
  Q_OBJECT

 public:
  explicit LyricsProvider(const QString &name, const bool enabled, const bool authentication_required, const bool synced_lyrics, const SharedPtr<NetworkAccessManager> network, QObject *parent);

  QString name() const { return name_; }
  bool is_enabled() const { return enabled_; }
  int order() const { return order_; }

  void set_enabled(const bool enabled) { enabled_ = enabled; }
  void set_order(const int order) { order_ = order; }

  virtual QString service_name() const override { return name_; }
  virtual bool has_compiled_api_credentials() const { return false; }
  virtual bool supports_custom_api_credentials() const { return false; }
  virtual bool api_credentials_use_secret() const { return true; }
  virtual QString api_credentials_id_label() const { return tr("Client ID"); }
  virtual QString api_credentials_secret_label() const { return tr("Client secret"); }
  virtual QString api_credentials_settings_group() const { return QString(); }
  virtual QString api_credentials_use_custom_key() const { return QStringLiteral("use_custom_api_credentials"); }
  virtual QString api_credentials_id_key() const { return QStringLiteral("client_id"); }
  virtual QString api_credentials_secret_key() const { return QStringLiteral("client_secret"); }
  virtual bool authentication_required() const override { return authentication_required_; }
  bool synced_lyrics() const { return synced_lyrics_; }
  virtual bool authenticated() const override { return false; }
  virtual bool use_authorization_header() const override { return authentication_required_; }
  virtual QByteArray authorization_header() const override { return QByteArray(); }

  virtual bool StartSearchAsync(const int id, const LyricsSearchRequest &request);
  virtual void CancelSearch(const int id);
  virtual void Authenticate() {}
  virtual void ClearSession() {}

  virtual void ReloadSettings() {}

  static bool TextMatches(const QString &a, const QString &b);
  static bool TitleMatches(const QString &requested_title, const QString &title);

 protected Q_SLOTS:
  virtual void StartSearch(const int id, const LyricsSearchRequest &request) = 0;

 Q_SIGNALS:
  void AuthenticationComplete(const bool success, const QString &error = QString());
  void AuthenticationSuccess();
  void AuthenticationFailure(const QString &error);
  void SearchFinished(const int id, const LyricsSearchResults &results = LyricsSearchResults());

 protected:
  void AddSearchReply(const int id, QNetworkReply *reply);

  static QString TextSlug(const QString &text);
  static bool RemoveTrailingQualifier(QString &title);
  static QString RemoveGuestArtists(const QString &text);
  static QString ShortTitle(const QString &title);
  static QString PartNumber(const QString &title);
  static QString NormalizePart(const QString &title);

 protected:
  const SharedPtr<NetworkAccessManager> network_;
  const QString name_;
  bool enabled_;
  int order_;
  const bool authentication_required_;
  const bool synced_lyrics_;

 private:
  QSet<int> queued_searches_;
  QMultiHash<int, QNetworkReply*> search_replies_;

  Q_DISABLE_COPY_MOVE(LyricsProvider)
};

#endif  // LYRICSPROVIDER_H
