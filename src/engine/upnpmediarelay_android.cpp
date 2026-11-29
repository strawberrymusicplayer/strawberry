// SPDX-License-Identifier: GPL-3.0-or-later

#include "upnpmediarelay_android.h"

#include <algorithm>
#include <limits>
#include <QFile>
#include <QRandomGenerator>
#include <QTcpSocket>
#include <QTimer>

namespace {

constexpr qsizetype kMaxHeaders = 16 * 1024;
constexpr qint64 kChunkSize = 64 * 1024;
constexpr qint64 kMaximumPendingBytes = 256 * 1024;
constexpr int kMaxConnections = 8;
constexpr int kHeaderTimeoutMs = 10000;

struct ByteRange {
  qint64 first;
  qint64 last;
};

bool ParseRange(const QByteArray &value, const qint64 size, ByteRange *range) {

  if (!value.startsWith("bytes=") || value.contains(',')) return false;
  const QByteArray spec = value.mid(6);
  const qsizetype dash = spec.indexOf('-');
  if (dash < 0 || spec.indexOf('-', dash + 1) >= 0) return false;

  const QByteArray first = spec.left(dash);
  const QByteArray last = spec.mid(dash + 1);
  const auto number = [](const QByteArray &text, qint64 *result) {
    if (text.isEmpty() || std::any_of(text.cbegin(), text.cend(), [](char c) { return c < '0' || c > '9'; })) return false;
    bool ok = false;
    const qulonglong parsed = text.toULongLong(&ok);
    if (!ok || parsed > static_cast<qulonglong>(std::numeric_limits<qint64>::max())) return false;
    *result = static_cast<qint64>(parsed);
    return true;
  };

  if (size <= 0) return false;
  if (first.isEmpty()) {
    qint64 suffix = 0;
    if (!number(last, &suffix) || suffix == 0) return false;
    range->first = std::max<qint64>(0, size - suffix);
    range->last = size - 1;
    return true;
  }
  if (!number(first, &range->first) || range->first >= size) return false;
  range->last = size - 1;
  if (!last.isEmpty() && (!number(last, &range->last) || range->last < range->first)) return false;
  range->last = std::min(range->last, size - 1);
  return true;

}

void Respond(QTcpSocket *socket, const QByteArray &status, const QByteArray &extra = {}) {
  socket->write("HTTP/1.1 " + status + "\r\nConnection: close\r\nContent-Length: 0\r\n" + extra + "\r\n");
  socket->disconnectFromHost();
}

class Connection : public QObject {
 public:
  Connection(QTcpSocket *socket, const QString &filename, const QByteArray &content_type, const QByteArray &path, UpnpMediaRelay *relay)
      : QObject(socket), socket_(socket), file_(filename), content_type_(content_type), path_(path), relay_(relay) {
    socket_->setReadBufferSize(kMaxHeaders + 1);
    QObject::connect(socket_, &QTcpSocket::readyRead, this, [this]() { ReadRequest(); });
    QObject::connect(socket_, &QTcpSocket::bytesWritten, this, [this](qint64) { WriteBody(); });
    QObject::connect(socket_, &QTcpSocket::disconnected, socket_, &QObject::deleteLater);
    QTimer::singleShot(kHeaderTimeoutMs, this, [this]() {
      if (!started_) socket_->abort();
    });
  }

 private:
  void ReadRequest() {
    if (started_) {
      socket_->readAll();
      return;
    }
    request_.append(socket_->readAll());
    const qsizetype end = request_.indexOf("\r\n\r\n");
    if (end < 0) {
      if (request_.size() > kMaxHeaders) socket_->abort();
      return;
    }
    if (end > kMaxHeaders) {
      socket_->abort();
      return;
    }
    started_ = true;
    const QList<QByteArray> lines = request_.left(end).split('\n');
    const QList<QByteArray> request_line = lines.first().trimmed().split(' ');
    if (request_line.size() != 3 || (request_line[0] != "GET" && request_line[0] != "HEAD") ||
        (request_line[2] != "HTTP/1.1" && request_line[2] != "HTTP/1.0")) {
      Respond(socket_, "400 Bad Request");
      return;
    }
    if (request_line[1] != path_) {
      Respond(socket_, "404 Not Found");
      return;
    }

    QByteArray range_header;
    for (qsizetype i = 1; i < lines.size(); ++i) {
      const QByteArray line = lines[i].trimmed();
      const qsizetype separator = line.indexOf(':');
      if (separator <= 0) {
        Respond(socket_, "400 Bad Request");
        return;
      }
      if (line.left(separator).trimmed().toLower() == "range") {
        if (!range_header.isEmpty()) {
          Respond(socket_, "400 Bad Request");
          return;
        }
        range_header = line.mid(separator + 1).trimmed();
        if (range_header.isEmpty()) {
          Respond(socket_, "400 Bad Request");
          return;
        }
      }
    }
    if (!file_.open(QIODevice::ReadOnly)) {
      Q_EMIT relay_->Error(tr("Could not open the selected track for network playback."));
      Respond(socket_, "500 Internal Server Error");
      return;
    }
    const qint64 size = file_.size();
    if (size < 0 || file_.isSequential()) {
      Q_EMIT relay_->Error(tr("The selected track cannot be served as a seekable file."));
      Respond(socket_, "500 Internal Server Error");
      return;
    }
    ByteRange range{0, size - 1};
    if (!range_header.isEmpty() && !ParseRange(range_header, size, &range)) {
      Respond(socket_, "416 Range Not Satisfiable", "Content-Range: bytes */" + QByteArray::number(size) + "\r\n");
      return;
    }
    remaining_ = size == 0 ? 0 : range.last - range.first + 1;
    if (remaining_ > 0 && !file_.seek(range.first)) {
      Q_EMIT relay_->Error(tr("Could not seek in the selected track for network playback."));
      Respond(socket_, "500 Internal Server Error");
      return;
    }
    QByteArray header = range_header.isEmpty() ? "HTTP/1.1 200 OK\r\n" : "HTTP/1.1 206 Partial Content\r\n";
    header += "Content-Type: " + content_type_ + "\r\nContent-Length: " + QByteArray::number(remaining_);
    header += "\r\nAccept-Ranges: bytes\r\nConnection: close\r\n";
    if (!range_header.isEmpty()) {
      header += "Content-Range: bytes " + QByteArray::number(range.first) + "-" + QByteArray::number(range.last) + "/" + QByteArray::number(size) + "\r\n";
    }
    socket_->write(header + "\r\n");
    if (request_line[0] == "HEAD") remaining_ = 0;
    WriteBody();
  }

