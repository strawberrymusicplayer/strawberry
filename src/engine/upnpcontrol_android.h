// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef UPNPCONTROL_ANDROID_H
#define UPNPCONTROL_ANDROID_H

#include <functional>

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QObject>
#include <QPair>
#include <QQueue>
#include <QString>
#include <QUrl>

#include "upnpdiscovery_android.h"

class QNetworkAccessManager;
class QNetworkReply;

class UpnpControl : public QObject {
  Q_OBJECT

 public:
  struct Result {
    bool success = false;
    QMap<QString, QString> values;
    QString error;
  };
  using Callback = std::function<void(const Result&)>;

  explicit UpnpControl(const UpnpRenderer &renderer, QObject *parent = nullptr);
  void SetUri(const QUrl &uri, Callback callback);
  void Play(Callback callback);
  void Pause(Callback callback);
  void Stop(Callback callback);
  void Seek(qint64 position_nanosec, Callback callback);
  void GetTransportInfo(Callback callback);
  void GetPositionInfo(Callback callback);
  void GetVolume(Callback callback);
  void SetVolume(uint volume, Callback callback);
  void GetMute(Callback callback);
  void SetMute(bool mute, Callback callback);
  void ClearPending();
  void Cancel();

 private:
  using Arguments = QList<QPair<QString, QString>>;
  struct Command {
    QUrl url;
    QString service;
    QString action;
    Arguments arguments;
    Callback callback;
  };

  void Enqueue(const QString &action, const Arguments &arguments, bool rendering, Callback callback);
  void Next();

  UpnpRenderer renderer_;
  QNetworkAccessManager *network_;
  QNetworkReply *reply_ = nullptr;
  QQueue<Command> commands_;
  quint64 generation_ = 0;
};

#endif  // UPNPCONTROL_ANDROID_H
