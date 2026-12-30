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

#include <memory>

#include <QObject>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QHash>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QRegularExpression>
#include <QRegularExpressionMatch>
#include <QThread>
#include <QMetaObject>
#include <QCoreApplication>
#include <QSignalSpy>

#include <taglib/tbytevector.h>
#include <taglib/tiostream.h>

#include "tagger/streamtagreader.h"
#include "redirectingserver.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// How the server replies.
enum class ServerMode {
  // With the requested range.
  Ranges,
  // With the whole file, like a server which doesn't support ranges.
  WholeFile,
  // With the requested range for the first request, and an error for the other requests.
  ErrorAfterFirstRequest,
  // With a range which starts after the requested range.
  WrongRange,
  // With the requested range, but with less data.
  ShortRange,
};

// Serves a file, as set by the server mode.
class FakeRangeHttpServer : public QObject {
 public:
  explicit FakeRangeHttpServer(const QByteArray &file_data, const ServerMode mode, QObject *parent = nullptr) : QObject(parent), server_(new QTcpServer(this)), file_data_(file_data), mode_(mode), num_requests_(0) {
    QObject::connect(server_, &QTcpServer::newConnection, this, [this]() { NewConnection(); });
  }

  bool Listen() { return server_->listen(QHostAddress::LocalHost); }
  QUrl Url() const { return QUrl(u"http://127.0.0.1:%1/file.mp3"_s.arg(server_->serverPort())); }

 private:
  void NewConnection() {
    while (QTcpSocket *socket = server_->nextPendingConnection()) {
      QObject::connect(socket, &QTcpSocket::readyRead, this, [this, socket]() { ReadyRead(socket); });
      QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    }
  }

  void ReadyRead(QTcpSocket *socket) {

    QByteArray &request = buffers_[socket];
    request.append(socket->readAll());
    if (!request.contains("\r\n\r\n")) return;

    static const QRegularExpression range_regex(u"Range: bytes=(\\d+)-(\\d+)"_s, QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = range_regex.match(QString::fromLatin1(request));
    buffers_.remove(socket);

    ++num_requests_;
    QByteArray response;
    if (mode_ == ServerMode::ErrorAfterFirstRequest && num_requests_ > 1) {
      response = "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    }
    else if (mode_ != ServerMode::WholeFile && match.hasMatch()) {
      const qsizetype start = match.captured(1).toLongLong() + (mode_ == ServerMode::WrongRange ? 1 : 0);
      const qsizetype end = match.captured(2).toLongLong();
      const QByteArray body = file_data_.mid(start, end - start + 1 - (mode_ == ServerMode::ShortRange ? 10 : 0));
      response = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes " + QByteArray::number(start) + '-' + QByteArray::number(end) + '/' + QByteArray::number(file_data_.size()) + "\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    }
    else {
      response = "HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(file_data_.size()) + "\r\nConnection: close\r\n\r\n" + file_data_;
    }
    socket->write(response);
    socket->disconnectFromHost();

  }

  QTcpServer *server_;
  const QByteArray file_data_;
  const ServerMode mode_;
  int num_requests_;
  QHash<QTcpSocket*, QByteArray> buffers_;
};

QByteArray TestFileData() {

  QByteArray data(100000, '\0');
  for (qsizetype i = 0; i < data.size(); ++i) {
    data[i] = static_cast<char>(i % 251);
  }
  return data;

}

QByteArray ToQByteArray(const TagLib::ByteVector &bytes) {
  return QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size()));
}

// Runs the server in its own thread, since the thread reading the stream is blocked while waiting for a reply.
class FakeRangeHttpServerThread {
 public:
  explicit FakeRangeHttpServerThread(const QByteArray &file_data, const ServerMode mode) : server_(new FakeRangeHttpServer(file_data, mode)) {

    server_->moveToThread(&thread_);
    thread_.start();

  }

  ~FakeRangeHttpServerThread() {

    QMetaObject::invokeMethod(server_, [this]() { delete server_; }, Qt::BlockingQueuedConnection);
    thread_.quit();
    thread_.wait();

  }

  bool Listen() {

    bool success = false;
    QMetaObject::invokeMethod(server_, [this, &success]() { success = server_->Listen(); }, Qt::BlockingQueuedConnection);
    return success;

  }

