/*
 * Strawberry Music Player
 * Copyright 2025-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>

#include <QtGlobal>

#ifdef Q_OS_WIN32
#  include <windows.h>
#else
#  include <unistd.h>
#endif

#include <QObject>
#include <QChar>
#include <QString>
#include <QByteArray>
#include <QLocalSocket>
#include <QTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSet>
#include <QtEndian>

#include "core/logging.h"
#include "discordrpc.h"
#include "discordpresence.h"

using namespace Qt::StringLiterals;

namespace {
constexpr int kReconnectMinDelayMs = 500;
constexpr int kReconnectMaxDelayMs = 60000;
constexpr int kHandshakeTimeoutMs = 10000;
constexpr int kRpcVersion = 1;
constexpr size_t kMaxFrameSize = 64 * 1024;

// Discord rejects the whole activity when a text is shorter or longer than this, the length is counted in UTF-16 code units, like the length of a QString.
constexpr qsizetype kActivityTextMinLength = 2;
constexpr qsizetype kActivityTextMaxLength = 128;

#ifndef Q_OS_WIN32
constexpr const char *kSandboxDirectories[] = { "app/com.discordapp.Discord", "snap.discord" };
#endif
}  // namespace

DiscordRPC::DiscordRPC(const QString &application_id, QObject *parent)
    : QObject(parent),
      application_id_(application_id),
      socket_(new QLocalSocket(this)),
      reconnect_timer_(new QTimer(this)),
      handshake_timer_(new QTimer(this)),
      state_(State::Disconnected),
      nonce_(1),
      reconnect_delay_(kReconnectMinDelayMs),
      current_connection_index_(0),
      connection_attempt_(0),
      shutting_down_(false) {

  QObject::connect(socket_, &QLocalSocket::connected, this, &DiscordRPC::OnConnected);
  QObject::connect(socket_, &QLocalSocket::disconnected, this, &DiscordRPC::OnDisconnected);
  QObject::connect(socket_, &QLocalSocket::readyRead, this, &DiscordRPC::OnReadyRead);
  QObject::connect(socket_, &QLocalSocket::errorOccurred, this, &DiscordRPC::OnError);

  reconnect_timer_->setSingleShot(true);
  QObject::connect(reconnect_timer_, &QTimer::timeout, this, &DiscordRPC::OnReconnectTimer);

  handshake_timer_->setSingleShot(true);
  handshake_timer_->setInterval(kHandshakeTimeoutMs);
  QObject::connect(handshake_timer_, &QTimer::timeout, this, &DiscordRPC::OnHandshakeTimeout);

}

DiscordRPC::~DiscordRPC() {
  Shutdown();
}

void DiscordRPC::Initialize() {

  if (state_ != State::Disconnected) {
    return;
  }

  shutting_down_ = false;
  ConnectToDiscord();

}

void DiscordRPC::Shutdown() {

  shutting_down_ = true;
  reconnect_timer_->stop();
  handshake_timer_->stop();
  if (socket_->state() != QLocalSocket::UnconnectedState) {
    socket_->disconnectFromServer();
  }
  state_ = State::Disconnected;

}

void DiscordRPC::ConnectToDiscord() {

  if (state_ != State::Disconnected) {
    return;
  }

  state_ = State::Connecting;
  connection_paths_.clear();
  current_connection_index_ = 0;

  // Build list of all possible Discord IPC endpoints
  // Discord creates up to 10 IPC endpoints (0-9)
#ifdef Q_OS_WIN32
  // On Windows, Discord uses named pipes
  for (int i = 0; i < 10; ++i) {
    connection_paths_ << "\\\\.\\pipe\\discord-ipc-%1"_L1.arg(QString::number(i));
  }
#else
  // On Unix-like systems, Discord uses Unix domain sockets in temp directory
  QStringList temp_paths;
  QSet<QString> seen_paths;

  // Check various temp directories in order of preference
  const QString xdg_runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
  if (!xdg_runtime.isEmpty() && !seen_paths.contains(xdg_runtime)) {
    temp_paths << xdg_runtime;
    seen_paths.insert(xdg_runtime);
    // Discord installed as a Flatpak or Snap has its own directory there.
    for (const char *sandbox_directory : kSandboxDirectories) {
      temp_paths << xdg_runtime + u'/' + QLatin1String(sandbox_directory);
    }
  }

  const QString tmpdir = qEnvironmentVariable("TMPDIR");
  if (!tmpdir.isEmpty() && !seen_paths.contains(tmpdir)) {
    temp_paths << tmpdir;
    seen_paths.insert(tmpdir);
  }

  const QString tmp = qEnvironmentVariable("TMP");
  if (!tmp.isEmpty() && !seen_paths.contains(tmp)) {
    temp_paths << tmp;
    seen_paths.insert(tmp);
  }

  const QString temp = qEnvironmentVariable("TEMP");
  if (!temp.isEmpty() && !seen_paths.contains(temp)) {
    temp_paths << temp;
    seen_paths.insert(temp);
  }

  const QString default_tmp = "/tmp"_L1;
  if (!seen_paths.contains(default_tmp)) {
    temp_paths << default_tmp;
  }

  for (const QString &temp_path : std::as_const(temp_paths)) {
    for (int i = 0; i < 10; ++i) {
      connection_paths_ << "%1/discord-ipc-%2"_L1.arg(temp_path, QString::number(i));
    }
  }
#endif

  // Start trying connections asynchronously
  TryNextConnection();

}

void DiscordRPC::TryNextConnection() {

  // Abort any previous connection attempt to reset socket state
  if (socket_->state() != QLocalSocket::UnconnectedState) {
    socket_->abort();
  }

  // If we've exhausted all paths, connection failed
  if (current_connection_index_ >= connection_paths_.size()) {
    state_ = State::Disconnected;
    ScheduleReconnect();
    return;
  }

  // Try connecting to the next path
  const QString &path = connection_paths_.at(current_connection_index_);
  ++current_connection_index_;
  ++connection_attempt_;
  socket_->connectToServer(path);

}

// The next path is tried after the error or disconnect was handled by QLocalSocket, it closes the socket after emitting the error, which would close the connection to the next path, when it's connected right away.
// This also doesn't recurse through all paths, when connecting fails right away for each.
void DiscordRPC::TryNextConnectionLater() {

  const quint64 connection_attempt = connection_attempt_;
  QMetaObject::invokeMethod(this, [this, connection_attempt]() {
    if (state_ == State::Connecting && connection_attempt == connection_attempt_) {
      TryNextConnection();
    }
  }, Qt::QueuedConnection);

}

void DiscordRPC::OnConnected() {

  // Only process if we're in the connecting state
  if (state_ != State::Connecting) {
    return;
  }

  state_ = State::SentHandshake;
  handshake_timer_->start();
  SendHandshake();

}

// Discord can hang, or another program can listen on the path, then the next path is tried, and it's connected again later when there are no more paths.
void DiscordRPC::OnHandshakeTimeout() {

  if (state_ != State::SentHandshake) return;

  qLog(Warning) << "Discord didn't answer the handshake on" << socket_->fullServerName();

  state_ = State::Connecting;
  TryNextConnection();

}

void DiscordRPC::OnDisconnected() {

  handshake_timer_->stop();
  read_buffer_.clear();

  // The connection was aborted to try the next path.
  if (state_ == State::Connecting) return;

  // The handshake was rejected, Discord can still accept it on another path, like when another program listens on this path.
  if (state_ == State::SentHandshake && !shutting_down_) {
    state_ = State::Connecting;
    TryNextConnectionLater();
    return;
  }

  state_ = State::Disconnected;

  // Only schedule reconnect if we're not intentionally shutting down
  if (!shutting_down_) {
    ScheduleReconnect();
  }

}

void DiscordRPC::OnError(QLocalSocket::LocalSocketError error) {

  Q_UNUSED(error);

  // During connection phase, try the next path on error
  if (state_ == State::Connecting) {
    TryNextConnectionLater();
  }
  // For other states, error handling is done in OnDisconnected

}

void DiscordRPC::OnReconnectTimer() {

  ConnectToDiscord();

}

void DiscordRPC::ScheduleReconnect() {

  reconnect_timer_->start(reconnect_delay_);
  reconnect_delay_ = std::min(reconnect_delay_ * 2, kReconnectMaxDelayMs);

}

void DiscordRPC::SendHandshake() {

  const QByteArray handshake_data = CreateHandshakeMessage();

  const quint32 opcode = qToLittleEndian(static_cast<quint32>(Opcode::Handshake));
  const quint32 length = qToLittleEndian(static_cast<quint32>(handshake_data.size()));

  QByteArray frame;
  frame.append(reinterpret_cast<const char*>(&opcode), sizeof(opcode));
  frame.append(reinterpret_cast<const char*>(&length), sizeof(length));
  frame.append(handshake_data);

  if (socket_->write(frame) < 0) {
    socket_->disconnectFromServer();
    return;
  }
  socket_->flush();

}

void DiscordRPC::SendFrame(const QByteArray &data) {

  if (state_ != State::Connected || socket_->state() != QLocalSocket::ConnectedState) {
    return;
  }

  const quint32 opcode = qToLittleEndian(static_cast<quint32>(Opcode::Frame));
  const quint32 length = qToLittleEndian(static_cast<quint32>(data.size()));

  QByteArray frame;
  frame.append(reinterpret_cast<const char*>(&opcode), sizeof(opcode));
  frame.append(reinterpret_cast<const char*>(&length), sizeof(length));
  frame.append(data);

  if (socket_->write(frame) < 0) {
    socket_->disconnectFromServer();
    return;
  }
  socket_->flush();

}

void DiscordRPC::OnReadyRead() {

  read_buffer_.append(socket_->readAll());
  ProcessIncomingData();

}

void DiscordRPC::ProcessIncomingData() {

  while (read_buffer_.size() >= static_cast<int>(sizeof(quint32) * 2)) {
    // Read frame header
    quint32 opcode_le = 0;
    quint32 length_le = 0;

    // GCC warns that constData() may point to the 1 byte QByteArray::_empty, but the loop condition ensures the buffer holds the full header.
    QT_WARNING_PUSH
    QT_WARNING_DISABLE_GCC("-Warray-bounds")
    memcpy(&opcode_le, read_buffer_.constData(), sizeof(opcode_le));
    memcpy(&length_le, read_buffer_.constData() + sizeof(opcode_le), sizeof(length_le));
    QT_WARNING_POP

    quint32 opcode = qFromLittleEndian(opcode_le);
    quint32 length = qFromLittleEndian(length_le);

    // Validate frame length to prevent excessively large frames
    if (length > kMaxFrameSize) {
      // Clear any buffered data to avoid leaving read_buffer_ in an inconsistent state
      read_buffer_.clear();
      socket_->disconnectFromServer();
      return;
    }

    // Check if we have the full message
    const int header_size = sizeof(opcode) + sizeof(length);
    if (read_buffer_.size() < header_size + static_cast<int>(length)) {
      return;  // Wait for more data
    }

    // Extract message data
    const QByteArray message_data = read_buffer_.mid(header_size, length);
    read_buffer_.remove(0, header_size + length);

    // Process message based on opcode
    Opcode op = static_cast<Opcode>(opcode);
    switch (op) {
      case Opcode::Frame:
        HandleMessage(message_data);
        break;
      case Opcode::Close:
        LogCloseMessage(message_data);
        socket_->disconnectFromServer();
        break;
      case Opcode::Ping: {
        // Respond with Pong
        QByteArray pong_frame;
        quint32 pong_opcode = qToLittleEndian(static_cast<quint32>(Opcode::Pong));
        quint32 little_length = qToLittleEndian(length);
        pong_frame.append(reinterpret_cast<const char*>(&pong_opcode), sizeof(pong_opcode));
        pong_frame.append(reinterpret_cast<const char*>(&little_length), sizeof(little_length));
        pong_frame.append(message_data);
        if (socket_->write(pong_frame) < 0) {
          socket_->disconnectFromServer();
          return;
        }
        socket_->flush();
        break;
      }
      case Opcode::Pong:
      case Opcode::Handshake:
      default:
        // Ignore
        break;
    }
  }

}

// Discord closes the connection with a code and a message, like when it rejects the handshake.
void DiscordRPC::LogCloseMessage(const QByteArray &data) {

  const QJsonObject obj = QJsonDocument::fromJson(data).object();
  qLog(Warning) << "Discord closed the connection:" << obj.value("message"_L1).toString() << "code" << obj.value("code"_L1).toInt();

}

// Discord answers a presence it rejects with an error, the connection is kept, so the next presence can be accepted.
// The reconnect delay is only reset when Discord accepted the handshake, otherwise it would be reconnected right away each time when it's rejected.
void DiscordRPC::HandleMessage(const QByteArray &data) {

  QJsonParseError error;
  const QJsonDocument doc = QJsonDocument::fromJson(data, &error);

  if (error.error != QJsonParseError::NoError || !doc.isObject()) {
    return;
  }

  const QJsonObject obj = doc.object();
  const QString cmd = obj.value("cmd"_L1).toString();
  const QString evt = obj.value("evt"_L1).toString();

  if (evt == "ERROR"_L1) {
    const QJsonObject error_data = obj.value("data"_L1).toObject();
    qLog(Warning) << "Discord returned an error for" << cmd << error_data.value("message"_L1).toString() << "code" << error_data.value("code"_L1).toInt();
    return;
  }

  if (state_ == State::SentHandshake) {
    // Check for READY event
    if (cmd == "DISPATCH"_L1 && evt == "READY"_L1) {
      state_ = State::Connected;
      handshake_timer_->stop();
      reconnect_delay_ = kReconnectMinDelayMs;
      Q_EMIT Ready();
    }
  }

}

QByteArray DiscordRPC::CreateHandshakeMessage() {

  QJsonObject obj;
  obj["v"_L1] = kRpcVersion;
  obj["client_id"_L1] = application_id_;

  QJsonDocument doc(obj);
  return doc.toJson(QJsonDocument::Compact);

}

QByteArray DiscordRPC::CreatePresenceMessage(const DiscordPresence &presence) {

  QJsonObject obj;
  obj["cmd"_L1] = "SET_ACTIVITY"_L1;
  obj["nonce"_L1] = QString::number(nonce_++);

  QJsonObject args;
#ifdef Q_OS_WIN32
  args["pid"_L1] = static_cast<qint64>(GetCurrentProcessId());
#else
  args["pid"_L1] = static_cast<qint64>(getpid());
#endif

  QJsonObject activity;

  if (presence.type >= 0 && presence.type <= 5) {
    activity["type"_L1] = presence.type;
    activity["status_display_type"_L1] = presence.status_display_type;
  }

  if (!presence.name.isEmpty()) {
    activity["name"_L1] = presence.name;
  }
  if (!presence.state.isEmpty()) {
    activity["state"_L1] = ActivityText(presence.state);
  }
  if (!presence.details.isEmpty()) {
    activity["details"_L1] = ActivityText(presence.details);
  }

  if (presence.start_timestamp > 0 || presence.end_timestamp > 0) {
    QJsonObject timestamps;
    if (presence.start_timestamp > 0) {
      timestamps["start"_L1] = presence.start_timestamp;
    }
    if (presence.end_timestamp > 0) {
      timestamps["end"_L1] = presence.end_timestamp;
    }
    activity["timestamps"_L1] = timestamps;
  }

  if (!presence.large_image_key.isEmpty() || !presence.large_image_text.isEmpty() ||
      !presence.small_image_key.isEmpty() || !presence.small_image_text.isEmpty()) {
    QJsonObject assets;
    if (!presence.large_image_key.isEmpty()) {
      assets["large_image"_L1] = presence.large_image_key;
    }
    if (!presence.large_image_text.isEmpty()) {
      assets["large_text"_L1] = ActivityText(presence.large_image_text);
    }
    if (!presence.small_image_key.isEmpty()) {
      assets["small_image"_L1] = presence.small_image_key;
    }
    if (!presence.small_image_text.isEmpty()) {
      assets["small_text"_L1] = ActivityText(presence.small_image_text);
    }
    activity["assets"_L1] = assets;
  }

  if (!presence.party_id.isEmpty() || presence.party_size > 0 || presence.party_max > 0 || presence.party_privacy > 0) {
    QJsonObject party;
    if (!presence.party_id.isEmpty()) {
      party["id"_L1] = presence.party_id;
    }
    if (presence.party_size > 0 && presence.party_max > 0) {
      QJsonArray size;
      size.append(presence.party_size);
      size.append(presence.party_max);
      party["size"_L1] = size;
    }
    if (presence.party_privacy > 0) {
      party["privacy"_L1] = presence.party_privacy;
    }
    activity["party"_L1] = party;
  }

  if (!presence.match_secret.isEmpty() || !presence.join_secret.isEmpty() || !presence.spectate_secret.isEmpty()) {
    QJsonObject secrets;
    if (!presence.match_secret.isEmpty()) {
      secrets["match"_L1] = presence.match_secret;
    }
    if (!presence.join_secret.isEmpty()) {
      secrets["join"_L1] = presence.join_secret;
    }
    if (!presence.spectate_secret.isEmpty()) {
      secrets["spectate"_L1] = presence.spectate_secret;
    }
    activity["secrets"_L1] = secrets;
  }

  activity["instance"_L1] = presence.instance;

  args["activity"_L1] = activity;
  obj["args"_L1] = args;

  QJsonDocument doc(obj);

  return doc.toJson(QJsonDocument::Compact);

}

QString DiscordRPC::ActivityText(const QString &text) {

  QString activity_text = text;

  // Long titles, artists and albums are cut with an ellipsis, without splitting a character which needs two UTF-16 code units.
  if (activity_text.size() > kActivityTextMaxLength) {
    qsizetype length = kActivityTextMaxLength - 1;
    if (activity_text.at(length - 1).isHighSurrogate()) {
      --length;
    }
    activity_text = activity_text.left(length) + QChar(0x2026);
  }

  while (activity_text.size() < kActivityTextMinLength) {
    activity_text.append(u' ');
  }

  return activity_text;

}

void DiscordRPC::UpdatePresence(const DiscordPresence &presence) {

  if (state_ == State::Connected) {
    const QByteArray data = CreatePresenceMessage(presence);
    SendFrame(data);
  }

}

void DiscordRPC::ClearPresence() {

  if (state_ != State::Connected) {
    return;
  }

  // To clear presence, send SET_ACTIVITY with null activity
  QJsonObject obj;
  obj["cmd"_L1] = "SET_ACTIVITY"_L1;
  obj["nonce"_L1] = QString::number(nonce_++);

  QJsonObject args;
#ifdef Q_OS_WIN32
  args["pid"_L1] = static_cast<qint64>(GetCurrentProcessId());
#else
  args["pid"_L1] = static_cast<qint64>(getpid());
#endif
  // Don't add activity field or set it to null to clear presence
  args["activity"_L1] = QJsonValue::Null;

  obj["args"_L1] = args;

  const QJsonDocument doc(obj);
  const QByteArray data = doc.toJson(QJsonDocument::Compact);
  SendFrame(data);

}
