// SPDX-License-Identifier: GPL-3.0-or-later

#include "upnpdiscovery_android.h"

#include <utility>
#include <QNetworkAccessManager>
#include <QNetworkAddressEntry>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUdpSocket>
#include <QXmlStreamReader>

namespace {

constexpr int kScanDurationMs = 5000;
constexpr int kRequestTimeoutMs = 5000;
constexpr qsizetype kMaxDatagramSize = 8192;
constexpr qsizetype kMaxDescriptionSize = 256 * 1024;
constexpr int kMaxDescriptions = 64;

bool ValidUrl(const QUrl &url, const QHostAddress &address) {
  QHostAddress host;
  return url.isValid() && url.scheme() == QStringLiteral("http") && url.userInfo().isEmpty() && url.fragment().isEmpty() &&
         host.setAddress(url.host()) && host == address && address.protocol() == QAbstractSocket::IPv4Protocol &&
         !address.isNull() && address != QHostAddress::AnyIPv4 && url.port(80) > 0;
}

struct DeviceDescription {
  QString type;
  QString name;
  QString udn;
  QString transport_type;
  QString transport_path;
  QString rendering_type;
  QString rendering_path;
};

bool ServiceType(const QString &type, const QString &prefix) {
  if (!type.startsWith(prefix)) return false;
  const QString version = type.mid(prefix.size());
  if (version.isEmpty()) return false;
  for (const QChar character : version) {
    if (character < u'0' || character > u'9') return false;
  }
  bool ok = false;
  const uint number = version.toUInt(&ok);
  return ok && number > 0;
}

void ReadService(QXmlStreamReader &reader, DeviceDescription *device) {
  QString type;
  QString control;
  while (reader.readNextStartElement()) {
    if (reader.name() == QLatin1String("serviceType")) type = reader.readElementText().trimmed();
    else if (reader.name() == QLatin1String("controlURL")) control = reader.readElementText().trimmed();
    else reader.skipCurrentElement();
  }
  if (ServiceType(type, QStringLiteral("urn:schemas-upnp-org:service:AVTransport:")) && !control.isEmpty()) {
    device->transport_type = type;
    device->transport_path = control;
  }
  else if (ServiceType(type, QStringLiteral("urn:schemas-upnp-org:service:RenderingControl:")) && !control.isEmpty()) {
    device->rendering_type = type;
    device->rendering_path = control;
  }
}

void ReadDevice(QXmlStreamReader &reader, QList<DeviceDescription> *devices, const int depth = 0) {
  if (depth >= 32) {
    reader.raiseError(QStringLiteral("Device description nesting limit exceeded"));
    return;
  }
  DeviceDescription device;
  while (reader.readNextStartElement()) {
    if (reader.name() == QLatin1String("deviceType")) device.type = reader.readElementText().trimmed();
    else if (reader.name() == QLatin1String("friendlyName")) device.name = reader.readElementText().trimmed();
    else if (reader.name() == QLatin1String("UDN")) device.udn = reader.readElementText().trimmed();
    else if (reader.name() == QLatin1String("serviceList")) {
      while (reader.readNextStartElement()) {
        if (reader.name() == QLatin1String("service")) ReadService(reader, &device);
        else reader.skipCurrentElement();
      }
    }
    else if (reader.name() == QLatin1String("deviceList")) {
      while (reader.readNextStartElement()) {
        if (reader.name() == QLatin1String("device")) ReadDevice(reader, devices, depth + 1);
        else reader.skipCurrentElement();
      }
    }
    else reader.skipCurrentElement();
  }
  devices->append(device);
}

}  // namespace

UpnpDiscovery::UpnpDiscovery(QObject *parent)
    : QObject(parent), network_(new QNetworkAccessManager(this)), timer_(new QTimer(this)) {
  network_->setProxy(QNetworkProxy::NoProxy);
  timer_->setSingleShot(true);
  QObject::connect(timer_, &QTimer::timeout, this, [this]() {
    scanning_ = false;
    for (QUdpSocket *socket : std::as_const(sockets_)) socket->deleteLater();
    sockets_.clear();
    FinishIfDone();
  });
}

