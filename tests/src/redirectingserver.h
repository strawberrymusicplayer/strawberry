/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef REDIRECTINGSERVER_H
#define REDIRECTINGSERVER_H

#include <QByteArray>
#include <QByteArrayList>
#include <QHostAddress>
#include <QObject>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrl>

using namespace Qt::Literals::StringLiterals;

class RedirectingServer {
 public:
  RedirectingServer() {
    QObject::connect(&server_, &QTcpServer::newConnection, &server_, [this]() {
      while (QTcpSocket *socket = server_.nextPendingConnection()) {
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket]() { ReadyRead(socket); });
      }
    });
  }

  bool Listen() { return server_.listen(QHostAddress::LocalHost); }
  QUrl Url(const QString &path) const { return QUrl(u"http://127.0.0.1:%1%2"_s.arg(server_.serverPort()).arg(path)); }
  void set_reply(const QByteArray &reply) { reply_ = reply; }
  void set_raw_response(const QByteArray &raw_response) { raw_response_ = raw_response; }
  void set_redirect_url(const QUrl &redirect_url) { redirect_url_ = redirect_url; }
  const QByteArrayList &requests() const { return requests_; }

 private:
  void ReadyRead(QTcpSocket *socket) {
    QByteArray data = socket->property("data").toByteArray() + socket->readAll();
    if (!data.contains("\r\n\r\n")) {
      socket->setProperty("data", data);
      return;
    }
    socket->setProperty("data", QByteArray());
    requests_ << data;
    if (!raw_response_.isEmpty()) {
      socket->write(raw_response_);
    }
    else if (!data.contains(" /target ")) {
      socket->write("HTTP/1.1 302 Found\r\nLocation: " + redirect_url_.toEncoded() + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    }
    else {
      socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(reply_.size()) + "\r\nConnection: close\r\n\r\n" + reply_);
    }
    socket->disconnectFromHost();
  }

  QTcpServer server_;
  QUrl redirect_url_;
  QByteArray reply_ = "ok";
  QByteArray raw_response_;
  QByteArrayList requests_;
};

#endif  // REDIRECTINGSERVER_H