  QUrl Url() const { return server_->Url(); }

 private:
  QThread thread_;
  FakeRangeHttpServer *server_;
};

void TestReadBlocks(const ServerMode mode) {

  const QByteArray file_data = TestFileData();
  FakeRangeHttpServerThread server(file_data, mode);
  ASSERT_TRUE(server.Listen());

  StreamTagReader reader(server.Url(), u"file.mp3"_s, static_cast<quint64>(file_data.size()), QString(), QString());

  // The end of the file is read first, so the cache only has the requested range.
  reader.seek(-8192, TagLib::IOStream::End);
  EXPECT_EQ(file_data.right(8192), ToQByteArray(reader.readBlock(8192)));
  EXPECT_EQ(static_cast<TagLibOffsetType>(file_data.size()), reader.tell());
  EXPECT_EQ(8192U, reader.cached_bytes());

  reader.seek(1000, TagLib::IOStream::Beginning);
  EXPECT_EQ(file_data.mid(1000, 1024), ToQByteArray(reader.readBlock(1024)));
  EXPECT_EQ(2024, reader.tell());

  // Reading again is from the cache.
  const int num_requests = reader.num_requests();
  reader.seek(-4096, TagLib::IOStream::End);
  EXPECT_EQ(file_data.right(4096), ToQByteArray(reader.readBlock(4096)));
  EXPECT_EQ(num_requests, reader.num_requests());
  EXPECT_FALSE(reader.has_error());

}

struct ReadResult {
  QByteArray data;
  bool has_error = false;
  QString error_string;
};

// Reads the start of the stream in another thread, since the servers are in this thread, which has to process their events.
ReadResult ReadInThread(const QUrl &url, const QByteArray &file_data, const QString &access_token) {

  ReadResult result;
  std::unique_ptr<QThread> thread(QThread::create([&url, &file_data, &access_token, &result]() {
    StreamTagReader reader(url, u"file.mp3"_s, static_cast<quint64>(file_data.size()), access_token.isEmpty() ? QString() : u"Bearer"_s, access_token);
    result.data = ToQByteArray(reader.readBlock(1024));
    result.has_error = reader.has_error();
    result.error_string = reader.error_string();
  }));
  QSignalSpy spy_finished(&*thread, &QThread::finished);
  thread->start();
  EXPECT_TRUE(spy_finished.count() == 1 || spy_finished.wait(10000));
  thread->wait();
  return result;

}

}  // namespace

TEST(StreamTagReaderTest, ReadsRequestedRanges) {

  TestReadBlocks(ServerMode::Ranges);

}

// Regression test: a server which doesn't support ranges replies with the whole file, which was cached at the requested position, past the end of the cache.
TEST(StreamTagReaderTest, ReadsRequestedRangesFromWholeFile) {

  TestReadBlocks(ServerMode::WholeFile);

}

// Regression test: the events of the reading thread were processed while waiting for a reply, so the tagger client could exit in the middle of reading a stream.
TEST(StreamTagReaderTest, EventsOfReadingThreadAreNotProcessedWhileReading) {

  const QByteArray file_data = TestFileData();
  FakeRangeHttpServerThread server(file_data, ServerMode::Ranges);
  ASSERT_TRUE(server.Listen());

  StreamTagReader reader(server.Url(), u"file.mp3"_s, static_cast<quint64>(file_data.size()), QString(), QString());

  QObject context;
  bool event_processed = false;
  QMetaObject::invokeMethod(&context, [&event_processed]() { event_processed = true; }, Qt::QueuedConnection);

  EXPECT_EQ(file_data.left(1024), ToQByteArray(reader.readBlock(1024)));
  EXPECT_FALSE(event_processed);

  QCoreApplication::processEvents();
  EXPECT_TRUE(event_processed);

}

