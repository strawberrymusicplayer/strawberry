// SPDX-License-Identifier: GPL-3.0-or-later

#include "upnpcontrol_android.h"

#include <algorithm>
#include <memory>
#include <utility>

#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QTimer>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

namespace {

constexpr int kRequestTimeoutMs = 5000;
constexpr qsizetype kMaxResponseSize = 128 * 1024;
constexpr int kMaxPendingCommands = 64;
constexpr qint64 kNanosecondsPerSecond = 1000000000;

bool ValidEndpoint(const QUrl &url, const QHostAddress &address) {
  QHostAddress host;
  return url.isValid() && url.scheme() == QStringLiteral("http") && url.userInfo().isEmpty() && url.fragment().isEmpty() &&
         host.setAddress(url.host()) && host == address && address.protocol() == QAbstractSocket::IPv4Protocol && !address.isNull();
}

QByteArray RequestBody(const QString &service, const QString &action, const QList<QPair<QString, QString>> &arguments) {
  QByteArray body;
  QXmlStreamWriter writer(&body);
  writer.writeStartDocument();
  writer.writeStartElement(QStringLiteral("s:Envelope"));
  writer.writeNamespace(QStringLiteral("http://schemas.xmlsoap.org/soap/envelope/"), QStringLiteral("s"));
  writer.writeAttribute(QStringLiteral("s:encodingStyle"), QStringLiteral("http://schemas.xmlsoap.org/soap/encoding/"));
  writer.writeStartElement(QStringLiteral("s:Body"));
  writer.writeStartElement(QStringLiteral("u:") + action);
  writer.writeNamespace(service, QStringLiteral("u"));
  for (const auto &argument : arguments) writer.writeTextElement(argument.first, argument.second);
  writer.writeEndElement();
  writer.writeEndElement();
  writer.writeEndElement();
  writer.writeEndDocument();
  return body;
}

bool ParseResponse(const QByteArray &body, const QString &service, const QString &action, QMap<QString, QString> *values, QString *fault_code) {
  if (body.size() > kMaxResponseSize) return false;
  QXmlStreamReader reader(body);
  bool found = false;
  bool body_found = false;
  const QString response_name = action + QStringLiteral("Response");
  const QString soap_namespace = QStringLiteral("http://schemas.xmlsoap.org/soap/envelope/");
  if (!reader.readNextStartElement() || reader.name() != QLatin1String("Envelope") || reader.namespaceUri() != soap_namespace) return false;
  while (reader.readNextStartElement()) {
    if (reader.name() != QLatin1String("Body") || reader.namespaceUri() != soap_namespace) {
      reader.skipCurrentElement();
      continue;
    }
    if (body_found) return false;
    body_found = true;
    while (reader.readNextStartElement()) {
      if (reader.name() == response_name && reader.namespaceUri() == service) {
        if (found) return false;
        found = true;
        while (reader.readNextStartElement()) {
          const QString name = reader.name().toString();
          if (values->contains(name)) return false;
          values->insert(name, reader.readElementText());
        }
      }
      else if (reader.name() == QLatin1String("Fault") && reader.namespaceUri() == soap_namespace) {
        while (!reader.atEnd()) {
          reader.readNext();
          if (reader.isEndElement() && reader.name() == QLatin1String("Fault") && reader.namespaceUri() == soap_namespace) break;
          if (reader.isStartElement() && reader.name() == QLatin1String("errorCode")) {
            const QString code = reader.readElementText().trimmed();
            bool ok = false;
            const uint number = code.toUInt(&ok);
            if (ok) *fault_code = QString::number(number);
          }
        }
      }
      else reader.skipCurrentElement();
    }
  }
  while (!reader.atEnd()) reader.readNext();
  return !reader.hasError() && found;
}

}  // namespace

UpnpControl::UpnpControl(const UpnpRenderer &renderer, QObject *parent)
    : QObject(parent), renderer_(renderer), network_(new QNetworkAccessManager(this)) {
  network_->setProxy(QNetworkProxy::NoProxy);
}

void UpnpControl::SetUri(const QUrl &uri, Callback callback) {
  if (!ValidEndpoint(uri, renderer_.local_address) || uri.hasQuery()) {
    if (callback) callback({false, {}, tr("The track cannot be safely served to the network player.")});
    return;
  }
  Enqueue(QStringLiteral("SetAVTransportURI"), {{QStringLiteral("InstanceID"), QStringLiteral("0")},
                                               {QStringLiteral("CurrentURI"), uri.toString(QUrl::FullyEncoded)},
                                               {QStringLiteral("CurrentURIMetaData"), QString()}}, false, std::move(callback));
}

void UpnpControl::Play(Callback callback) {
  Enqueue(QStringLiteral("Play"), {{QStringLiteral("InstanceID"), QStringLiteral("0")}, {QStringLiteral("Speed"), QStringLiteral("1")}}, false, std::move(callback));
}

void UpnpControl::Pause(Callback callback) {
  Enqueue(QStringLiteral("Pause"), {{QStringLiteral("InstanceID"), QStringLiteral("0")}}, false, std::move(callback));
}

void UpnpControl::Stop(Callback callback) {
  Enqueue(QStringLiteral("Stop"), {{QStringLiteral("InstanceID"), QStringLiteral("0")}}, false, std::move(callback));
}

void UpnpControl::Seek(const qint64 position_nanosec, Callback callback) {
  if (position_nanosec < 0) {
    if (callback) callback({false, {}, tr("Invalid network playback position.")});
    return;
  }
  const qint64 seconds = position_nanosec / kNanosecondsPerSecond;
  const QString time = QStringLiteral("%1:%2:%3").arg(seconds / 3600, 2, 10, QLatin1Char('0')).arg((seconds / 60) % 60, 2, 10, QLatin1Char('0')).arg(seconds % 60, 2, 10, QLatin1Char('0'));
  Enqueue(QStringLiteral("Seek"), {{QStringLiteral("InstanceID"), QStringLiteral("0")}, {QStringLiteral("Unit"), QStringLiteral("REL_TIME")},
                                   {QStringLiteral("Target"), time}}, false, std::move(callback));
}