bool UpnpDiscovery::Start(QString *error) {
  Stop();
  locations_.clear();
  devices_.clear();
  const QByteArray search = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 3\r\nST: urn:schemas-upnp-org:device:MediaRenderer:1\r\n\r\n";
  for (const QNetworkInterface &interface : QNetworkInterface::allInterfaces()) {
    if (!(interface.flags() & QNetworkInterface::IsUp) || !(interface.flags() & QNetworkInterface::IsRunning) ||
        !(interface.flags() & QNetworkInterface::CanMulticast) || (interface.flags() & QNetworkInterface::IsLoopBack)) continue;
    for (const QNetworkAddressEntry &entry : interface.addressEntries()) {
      const QHostAddress local = entry.ip();
      if (local.protocol() != QAbstractSocket::IPv4Protocol || local.isNull()) continue;
      auto *socket = new QUdpSocket(this);
      if (!socket->bind(local, 0)) {
        socket->deleteLater();
        continue;
      }
      socket->setMulticastInterface(interface);
      socket->setSocketOption(QAbstractSocket::MulticastTtlOption, 2);
      QObject::connect(socket, &QUdpSocket::readyRead, this, [this, socket, local]() { ReadResponses(socket, local); });
      if (socket->writeDatagram(search, QHostAddress(QStringLiteral("239.255.255.250")), 1900) != search.size()) {
        socket->deleteLater();
        continue;
      }
      sockets_.append(socket);
    }
  }
  if (sockets_.isEmpty()) {
    if (error) *error = tr("Could not start network player discovery. Check the network connection.");
    return false;
  }
  scanning_ = true;
  timer_->start(kScanDurationMs);
  if (error) error->clear();
  return true;
}

void UpnpDiscovery::Stop() {
  ++generation_;
  timer_->stop();
  scanning_ = false;
  for (QUdpSocket *socket : std::as_const(sockets_)) {
    socket->close();
    socket->deleteLater();
  }
  sockets_.clear();
  const auto pending = replies_.keys();
  replies_.clear();
  for (QNetworkReply *reply : pending) {
    reply->abort();
    reply->deleteLater();
  }
}

QUrl UpnpDiscovery::ResponseLocation(const QByteArray &datagram, const QHostAddress &sender) {
  if (datagram.size() > kMaxDatagramSize) return {};
  const QList<QByteArray> lines = datagram.split('\n');
  if (lines.isEmpty()) return {};
  const QList<QByteArray> status = lines.first().trimmed().split(' ');
  if (status.size() < 2 || (status[0] != "HTTP/1.1" && status[0] != "HTTP/1.0") || status[1] != "200") return {};
  QByteArray location;
  bool has_location = false;
  for (qsizetype i = 1; i < lines.size(); ++i) {
    const QByteArray line = lines[i].trimmed();
    const qsizetype colon = line.indexOf(':');
    if (colon > 0 && line.left(colon).trimmed().toLower() == "location") {
      if (has_location) return {};
      has_location = true;
      location = line.mid(colon + 1).trimmed();
    }
  }
  const QUrl url = QUrl::fromEncoded(location, QUrl::StrictMode);
  return ValidUrl(url, sender) ? url : QUrl();
}

