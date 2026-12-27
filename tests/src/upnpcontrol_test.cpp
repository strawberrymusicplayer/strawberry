#include "gtest_include.h"

#include <functional>
#include <memory>

#include <QHostAddress>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QUrl>

#include "engine/upnpcontrol_android.h"

namespace {

QByteArray Response(const QByteArray &action, const QByteArray &contents = {}) {
  const QByteArray body = "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><u:" + action +
                          "Response xmlns:u=\"urn:schemas-upnp-org:service:AVTransport:1\">" + contents +
                          "</u:" + action + "Response></s:Body></s:Envelope>";
  return "HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
}

class FakeRenderer : public QObject {
 public:
  FakeRenderer() {
    QObject::connect(&server_, &QTcpServer::newConnection, this, [this]() {
      QTcpSocket *socket = server_.nextPendingConnection();
      socket_ = socket;
      const auto data = std::make_shared<QByteArray>();
      QObject::connect(socket, &QTcpSocket::readyRead, this, [this, socket, data]() {
        data->append(socket->readAll());
        const qsizetype end = data->indexOf("\r\n\r\n");
        if (end < 0) return;
        int length = -1;
        for (const QByteArray &line : data->left(end).split('\n')) {
          if (line.toLower().startsWith("content-length:")) length = line.mid(line.indexOf(':') + 1).trimmed().toInt();
        }
        if (length < 0 || data->size() < end + 4 + length) return;
        requests.append(*data);
        const QByteArray response = responder ? responder(requests.size()) : QByteArray();
        if (!response.isEmpty()) {
          socket->write(response);
          socket->disconnectFromHost();
        }
      });
    });
  }

  bool Start() { return server_.listen(QHostAddress::LocalHost); }
  void Respond(const QByteArray &response) {
    if (socket_) {
      socket_->write(response);
      socket_->disconnectFromHost();
    }
  }
  UpnpRenderer renderer() const {
    UpnpRenderer result;
    result.address = QHostAddress::LocalHost;
    result.local_address = QHostAddress::LocalHost;
    result.transport_url = QUrl(QStringLiteral("http://127.0.0.1:%1/transport").arg(server_.serverPort()));
    result.transport_type = QStringLiteral("urn:schemas-upnp-org:service:AVTransport:1");
    return result;
  }

  QList<QByteArray> requests;
  std::function<QByteArray(int)> responder;

 private:
  QTcpServer server_;
  QPointer<QTcpSocket> socket_;
};

}  // namespace

TEST(UpnpControlTest, SerializesCommandsAndEscapesUri) {
  FakeRenderer server;
  ASSERT_TRUE(server.Start());
  server.responder = [](int index) { return Response(index == 1 ? "SetAVTransportURI" : "Play"); };
  UpnpControl control(server.renderer());
  QList<bool> results;
  const auto callback = [&results](const UpnpControl::Result &result) { results.append(result.success); };
  control.SetUri(QUrl(QStringLiteral("http://127.0.0.1:1234/audio&track")), callback);
  control.Play(callback);
  ASSERT_TRUE(QTest::qWaitFor([&]() { return results.size() == 2; }, 2000));
  ASSERT_EQ(server.requests.size(), 2);
  EXPECT_TRUE(results[0]);
  EXPECT_TRUE(results[1]);
  EXPECT_TRUE(server.requests[0].contains("#SetAVTransportURI"));
  EXPECT_TRUE(server.requests[0].contains("<CurrentURI>http://127.0.0.1:1234/audio&amp;track</CurrentURI>"));
  EXPECT_TRUE(server.requests[1].contains("#Play"));
}

TEST(UpnpControlTest, ParsesPositionAndReportsSoapFault) {
  FakeRenderer server;
  ASSERT_TRUE(server.Start());
  server.responder = [](int index) -> QByteArray {
    if (index == 1) return Response("GetPositionInfo", "<TrackDuration>00:04:12</TrackDuration><RelTime>00:01:23</RelTime>");
    const QByteArray body = "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><s:Fault><detail><UPnPError><errorCode>711</errorCode></UPnPError></detail></s:Fault></s:Body></s:Envelope>";
    return "HTTP/1.1 500 Error\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
  };
  UpnpControl control(server.renderer());
  QList<UpnpControl::Result> results;
  const auto callback = [&results](const UpnpControl::Result &result) { results.append(result); };
  control.GetPositionInfo(callback);
  control.Seek(83000000000LL, callback);
  ASSERT_TRUE(QTest::qWaitFor([&]() { return results.size() == 2; }, 2000));
  EXPECT_TRUE(results[0].success);
  EXPECT_EQ(results[0].values.value(QStringLiteral("RelTime")), QStringLiteral("00:01:23"));
  EXPECT_FALSE(results[1].success);
  EXPECT_TRUE(results[1].error.contains(QStringLiteral("711")));
  EXPECT_TRUE(server.requests[1].contains("<Target>00:01:23</Target>"));
}