void UpnpControl::GetTransportInfo(Callback callback) {
  Enqueue(QStringLiteral("GetTransportInfo"), {{QStringLiteral("InstanceID"), QStringLiteral("0")}}, false, std::move(callback));
}

void UpnpControl::GetPositionInfo(Callback callback) {
  Enqueue(QStringLiteral("GetPositionInfo"), {{QStringLiteral("InstanceID"), QStringLiteral("0")}}, false, std::move(callback));
}

void UpnpControl::GetVolume(Callback callback) {
  Enqueue(QStringLiteral("GetVolume"), {{QStringLiteral("InstanceID"), QStringLiteral("0")}, {QStringLiteral("Channel"), QStringLiteral("Master")}}, true, std::move(callback));
}

void UpnpControl::SetVolume(const uint volume, Callback callback) {
  if (volume > 100) {
    if (callback) callback({false, {}, tr("Invalid network player volume.")});
    return;
  }
  Enqueue(QStringLiteral("SetVolume"), {{QStringLiteral("InstanceID"), QStringLiteral("0")}, {QStringLiteral("Channel"), QStringLiteral("Master")},
                                        {QStringLiteral("DesiredVolume"), QString::number(volume)}}, true, std::move(callback));
}

void UpnpControl::GetMute(Callback callback) {
  Enqueue(QStringLiteral("GetMute"), {{QStringLiteral("InstanceID"), QStringLiteral("0")}, {QStringLiteral("Channel"), QStringLiteral("Master")}}, true, std::move(callback));
}

void UpnpControl::SetMute(const bool mute, Callback callback) {
  Enqueue(QStringLiteral("SetMute"), {{QStringLiteral("InstanceID"), QStringLiteral("0")}, {QStringLiteral("Channel"), QStringLiteral("Master")},
                                      {QStringLiteral("DesiredMute"), mute ? QStringLiteral("1") : QStringLiteral("0")}}, true, std::move(callback));
}

void UpnpControl::Cancel() {
  ++generation_;
  commands_.clear();
  if (reply_) {
    QNetworkReply *reply = reply_;
    reply_ = nullptr;
    reply->abort();
    reply->deleteLater();
  }
}

void UpnpControl::ClearPending() {
  ++generation_;
  commands_.clear();
}

void UpnpControl::Enqueue(const QString &action, const Arguments &arguments, const bool rendering, Callback callback) {
  const QUrl url = rendering ? renderer_.rendering_url : renderer_.transport_url;
  const QString service = rendering ? renderer_.rendering_type : renderer_.transport_type;
  const QString prefix = rendering ? QStringLiteral("urn:schemas-upnp-org:service:RenderingControl:") : QStringLiteral("urn:schemas-upnp-org:service:AVTransport:");
  const QString suffix = service.mid(prefix.size());
  bool version_ok = false;
  const uint version = suffix.toUInt(&version_ok);
  const bool digits_only = !suffix.isEmpty() && std::all_of(suffix.cbegin(), suffix.cend(), [](const QChar character) {
    return character >= u'0' && character <= u'9';
  });
  if (!ValidEndpoint(url, renderer_.address) || !service.startsWith(prefix) || !digits_only || !version_ok || version == 0) {
    if (callback) callback({false, {}, tr("The network player does not provide the required control service.")});
    return;
  }
  if (commands_.size() >= kMaxPendingCommands) {
    if (callback) callback({false, {}, tr("Too many pending network player commands.")});
    return;
  }
  commands_.enqueue({url, service, action, arguments, std::move(callback)});
  Next();
}

void UpnpControl::Next() {
  if (reply_ || commands_.isEmpty()) return;
  const Command command = commands_.dequeue();
  QNetworkRequest request(command.url);
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
  request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("text/xml; charset=\"utf-8\""));
  request.setRawHeader("SOAPACTION", ('"' + command.service.toUtf8() + '#' + command.action.toUtf8() + '"'));
  request.setTransferTimeout(kRequestTimeoutMs);
  QNetworkReply *reply = network_->post(request, RequestBody(command.service, command.action, command.arguments));
  reply_ = reply;
  reply->setReadBufferSize(kMaxResponseSize + 1);
  const auto data = std::make_shared<QByteArray>();
  const quint64 generation = generation_;
  QTimer::singleShot(kRequestTimeoutMs, reply, [reply]() { reply->abort(); });
  QObject::connect(reply, &QNetworkReply::readyRead, this, [reply, data]() {
    data->append(reply->readAll());
    if (data->size() > kMaxResponseSize) reply->abort();
  });
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, command, data, generation]() {
    if (reply != reply_) return;
    if (generation != generation_) {
      reply_ = nullptr;
      reply->deleteLater();
      Next();
      return;
    }
    data->append(reply->readAll());
    Result result;
    QString fault_code;
    const bool valid = ParseResponse(*data, command.service, command.action, &result.values, &fault_code);
    result.success = reply->error() == QNetworkReply::NoError && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200 && valid;
    if (!result.success) {
      result.values.clear();
      result.error = fault_code.isEmpty() ? tr("The network player did not accept the command.") : tr("The network player rejected the command (UPnP error %1).").arg(fault_code);
    }
    reply_ = nullptr;
    reply->deleteLater();
    const QPointer<UpnpControl> guard(this);
    if (command.callback) command.callback(result);
    if (guard && generation == generation_) Next();
  });
}
