/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include "config.h"

#include "gtest_include.h"

#include <QChar>
#include <QString>
#include <QStringList>
#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QTemporaryDir>
#include <QTimer>
#include <QtEndian>

#include "discord/discordrpc.h"
#include "discord/discordpresence.h"

using namespace Qt::Literals::StringLiterals;

class DiscordRPCTest : public ::testing::Test {
 protected:
  // The activity sent to Discord for the presence.
  static QJsonObject Activity(const DiscordPresence &presence) {
    DiscordRPC discord_rpc(u"1"_s);
    const QJsonDocument json_document = QJsonDocument::fromJson(discord_rpc.CreatePresenceMessage(presence));
    return json_document.object().value("args"_L1).toObject().value("activity"_L1).toObject();
  }

  static QLocalSocket::LocalSocketState SocketState(const DiscordRPC &discord_rpc) { return discord_rpc.socket_->state(); }
  static int ReconnectDelay(const DiscordRPC &discord_rpc) { return discord_rpc.reconnect_delay_; }
  static void SetHandshakeTimeout(const DiscordRPC &discord_rpc, const int msec) { discord_rpc.handshake_timer_->setInterval(msec); }
  // Only the paths are tried which are below the directory, not the path of Discord in the temporary directory of the system.
  // The paths are set again each time it's connected again, the first path is then already being tried, and it's below the directory.
  static void KeepPathsBelow(DiscordRPC &discord_rpc, const QString &directory) {
    discord_rpc.connection_paths_ = discord_rpc.connection_paths_.filter(directory);
    QObject::connect(discord_rpc.reconnect_timer_, &QTimer::timeout, &discord_rpc, [&discord_rpc, directory]() {
      discord_rpc.connection_paths_ = discord_rpc.connection_paths_.filter(directory);
    });
  }
  static bool ReconnectScheduled(const DiscordRPC &discord_rpc) { return discord_rpc.reconnect_timer_->isActive(); }
  static bool SentHandshake(const DiscordRPC &discord_rpc) { return discord_rpc.state_ == DiscordRPC::State::SentHandshake; }
};

namespace {

constexpr qsizetype kMaxLength = 128;

DiscordPresence Presence(const QString &title, const QString &artist, const QString &album) {

  DiscordPresence presence;
  presence.type = 2;
  presence.details = title;
  presence.state = artist;
  presence.large_image_key = u"embedded_cover"_s;
  presence.large_image_text = u"on "_s + album;
  return presence;

}

// Sets an environment variable, and restores it when it goes out of scope.
class ScopedEnvironmentVariable {
 public:
  ScopedEnvironmentVariable(const char *name, const QString &value) : name_(name), was_set_(qEnvironmentVariableIsSet(name)), old_value_(qgetenv(name)) {
    qputenv(name, value.toLocal8Bit());
  }
  ~ScopedEnvironmentVariable() {
    if (was_set_) {
      qputenv(name_, old_value_);
    }
    else {
      qunsetenv(name_);
    }
  }

 private:
  Q_DISABLE_COPY_MOVE(ScopedEnvironmentVariable)
  const char *name_;
  const bool was_set_;
  const QByteArray old_value_;
};

QStringList captured_messages;

void CaptureMessage(const QtMsgType type, const QMessageLogContext &context, const QString &message) {

  Q_UNUSED(type)
  Q_UNUSED(context)

  captured_messages << message;

}

// A message sent by Discord.
QByteArray Frame(const quint32 opcode, const QByteArray &data) {

  QByteArray frame(8, '\0');
  qToLittleEndian<quint32>(opcode, frame.data());
  qToLittleEndian<quint32>(static_cast<quint32>(data.size()), frame.data() + 4);
  return frame + data;

}

// Processes events until the condition is true, or the timeout passed.
template<typename Condition>
bool WaitFor(Condition condition, const qint64 timeout_msec = 5000) {

  QElapsedTimer timer;
  timer.start();
  while (!condition() && timer.elapsed() < timeout_msec) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  }

  return condition();

}

}  // namespace

// Regression test: Discord rejects the whole activity when a text is longer than 128 characters, so nothing was shown for songs with a long title, artist or album.
TEST_F(DiscordRPCTest, LongTextsAreShortened) {

  const QString long_text = QString(200, u'a');
  const QJsonObject activity = Activity(Presence(long_text, long_text, long_text));

  const QString details = activity.value("details"_L1).toString();
  const QString state = activity.value("state"_L1).toString();
  const QString large_text = activity.value("assets"_L1).toObject().value("large_text"_L1).toString();

  for (const QString &text : {details, state, large_text}) {
    EXPECT_EQ(kMaxLength, text.size());
    EXPECT_EQ(QChar(0x2026), text.back());
  }
  EXPECT_EQ(QString(kMaxLength - 1, u'a') + QChar(0x2026), details);
  EXPECT_TRUE(large_text.startsWith(u"on aaa"_s));

}

