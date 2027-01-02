/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef ACOUSTIDCLIENT_H
#define ACOUSTIDCLIENT_H

#include "config.h"

#include <QObject>
#include <QMap>
#include <QQueue>
#include <QByteArray>
#include <QString>
#include <QStringList>

#include "includes/shared_ptr.h"

class QNetworkReply;
class QTimer;
class NetworkAccessManager;
class NetworkTimeouts;

class AcoustidClient : public QObject {
  Q_OBJECT

 public:
  explicit AcoustidClient(SharedPtr<NetworkAccessManager> network, QObject *parent = nullptr);
  ~AcoustidClient() override;

  static bool HasCompiledApiKey();

  void SetTimeout(const int msec);

  bool Start(const int id, const QString &fingerprint, const int duration_msec, QString &error);

  void Cancel(const int id);

  void CancelAll();

 Q_SIGNALS:
  void Finished(const int id, const QStringList &mbid_list, const QString &error = QString());

 private Q_SLOTS:
  void FlushRequests();
  void RequestFinished(QNetworkReply *reply, const int id, const QStringList &secrets);

 private:
  SharedPtr<NetworkAccessManager> network_;
  NetworkTimeouts *timeouts_;
  struct PendingRequest {
    int id;
    QByteArray data;
    QStringList secrets;
  };
  QQueue<PendingRequest> pending_requests_;
  QTimer *timer_flush_requests_;
  QMap<int, QNetworkReply*> requests_;
};

#endif  // ACOUSTIDCLIENT_H