bool UpnpDiscovery::ParseDescription(const QByteArray &xml, const QUrl &location, const QHostAddress &sender, UpnpRenderer *renderer) {
  if (!renderer || xml.size() > kMaxDescriptionSize || !ValidUrl(location, sender)) return false;
  QXmlStreamReader reader(xml);
  QList<DeviceDescription> devices;
  QUrl base = location;
  if (!reader.readNextStartElement() || reader.name() != QLatin1String("root")) return false;
  while (reader.readNextStartElement()) {
    if (reader.name() == QLatin1String("URLBase")) {
      const QUrl candidate(reader.readElementText().trimmed(), QUrl::StrictMode);
      if (!ValidUrl(candidate, sender)) return false;
      base = candidate;
    }
    else if (reader.name() == QLatin1String("device")) ReadDevice(reader, &devices);
    else reader.skipCurrentElement();
  }
  while (!reader.atEnd()) reader.readNext();
  if (reader.hasError()) return false;
  for (const DeviceDescription &device : std::as_const(devices)) {
    if (!device.type.startsWith(QLatin1String("urn:schemas-upnp-org:device:MediaRenderer:")) ||
        device.name.isEmpty() || device.udn.isEmpty() || device.transport_type.isEmpty()) continue;
    const QUrl transport = base.resolved(QUrl(device.transport_path, QUrl::StrictMode));
    const QUrl rendering = base.resolved(QUrl(device.rendering_path, QUrl::StrictMode));
    if (!ValidUrl(transport, sender) || (!device.rendering_type.isEmpty() && !ValidUrl(rendering, sender))) continue;
    renderer->name = device.name;
    renderer->udn = device.udn;
    renderer->address = sender;
    renderer->transport_url = transport;
    renderer->transport_type = device.transport_type;
    renderer->rendering_url = device.rendering_type.isEmpty() ? QUrl() : rendering;
    renderer->rendering_type = device.rendering_type;
    return true;
  }
  return false;
}

void UpnpDiscovery::ReadResponses(QUdpSocket *socket, const QHostAddress &local_address) {
  while (socket->hasPendingDatagrams()) {
    const qint64 size = socket->pendingDatagramSize();
    if (size < 0) break;
    QByteArray data(static_cast<qsizetype>(qMin<qint64>(size, kMaxDatagramSize + 1)), Qt::Uninitialized);
    QHostAddress sender;
    const qint64 received = socket->readDatagram(data.data(), data.size(), &sender);
    if (received < 0) continue;
    data.resize(received);
    const QUrl location = ResponseLocation(data, sender);
    if (!location.isEmpty() && !locations_.contains(location) && locations_.size() < kMaxDescriptions) {
      locations_.insert(location);
      FetchDescription(location, sender, local_address);
    }
  }
}

void UpnpDiscovery::FetchDescription(const QUrl &location, const QHostAddress &sender, const QHostAddress &local_address) {
  const quint64 generation = generation_;
  QNetworkRequest request(location);
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
  request.setTransferTimeout(kRequestTimeoutMs);
  QNetworkReply *reply = network_->get(request);
  reply->setReadBufferSize(kMaxDescriptionSize + 1);
  QTimer::singleShot(kRequestTimeoutMs, reply, [reply]() { reply->abort(); });
  replies_.insert(reply, {});
  QObject::connect(reply, &QNetworkReply::readyRead, this, [this, reply]() {
    auto it = replies_.find(reply);
    if (it == replies_.end()) return;
    it.value().append(reply->readAll());
    if (it.value().size() > kMaxDescriptionSize) reply->abort();
  });
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, location, sender, local_address, generation]() {
    auto it = replies_.find(reply);
    if (it == replies_.end()) return;
    it.value().append(reply->readAll());
    UpnpRenderer renderer;
    const bool found = reply->error() == QNetworkReply::NoError && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200 &&
                       ParseDescription(it.value(), location, sender, &renderer) && !devices_.contains(renderer.udn);
    replies_.erase(it);
    reply->deleteLater();
    if (found) {
      renderer.local_address = local_address;
      devices_.insert(renderer.udn);
      Q_EMIT RendererFound(renderer);
    }
    if (generation == generation_) FinishIfDone();
  });
}

void UpnpDiscovery::FinishIfDone() {
  if (!scanning_ && replies_.isEmpty()) Q_EMIT Finished();
}