TEST_F(DiscordRPCTest, TextsWithinTheLimitAreUnchanged) {

  const QString title = QString(kMaxLength, u'a');
  const QJsonObject activity = Activity(Presence(title, u"Artist"_s, u"Album"_s));

  EXPECT_EQ(title, activity.value("details"_L1).toString());
  EXPECT_EQ(u"Artist"_s, activity.value("state"_L1).toString());
  EXPECT_EQ(u"on Album"_s, activity.value("assets"_L1).toObject().value("large_text"_L1).toString());

}

// A character which needs two UTF-16 code units, like an emoji, at the limit is not split.
TEST_F(DiscordRPCTest, LongTextsDontSplitSurrogatePairs) {

  // The emoji takes code units 126 and 127, and code unit 127 is needed for the ellipsis, so cutting at 127 code units would keep only half of it.
  const QString title = QString(kMaxLength - 2, u'a') + QString::fromUtf8("\xF0\x9F\x8D\x93") + QString(10, u'b');
  ASSERT_TRUE(title.at(kMaxLength - 2).isHighSurrogate());

  const QString details = Activity(Presence(title, u"Artist"_s, u"Album"_s)).value("details"_L1).toString();

  EXPECT_EQ(QString(kMaxLength - 2, u'a') + QChar(0x2026), details);
  for (const QChar c : details) {
    EXPECT_FALSE(c.isSurrogate());
  }

}

// Discord also rejects the whole activity when a text is shorter than 2 characters, this was only handled for the artist.
TEST_F(DiscordRPCTest, ShortTextsArePadded) {

  const QJsonObject activity = Activity(Presence(u"X"_s, u"Y"_s, u"Album"_s));

  EXPECT_EQ(u"X "_s, activity.value("details"_L1).toString());
  EXPECT_EQ(u"Y "_s, activity.value("state"_L1).toString());

}

// Regression test: when connecting to a path failed, the next path was connected from the error signal, so when it was connected right away, QLocalSocket closed it after the error signal, and it was not connected again until Strawberry was restarted.
TEST_F(DiscordRPCTest, PathConnectedAfterFailedPathStaysConnected) {

#ifdef Q_OS_WIN32
  // On Windows, Discord uses named pipes, which don't depend on the environment variables, so the test can't point the paths at its own directories, and it would connect to Discord if it's running.
  GTEST_SKIP() << "Discord uses fixed named pipes on Windows.";
#endif

  // The paths in the first directory don't exist, Discord listens in the second directory.
  QTemporaryDir no_discord_dir;
  QTemporaryDir discord_dir;
  ASSERT_TRUE(no_discord_dir.isValid());
  ASSERT_TRUE(discord_dir.isValid());
  const ScopedEnvironmentVariable xdg_runtime_dir("XDG_RUNTIME_DIR", no_discord_dir.path());
  const ScopedEnvironmentVariable tmpdir("TMPDIR", discord_dir.path());

  QLocalServer server;
  ASSERT_TRUE(server.listen(discord_dir.filePath(u"discord-ipc-0"_s)));

  DiscordRPC discord_rpc(u"1"_s);
  discord_rpc.Initialize();

  ASSERT_TRUE(WaitFor([&server]() { return server.hasPendingConnections(); }));
  QLocalSocket *discord_socket = server.nextPendingConnection();
  ASSERT_TRUE(discord_socket);

  // The handshake is received, and the connection is kept.
  EXPECT_TRUE(WaitFor([discord_socket]() { return discord_socket->bytesAvailable() > 8 || discord_socket->state() != QLocalSocket::ConnectedState; }));
  // The socket is closed after the error is handled.
  WaitFor([]() { return false; }, 200);

  EXPECT_EQ(QLocalSocket::ConnectedState, discord_socket->state());
  EXPECT_EQ(QLocalSocket::ConnectedState, SocketState(discord_rpc));
  EXPECT_TRUE(SentHandshake(discord_rpc));

}

