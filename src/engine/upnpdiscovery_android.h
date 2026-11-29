// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef UPNPDISCOVERY_ANDROID_H
#define UPNPDISCOVERY_ANDROID_H

#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;
class QUdpSocket;

struct UpnpRenderer {
  QString name;
  QString udn;
  QHostAddress address;
  QHostAddress local_address;
  QUrl transport_url;
  QString transport_type;
  QUrl rendering_url;
  QString rendering_type;
};

class UpnpDiscovery : public QObject {
  Q_OBJECT

  friend class UpnpDiscoveryTest;

 public:
  explicit UpnpDiscovery(QObject *parent = nullptr);

  bool Start(QString *error);
  void Stop();

  static QUrl ResponseLocation(const QByteArray &datagram, const QHostAddress &sender);
  static bool ParseDescription(const QByteArray &xml, const QUrl &location, const QHostAddress &sender, UpnpRenderer *renderer);

 Q_SIGNALS:
  void RendererFound(const UpnpRenderer &renderer);
  void Finished();
  void Error(const QString &message);

 private:
  void ReadResponses(QUdpSocket *socket, const QHostAddress &local_address);
  void FetchDescription(const QUrl &location, const QHostAddress &sender, const QHostAddress &local_address);
  void FinishIfDone();

  QNetworkAccessManager *network_;
  QTimer *timer_;
  QList<QUdpSocket*> sockets_;
  QSet<QUrl> locations_;
  QSet<QString> devices_;
  QHash<QNetworkReply*, QByteArray> replies_;
  bool scanning_ = false;
  quint64 generation_ = 0;
};

#endif  // UPNPDISCOVERY_ANDROID_H
