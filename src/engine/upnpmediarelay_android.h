// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef UPNPMEDIARELAY_ANDROID_H
#define UPNPMEDIARELAY_ANDROID_H

#include <QByteArray>
#include <QHostAddress>
#include <QString>
#include <QTcpServer>
#include <QUrl>

class QTcpSocket;

// QFile access can block on a NAS; run this server on a dedicated thread.
class UpnpMediaRelay : public QTcpServer {
  Q_OBJECT

 public:
  explicit UpnpMediaRelay(QObject *parent = nullptr);

  bool Start(const QString &filename, const QByteArray &content_type, const QHostAddress &local_address, const QHostAddress &receiver_address, QString *error);
  void Stop();
  QUrl url() const;

 Q_SIGNALS:
  void Error(const QString &message);

 private:
  void AcceptConnections();

  QString filename_;
  QByteArray content_type_;
  QByteArray path_;
  QHostAddress local_address_;
  QHostAddress receiver_address_;
};

#endif  // UPNPMEDIARELAY_ANDROID_H