// Regression test: the reconnect delay was reset when the socket was connected, so when Discord rejected the handshake, it was connected again every 500 ms.
TEST_F(DiscordRPCTest, ReconnectDelayIncreasesUntilHandshakeIsAccepted) {

#ifdef Q_OS_WIN32
  GTEST_SKIP() << "Discord uses fixed named pipes on Windows.";
#endif

  QTemporaryDir discord_dir;
  ASSERT_TRUE(discord_dir.isValid());
  const ScopedEnvironmentVariable xdg_runtime_dir("XDG_RUNTIME_DIR", discord_dir.path());

  // The handshake is rejected two times, then it's accepted.
  QLocalServer server;
  ASSERT_TRUE(server.listen(discord_dir.filePath(u"discord-ipc-0"_s)));
  int connections = 0;
  QObject::connect(&server, &QLocalServer::newConnection, &server, [&server, &connections]() {
    QLocalSocket *discord_socket = server.nextPendingConnection();
    const bool accept = ++connections > 2;
    QObject::connect(discord_socket, &QLocalSocket::readyRead, discord_socket, [discord_socket, accept]() {
      discord_socket->readAll();
      if (accept) {
        discord_socket->write(Frame(1, R"({"cmd":"DISPATCH","evt":"READY"})"));
      }
      else {
        discord_socket->write(Frame(2, R"({"code":4000,"message":"Invalid Client ID"})"));
        discord_socket->disconnectFromServer();
      }
    });
  });

  DiscordRPC discord_rpc(u"1"_s);
  const int min_delay = ReconnectDelay(discord_rpc);
  discord_rpc.Initialize();
  KeepPathsBelow(discord_rpc, discord_dir.path());

  // The delay is doubled each time it's scheduled to reconnect.
  ASSERT_TRUE(WaitFor([&connections, &discord_rpc]() { return connections == 1 && ReconnectScheduled(discord_rpc); }));
  EXPECT_EQ(min_delay * 2, ReconnectDelay(discord_rpc));
  ASSERT_TRUE(WaitFor([&connections, &discord_rpc]() { return connections == 2 && ReconnectScheduled(discord_rpc); }));
  EXPECT_EQ(min_delay * 4, ReconnectDelay(discord_rpc));

  ASSERT_TRUE(WaitFor([&discord_rpc]() { return discord_rpc.IsConnected(); }));
  EXPECT_EQ(3, connections);
  EXPECT_EQ(min_delay, ReconnectDelay(discord_rpc));

}

// Regression test: Discord installed as a Flatpak or Snap was not found, its socket is in a directory below the runtime directory.
TEST_F(DiscordRPCTest, ConnectsToSandboxedDiscord) {

#ifdef Q_OS_WIN32
  GTEST_SKIP() << "Discord uses fixed named pipes on Windows.";
#endif

  for (const QString &directory : {u"app/com.discordapp.Discord"_s, u"snap.discord"_s}) {
    // The path of a socket can't be much longer than 100 characters, the default temporary directory is too long on macOS.
    QTemporaryDir runtime_dir(u"/tmp/discordrpc_test-XXXXXX"_s);
    ASSERT_TRUE(runtime_dir.isValid());
    ASSERT_TRUE(QDir(runtime_dir.path()).mkpath(directory));
    const ScopedEnvironmentVariable xdg_runtime_dir("XDG_RUNTIME_DIR", runtime_dir.path());

    QLocalServer server;
    ASSERT_TRUE(server.listen(runtime_dir.filePath(directory + u"/discord-ipc-0"_s))) << server.errorString().toStdString();

    DiscordRPC discord_rpc(u"1"_s);
    discord_rpc.Initialize();
    EXPECT_TRUE(WaitFor([&server]() { return server.hasPendingConnections(); })) << directory.toStdString();
  }

}

// Regression test: when the handshake was not answered, the next path was not tried, and it was not connected again until Strawberry was restarted.
TEST_F(DiscordRPCTest, NextPathIsTriedWhenHandshakeIsNotAnswered) {

#ifdef Q_OS_WIN32
  GTEST_SKIP() << "Discord uses fixed named pipes on Windows.";
#endif

  QTemporaryDir discord_dir;
  ASSERT_TRUE(discord_dir.isValid());
  const ScopedEnvironmentVariable xdg_runtime_dir("XDG_RUNTIME_DIR", discord_dir.path());

  // The first server never answers, the second one does.
  QLocalServer silent_server;
  QLocalServer server;
  ASSERT_TRUE(silent_server.listen(discord_dir.filePath(u"discord-ipc-0"_s)));
  ASSERT_TRUE(server.listen(discord_dir.filePath(u"discord-ipc-1"_s)));
  QObject::connect(&server, &QLocalServer::newConnection, &server, [&server]() {
    QLocalSocket *discord_socket = server.nextPendingConnection();
    QObject::connect(discord_socket, &QLocalSocket::readyRead, discord_socket, [discord_socket]() {
      discord_socket->readAll();
      discord_socket->write(Frame(1, R"({"cmd":"DISPATCH","evt":"READY"})"));
    });
  });

  DiscordRPC discord_rpc(u"1"_s);
  SetHandshakeTimeout(discord_rpc, 200);
  discord_rpc.Initialize();

  ASSERT_TRUE(WaitFor([&discord_rpc]() { return discord_rpc.IsConnected(); }));

  // The connection is kept after the time limit.
  WaitFor([]() { return false; }, 400);
  EXPECT_TRUE(discord_rpc.IsConnected());
  EXPECT_FALSE(ReconnectScheduled(discord_rpc));

}