  void WriteBody() {
    if (!started_ || !file_.isOpen()) return;
    while (remaining_ > 0 && socket_->bytesToWrite() < kMaximumPendingBytes) {
      const QByteArray chunk = file_.read(std::min(remaining_, kChunkSize));
      if (chunk.isEmpty()) {
        Q_EMIT relay_->Error(tr("Could not read the selected track for network playback."));
        socket_->abort();
        return;
      }
      const qint64 written = socket_->write(chunk);
      if (written != chunk.size()) {
        Q_EMIT relay_->Error(tr("Could not send the selected track to the network player."));
        socket_->abort();
        return;
      }
      remaining_ -= written;
    }
    if (remaining_ == 0) socket_->disconnectFromHost();
  }

  QTcpSocket *socket_;
  QFile file_;
  QByteArray content_type_;
  QByteArray path_;
  UpnpMediaRelay *relay_;
  QByteArray request_;
  qint64 remaining_ = 0;
  bool started_ = false;
};

}  // namespace

UpnpMediaRelay::UpnpMediaRelay(QObject *parent) : QTcpServer(parent) {
  QObject::connect(this, &QTcpServer::newConnection, this, &UpnpMediaRelay::AcceptConnections);
}

bool UpnpMediaRelay::Start(const QString &filename, const QByteArray &content_type, const QHostAddress &local_address, const QHostAddress &receiver_address, QString *error) {

  Stop();
  if (filename.isEmpty() || content_type.isEmpty() ||
      std::any_of(content_type.cbegin(), content_type.cend(), [](char c) { return c < 0x20 || c > 0x7e; }) ||
      local_address.protocol() != QAbstractSocket::IPv4Protocol || receiver_address.protocol() != QAbstractSocket::IPv4Protocol ||
      local_address.isNull() || receiver_address.isNull() || local_address == QHostAddress::AnyIPv4 || receiver_address == QHostAddress::AnyIPv4) {
    if (error) *error = tr("Invalid network playback source or address.");
    return false;
  }
  QFile file(filename);
  if (!file.open(QIODevice::ReadOnly) || file.isSequential() || file.size() < 0) {
    if (error) *error = tr("Could not open the selected track as a seekable file.");
    return false;
  }
  if (!listen(local_address, 0)) {
    if (error) *error = tr("Could not start the network playback server: %1").arg(errorString());
    return false;
  }
  filename_ = filename;
  content_type_ = content_type;
  local_address_ = local_address;
  receiver_address_ = receiver_address;
  QByteArray random;
  random.reserve(16);
  for (int i = 0; i < 4; ++i) {
    const quint32 value = QRandomGenerator::system()->generate();
    for (int j = 0; j < 4; ++j) random.append(static_cast<char>((value >> (j * 8)) & 0xff));
  }
  path_ = "/" + random.toHex();
  if (error) error->clear();
  return true;

}

void UpnpMediaRelay::Stop() {
  close();
  const auto sockets = findChildren<QTcpSocket*>();
  for (QTcpSocket *socket : sockets) {
    socket->abort();
    socket->deleteLater();
  }
  filename_.clear();
  content_type_.clear();
  path_.clear();
}

QUrl UpnpMediaRelay::url() const {
  if (!isListening()) return {};
  QUrl result;
  result.setScheme(QStringLiteral("http"));
  result.setHost(local_address_.toString());
  result.setPort(serverPort());
  result.setPath(QString::fromLatin1(path_));
  return result;
}

void UpnpMediaRelay::AcceptConnections() {
  while (hasPendingConnections()) {
    QTcpSocket *socket = nextPendingConnection();
    const auto sockets = findChildren<QTcpSocket*>();
    const auto active = std::count_if(sockets.cbegin(), sockets.cend(), [](const QTcpSocket *candidate) {
      return candidate->state() != QAbstractSocket::UnconnectedState;
    });
    if (socket->peerAddress() != receiver_address_ || active > kMaxConnections) {
      socket->abort();
      socket->deleteLater();
      continue;
    }
    new Connection(socket, filename_, content_type_, path_, this);
  }
}