TEST(UpnpControlTest, RejectsPrivateOrRemoteSourceUrlsAndInvalidService) {
  FakeRenderer server;
  ASSERT_TRUE(server.Start());
  UpnpControl control(server.renderer());
  QList<bool> results;
  const auto callback = [&results](const UpnpControl::Result &result) { results.append(result.success); };
  control.SetUri(QUrl(QStringLiteral("http://user:password@127.0.0.1:1234/a")), callback);
  control.SetUri(QUrl(QStringLiteral("http://192.0.2.1:1234/a")), callback);
  control.SetUri(QUrl(QStringLiteral("http://127.0.0.1:1234/a?token=secret")), callback);
  control.GetVolume(callback);
  ASSERT_EQ(results.size(), 4);
  for (const bool success : results) EXPECT_FALSE(success);
  EXPECT_TRUE(server.requests.isEmpty());
}

TEST(UpnpControlTest, CancelStopsPendingCommandsWithoutCallbacks) {
  FakeRenderer server;
  ASSERT_TRUE(server.Start());
  UpnpControl control(server.renderer());
  int callbacks = 0;
  const auto callback = [&callbacks](const UpnpControl::Result &) { ++callbacks; };
  control.Play(callback);
  control.Pause(callback);
  ASSERT_TRUE(QTest::qWaitFor([&]() { return server.requests.size() == 1; }, 2000));
  control.Cancel();
  QTest::qWait(50);
  EXPECT_EQ(callbacks, 0);
  EXPECT_EQ(server.requests.size(), 1);
}

TEST(UpnpControlTest, RejectsInvalidResponseAndDoesNotFollowRedirects) {
  FakeRenderer server;
  ASSERT_TRUE(server.Start());
  server.responder = [](int index) -> QByteArray {
    if (index == 1) {
      const QByteArray body = "<root><u:PlayResponse xmlns:u=\"urn:schemas-upnp-org:service:AVTransport:1\"/></root>";
      return "HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    }
    return "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1/other\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  };
  UpnpControl control(server.renderer());
  QList<bool> results;
  const auto callback = [&results](const UpnpControl::Result &result) { results.append(result.success); };
  control.Play(callback);
  control.Play(callback);
  ASSERT_TRUE(QTest::qWaitFor([&]() { return results.size() == 2; }, 2000));
  EXPECT_FALSE(results[0]);
  EXPECT_FALSE(results[1]);
  EXPECT_EQ(server.requests.size(), 2);
}

TEST(UpnpControlTest, ClearsQueuedCommandsWithoutOvertakingInFlightRequest) {
  FakeRenderer server;
  ASSERT_TRUE(server.Start());
  UpnpControl control(server.renderer());
  server.responder = [](int index) { return index == 1 ? QByteArray() : Response("Stop"); };
  int old_callbacks = 0;
  control.Play([&](const UpnpControl::Result &) { ++old_callbacks; });
  control.Pause([&](const UpnpControl::Result &) { ++old_callbacks; });
  ASSERT_TRUE(QTest::qWaitFor([&]() { return server.requests.size() == 1; }, 2000));
  control.ClearPending();
  bool stopped = false;
  control.Stop([&](const UpnpControl::Result &result) { stopped = result.success; });
  QTest::qWait(50);
  EXPECT_EQ(server.requests.size(), 1);
  EXPECT_EQ(old_callbacks, 0);
  server.Respond(Response("Play"));
  ASSERT_TRUE(QTest::qWaitFor([&]() { return stopped; }, 2000));
  ASSERT_EQ(server.requests.size(), 2);
  EXPECT_TRUE(server.requests[1].contains("#Stop"));
  EXPECT_EQ(old_callbacks, 0);
}