// When the handshake is not answered on the last path, it's connected again later.
TEST_F(DiscordRPCTest, ReconnectsWhenHandshakeIsNotAnswered) {

#ifdef Q_OS_WIN32
  GTEST_SKIP() << "Discord uses fixed named pipes on Windows.";
#endif

  QTemporaryDir discord_dir;
  ASSERT_TRUE(discord_dir.isValid());
  const ScopedEnvironmentVariable xdg_runtime_dir("XDG_RUNTIME_DIR", discord_dir.path());

  QLocalServer silent_server;
  ASSERT_TRUE(silent_server.listen(discord_dir.filePath(u"discord-ipc-0"_s)));

  DiscordRPC discord_rpc(u"1"_s);
  SetHandshakeTimeout(discord_rpc, 200);
  const int min_delay = ReconnectDelay(discord_rpc);
  discord_rpc.Initialize();
  KeepPathsBelow(discord_rpc, discord_dir.path());

  ASSERT_TRUE(WaitFor([&discord_rpc]() { return SentHandshake(discord_rpc); }));
  ASSERT_TRUE(WaitFor([&discord_rpc]() { return ReconnectScheduled(discord_rpc); }));
  EXPECT_EQ(QLocalSocket::UnconnectedState, SocketState(discord_rpc));
  // It's scheduled once.
  EXPECT_EQ(min_delay * 2, ReconnectDelay(discord_rpc));

}

// Regression test: when the handshake was rejected, or the connection was closed, it was always connected to the first path again, so Discord was not found on another path.
TEST_F(DiscordRPCTest, NextPathIsTriedWhenHandshakeIsRejected) {

#ifdef Q_OS_WIN32
  GTEST_SKIP() << "Discord uses fixed named pipes on Windows.";
#endif

  QTemporaryDir discord_dir;
  ASSERT_TRUE(discord_dir.isValid());
  const ScopedEnvironmentVariable xdg_runtime_dir("XDG_RUNTIME_DIR", discord_dir.path());

  // The first server closes the connection, the second one rejects the handshake, and the third one accepts it.
  QLocalServer closing_server;
  QLocalServer rejecting_server;
  QLocalServer server;
  ASSERT_TRUE(closing_server.listen(discord_dir.filePath(u"discord-ipc-0"_s)));
  ASSERT_TRUE(rejecting_server.listen(discord_dir.filePath(u"discord-ipc-1"_s)));
  ASSERT_TRUE(server.listen(discord_dir.filePath(u"discord-ipc-2"_s)));
  int rejected = 0;
  QObject::connect(&closing_server, &QLocalServer::newConnection, &closing_server, [&closing_server, &rejected]() {
    ++rejected;
    closing_server.nextPendingConnection()->disconnectFromServer();
  });
  QObject::connect(&rejecting_server, &QLocalServer::newConnection, &rejecting_server, [&rejecting_server, &rejected]() {
    ++rejected;
    QLocalSocket *discord_socket = rejecting_server.nextPendingConnection();
    QObject::connect(discord_socket, &QLocalSocket::readyRead, discord_socket, [discord_socket]() {
      discord_socket->readAll();
      discord_socket->write(Frame(2, R"({"code":4000,"message":"Invalid Client ID"})"));
    });
  });
  QObject::connect(&server, &QLocalServer::newConnection, &server, [&server]() {
    QLocalSocket *discord_socket = server.nextPendingConnection();
    QObject::connect(discord_socket, &QLocalSocket::readyRead, discord_socket, [discord_socket]() {
      discord_socket->readAll();
      discord_socket->write(Frame(1, R"({"cmd":"DISPATCH","evt":"READY"})"));
    });
  });

  DiscordRPC discord_rpc(u"1"_s);
  const int min_delay = ReconnectDelay(discord_rpc);
  discord_rpc.Initialize();
  KeepPathsBelow(discord_rpc, discord_dir.path());

  ASSERT_TRUE(WaitFor([&discord_rpc]() { return discord_rpc.IsConnected(); }));
  EXPECT_EQ(2, rejected);
  EXPECT_FALSE(ReconnectScheduled(discord_rpc));

  // When an accepted connection is closed, it's connected again later from the first path.
  server.close();
  for (QLocalSocket *discord_socket : server.findChildren<QLocalSocket*>()) {
    discord_socket->abort();
  }
  ASSERT_TRUE(WaitFor([&discord_rpc]() { return ReconnectScheduled(discord_rpc); }));
  EXPECT_EQ(2, rejected);
  EXPECT_EQ(min_delay * 2, ReconnectDelay(discord_rpc));

}

