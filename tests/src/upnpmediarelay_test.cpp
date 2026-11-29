#include "gtest_include.h"

#include <QHostAddress>
#include <QSignalSpy>
#include <QTemporaryFile>
#include <QTcpSocket>
#include <QTest>

#include "engine/upnpmediarelay_android.h"

namespace {

QByteArray Request(UpnpMediaRelay &relay, const QByteArray &request) {
  QTcpSocket socket;
  socket.connectToHost(QHostAddress::LocalHost, relay.serverPort());
  if (!socket.waitForConnected(1000)) return {};
  socket.write(request);
  QByteArray response;
  if (!QTest::qWaitFor([&]() {
        response += socket.readAll();
        return socket.state() == QAbstractSocket::UnconnectedState;
      }, 2000)) return {};
  response += socket.readAll();
  return response;
}

}  // namespace

TEST(UpnpMediaRelayTest, ServesSelectedTrackAndByteRanges) {
  QTemporaryFile file;
  ASSERT_TRUE(file.open());
  ASSERT_EQ(file.write("0123456789"), 10);
  ASSERT_TRUE(file.flush());
  UpnpMediaRelay relay;
  QString error;
  ASSERT_TRUE(relay.Start(file.fileName(), "audio/flac", QHostAddress::LocalHost, QHostAddress::LocalHost, &error)) << error.toStdString();
  const QByteArray path = relay.url().path().toLatin1();

  const QByteArray full = Request(relay, "GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n");
  EXPECT_TRUE(full.startsWith("HTTP/1.1 200 OK"));
  EXPECT_TRUE(full.contains("Content-Type: audio/flac\r\n"));
  EXPECT_TRUE(full.endsWith("\r\n\r\n0123456789"));

  const QByteArray range = Request(relay, "GET " + path + " HTTP/1.1\r\nHost: localhost\r\nRange: bytes=3-5\r\n\r\n");
  EXPECT_TRUE(range.startsWith("HTTP/1.1 206 Partial Content"));
  EXPECT_TRUE(range.contains("Content-Range: bytes 3-5/10\r\n"));
  EXPECT_TRUE(range.endsWith("\r\n\r\n345"));

  const QByteArray suffix = Request(relay, "GET " + path + " HTTP/1.1\r\nHost: localhost\r\nRange: bytes=-2\r\n\r\n");
  EXPECT_TRUE(suffix.endsWith("\r\n\r\n89"));

  const QByteArray head = Request(relay, "HEAD " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n");
  EXPECT_TRUE(head.contains("Content-Length: 10\r\n"));
  EXPECT_TRUE(head.endsWith("\r\n\r\n"));
}

TEST(UpnpMediaRelayTest, RejectsOtherPathsAndInvalidRanges) {
  QTemporaryFile file;
  ASSERT_TRUE(file.open());
  ASSERT_EQ(file.write("0123456789"), 10);
  ASSERT_TRUE(file.flush());
  UpnpMediaRelay relay;
  QString error;
  ASSERT_TRUE(relay.Start(file.fileName(), "audio/flac", QHostAddress::LocalHost, QHostAddress::LocalHost, &error));
  const QByteArray path = relay.url().path().toLatin1();
  EXPECT_TRUE(Request(relay, "GET /wrong HTTP/1.1\r\nHost: localhost\r\n\r\n").startsWith("HTTP/1.1 404"));
  for (const QByteArray &range : {QByteArray("bytes=10-"), QByteArray("bytes=1-2,4-5"), QByteArray("bytes=-0"), QByteArray("bytes=5-3")}) {
    EXPECT_TRUE(Request(relay, "GET " + path + " HTTP/1.1\r\nHost: localhost\r\nRange: " + range + "\r\n\r\n").startsWith("HTTP/1.1 416"));
  }
  relay.Stop();
  EXPECT_FALSE(relay.isListening());
  EXPECT_TRUE(relay.url().isEmpty());
}

TEST(UpnpMediaRelayTest, RejectsInvalidSourceAndReceiver) {
  UpnpMediaRelay relay;
  QString error;
  EXPECT_FALSE(relay.Start(QStringLiteral("/nonexistent-upnp-test-file"), "audio/flac", QHostAddress::LocalHost, QHostAddress::LocalHost, &error));
  EXPECT_FALSE(error.isEmpty());
  QTemporaryFile file;
  ASSERT_TRUE(file.open());
  EXPECT_FALSE(relay.Start(file.fileName(), "audio/flac\r\nInjected: x", QHostAddress::LocalHost, QHostAddress::LocalHost, &error));
  EXPECT_FALSE(relay.isListening());
}

TEST(UpnpMediaRelayTest, RejectsConnectionsFromOtherAddresses) {
  QTemporaryFile file;
  ASSERT_TRUE(file.open());
  ASSERT_EQ(file.write("private audio"), 13);
  ASSERT_TRUE(file.flush());
  UpnpMediaRelay relay;
  QString error;
  ASSERT_TRUE(relay.Start(file.fileName(), "audio/flac", QHostAddress::LocalHost, QHostAddress(QStringLiteral("127.0.0.2")), &error));
  const QByteArray response = Request(relay, "GET " + relay.url().path().toLatin1() + " HTTP/1.1\r\nHost: localhost\r\n\r\n");
  EXPECT_FALSE(response.contains("private audio"));
}

TEST(UpnpMediaRelayTest, StreamsFilesLargerThanSocketBuffer) {
  QTemporaryFile file;
  ASSERT_TRUE(file.open());
  const QByteArray contents(512 * 1024, 'x');
  ASSERT_EQ(file.write(contents), contents.size());
  ASSERT_TRUE(file.flush());
  UpnpMediaRelay relay;
  QString error;
  ASSERT_TRUE(relay.Start(file.fileName(), "audio/flac", QHostAddress::LocalHost, QHostAddress::LocalHost, &error));
  const QByteArray response = Request(relay, "GET " + relay.url().path().toLatin1() + " HTTP/1.1\r\nHost: localhost\r\n\r\n");
  EXPECT_TRUE(response.startsWith("HTTP/1.1 200 OK"));
  EXPECT_TRUE(response.endsWith(contents));
}

TEST(UpnpMediaRelayTest, ReplacingTrackInvalidatesPreviousUrl) {
  QTemporaryFile first;
  QTemporaryFile second;
  ASSERT_TRUE(first.open());
  ASSERT_TRUE(second.open());
  ASSERT_EQ(first.write("first"), 5);
  ASSERT_EQ(second.write("second"), 6);
  ASSERT_TRUE(first.flush());
  ASSERT_TRUE(second.flush());
  UpnpMediaRelay relay;
  QString error;
  ASSERT_TRUE(relay.Start(first.fileName(), "audio/flac", QHostAddress::LocalHost, QHostAddress::LocalHost, &error));
  const QByteArray old_path = relay.url().path().toLatin1();
  ASSERT_TRUE(relay.Start(second.fileName(), "audio/flac", QHostAddress::LocalHost, QHostAddress::LocalHost, &error));
  EXPECT_NE(old_path, relay.url().path().toLatin1());
  EXPECT_TRUE(Request(relay, "GET " + old_path + " HTTP/1.1\r\nHost: localhost\r\n\r\n").startsWith("HTTP/1.1 404"));
  EXPECT_TRUE(Request(relay, "GET " + relay.url().path().toLatin1() + " HTTP/1.1\r\nHost: localhost\r\n\r\n").endsWith("\r\n\r\nsecond"));
}

TEST(UpnpMediaRelayTest, ReportsTrackThatDisappearsBeforeRequest) {
  QTemporaryFile file;
  ASSERT_TRUE(file.open());
  UpnpMediaRelay relay;
  QString error;
  ASSERT_TRUE(relay.Start(file.fileName(), "audio/flac", QHostAddress::LocalHost, QHostAddress::LocalHost, &error));
  ASSERT_TRUE(file.remove());
  QSignalSpy errors(&relay, &UpnpMediaRelay::Error);
  const QByteArray response = Request(relay, "GET " + relay.url().path().toLatin1() + " HTTP/1.1\r\nHost: localhost\r\n\r\n");
  EXPECT_TRUE(response.startsWith("HTTP/1.1 500"));
  EXPECT_EQ(errors.size(), 1);
}