// Regression test: a request which failed after the first request was read as the end of the stream without an error, so the tags were read as incomplete without an error.
TEST(StreamTagReaderTest, FailedRequestIsError) {

  const QByteArray file_data = TestFileData();
  FakeRangeHttpServerThread server(file_data, ServerMode::ErrorAfterFirstRequest);
  ASSERT_TRUE(server.Listen());

  StreamTagReader reader(server.Url(), u"file.mp3"_s, static_cast<quint64>(file_data.size()), QString(), QString());

  EXPECT_EQ(file_data.left(1024), ToQByteArray(reader.readBlock(1024)));
  EXPECT_FALSE(reader.has_error());

  EXPECT_TRUE(reader.readBlock(1024).isEmpty());
  EXPECT_TRUE(reader.has_error());
  EXPECT_FALSE(reader.error_string().isEmpty());

  // No more requests are made after the error.
  const int num_requests = reader.num_requests();
  reader.seek(50000, TagLib::IOStream::Beginning);
  EXPECT_TRUE(reader.readBlock(1024).isEmpty());
  EXPECT_EQ(num_requests, reader.num_requests());

}

// Regression test: the data of a reply with another range than the requested range was cached at the requested position.
TEST(StreamTagReaderTest, WrongRangeIsError) {

  const QByteArray file_data = TestFileData();
  FakeRangeHttpServerThread server(file_data, ServerMode::WrongRange);
  ASSERT_TRUE(server.Listen());

  StreamTagReader reader(server.Url(), u"file.mp3"_s, static_cast<quint64>(file_data.size()), QString(), QString());

  EXPECT_TRUE(reader.readBlock(1024).isEmpty());
  EXPECT_TRUE(reader.has_error());
  EXPECT_EQ(0U, reader.cached_bytes());

}

// Regression test: a reply with less data than requested was read as the end of the stream without an error.
TEST(StreamTagReaderTest, ShortRangeIsError) {

  const QByteArray file_data = TestFileData();
  FakeRangeHttpServerThread server(file_data, ServerMode::ShortRange);
  ASSERT_TRUE(server.Listen());

  StreamTagReader reader(server.Url(), u"file.mp3"_s, static_cast<quint64>(file_data.size()), QString(), QString());

  EXPECT_EQ(file_data.left(1014), ToQByteArray(reader.readBlock(1024)));
  EXPECT_TRUE(reader.has_error());

}

// Regression test: the access token was sent to another server when the server redirected to it.
TEST(StreamTagReaderTest, AccessTokenIsNotSentToOtherServer) {

  const QByteArray file_data = TestFileData();
  RedirectingServer server;
  RedirectingServer other_server;
  ASSERT_TRUE(server.Listen());
  ASSERT_TRUE(other_server.Listen());
  server.set_redirect_url(other_server.Url(u"/target"_s));
  other_server.set_reply(file_data);

  const ReadResult result = ReadInThread(server.Url(u"/file.mp3"_s), file_data, u"secret"_s);
  EXPECT_TRUE(result.data.isEmpty());
  EXPECT_TRUE(result.has_error);
  EXPECT_TRUE(result.error_string.contains(u"127.0.0.1"_s));
  EXPECT_EQ(1, server.requests().count());
  EXPECT_TRUE(other_server.requests().isEmpty());

}

TEST(StreamTagReaderTest, RedirectToSameServerIsFollowedWithAccessToken) {

  const QByteArray file_data = TestFileData();
  RedirectingServer server;
  ASSERT_TRUE(server.Listen());
  server.set_redirect_url(server.Url(u"/target"_s));
  server.set_reply(file_data);

  const ReadResult result = ReadInThread(server.Url(u"/file.mp3"_s), file_data, u"secret"_s);
  EXPECT_FALSE(result.has_error);
  EXPECT_EQ(file_data.left(1024), result.data);
  EXPECT_EQ(2, server.requests().count());

}

TEST(StreamTagReaderTest, RedirectToOtherServerIsFollowedWithoutAccessToken) {

  const QByteArray file_data = TestFileData();
  RedirectingServer server;
  RedirectingServer other_server;
  ASSERT_TRUE(server.Listen());
  ASSERT_TRUE(other_server.Listen());
  server.set_redirect_url(other_server.Url(u"/target"_s));
  other_server.set_reply(file_data);

  const ReadResult result = ReadInThread(server.Url(u"/file.mp3"_s), file_data, QString());
  EXPECT_FALSE(result.has_error);
  EXPECT_EQ(file_data.left(1024), result.data);
  EXPECT_EQ(1, other_server.requests().count());

}