// Regression test: when Discord rejected the presence, the error was ignored, so there was no message in the log.
TEST_F(DiscordRPCTest, ErrorForPresenceIsLogged) {

#ifdef Q_OS_WIN32
  GTEST_SKIP() << "Discord uses fixed named pipes on Windows.";
#endif

  QTemporaryDir discord_dir;
  ASSERT_TRUE(discord_dir.isValid());
  const ScopedEnvironmentVariable xdg_runtime_dir("XDG_RUNTIME_DIR", discord_dir.path());

  // The handshake is accepted, then the first presence is rejected, and the next one is accepted.
  QLocalServer server;
  ASSERT_TRUE(server.listen(discord_dir.filePath(u"discord-ipc-0"_s)));
  int messages = 0;
  QObject::connect(&server, &QLocalServer::newConnection, &server, [&server, &messages]() {
    QLocalSocket *discord_socket = server.nextPendingConnection();
    QObject::connect(discord_socket, &QLocalSocket::readyRead, discord_socket, [discord_socket, &messages]() {
      discord_socket->readAll();
      switch (++messages) {
        case 1:
          discord_socket->write(Frame(1, R"({"cmd":"DISPATCH","evt":"READY"})"));
          break;
        case 2:
          discord_socket->write(Frame(1, R"({"cmd":"SET_ACTIVITY","evt":"ERROR","data":{"code":4000,"message":"child activity fails"},"nonce":"1"})"));
          break;
        default:
          discord_socket->write(Frame(1, R"({"cmd":"SET_ACTIVITY","evt":null,"data":{"name":"Strawberry"},"nonce":"2"})"));
          break;
      }
    });
  });

  DiscordRPC discord_rpc(u"1"_s);
  discord_rpc.Initialize();
  ASSERT_TRUE(WaitFor([&discord_rpc]() { return discord_rpc.IsConnected(); }));

  DiscordPresence presence;
  presence.details = u"Title"_s;

  captured_messages.clear();
  // The log messages are debug messages in the default category, which Qt drops before the message handler when debug messages are disabled by the logging rules of the system, like on Fedora.
  QLoggingCategory *default_category = QLoggingCategory::defaultCategory();
  const bool debug_enabled = default_category->isDebugEnabled();
  default_category->setEnabled(QtDebugMsg, true);
  const QtMessageHandler original_message_handler = qInstallMessageHandler(&CaptureMessage);

  discord_rpc.UpdatePresence(presence);
  WaitFor([]() { return !captured_messages.isEmpty(); }, 2000);
  const QStringList error_messages = captured_messages;
  captured_messages.clear();

  discord_rpc.UpdatePresence(presence);
  WaitFor([&messages]() { return messages == 3; }, 2000);
  WaitFor([]() { return false; }, 100);

  qInstallMessageHandler(original_message_handler);
  default_category->setEnabled(QtDebugMsg, debug_enabled);

  ASSERT_EQ(1, error_messages.count());
  EXPECT_TRUE(error_messages.first().contains("SET_ACTIVITY"_L1)) << error_messages.first().toStdString();
  EXPECT_TRUE(error_messages.first().contains("child activity fails"_L1)) << error_messages.first().toStdString();
  EXPECT_TRUE(error_messages.first().contains("4000"_L1)) << error_messages.first().toStdString();

  // An accepted presence is not logged, and the connection is kept after the error.
  EXPECT_EQ(3, messages);
  EXPECT_TRUE(captured_messages.isEmpty()) << captured_messages.join(u'\n').toStdString();
  EXPECT_TRUE(discord_rpc.IsConnected());

}
