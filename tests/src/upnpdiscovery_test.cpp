#include "gtest_include.h"

#include <QHostAddress>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QUrl>

#include "engine/upnpdiscovery_android.h"

namespace {

const QHostAddress kReceiver(QStringLiteral("192.0.2.10"));
const QUrl kLocation(QStringLiteral("http://192.0.2.10:8080/device/description.xml"));
const QByteArray kDescription = R"xml(<?xml version="1.0"?>
<root xmlns="urn:schemas-upnp-org:device-1-0">
  <device>
    <deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType>
    <friendlyName>Living room</friendlyName>
    <UDN>uuid:receiver</UDN>
    <serviceList>
      <service><serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType><controlURL>/transport</controlURL></service>
      <service><serviceType>urn:schemas-upnp-org:service:RenderingControl:1</serviceType><controlURL>volume</controlURL></service>
    </serviceList>
  </device>
</root>)xml";

}  // namespace

class UpnpDiscoveryTest : public ::testing::Test {
 protected:
  static void Probe(UpnpDiscovery &discovery, const QUrl &location) {
    discovery.FetchDescription(location, QHostAddress::LocalHost, QHostAddress::LocalHost);
  }
};

TEST_F(UpnpDiscoveryTest, AcceptsOnlySenderOwnedSsdpLocations) {
  const QByteArray response = "HTTP/1.1 200 OK\r\nLOCATION: http://192.0.2.10:8080/device/description.xml\r\n\r\n";
  EXPECT_EQ(UpnpDiscovery::ResponseLocation(response, kReceiver), kLocation);
  EXPECT_TRUE(UpnpDiscovery::ResponseLocation(response, QHostAddress(QStringLiteral("192.0.2.11"))).isEmpty());
  EXPECT_TRUE(UpnpDiscovery::ResponseLocation("HTTP/1.1 200 OK\r\nLOCATION: http://user:pass@192.0.2.10/\r\n\r\n", kReceiver).isEmpty());
  EXPECT_TRUE(UpnpDiscovery::ResponseLocation("HTTP/1.1 200 OK\r\nLOCATION: http://example.com/\r\n\r\n", kReceiver).isEmpty());
  EXPECT_TRUE(UpnpDiscovery::ResponseLocation("HTTP/1.1 200 OK\r\nLOCATION: http://192.0.2.10/\r\nLOCATION: http://192.0.2.10/a\r\n\r\n", kReceiver).isEmpty());
  EXPECT_TRUE(UpnpDiscovery::ResponseLocation("HTTP/1.1 2000 Bad\r\nLOCATION: http://192.0.2.10/\r\n\r\n", kReceiver).isEmpty());
}

TEST_F(UpnpDiscoveryTest, ParsesServicesAndResolvesRelativeUrls) {
  UpnpRenderer renderer;
  ASSERT_TRUE(UpnpDiscovery::ParseDescription(kDescription, kLocation, kReceiver, &renderer));
  EXPECT_EQ(renderer.name, QStringLiteral("Living room"));
  EXPECT_EQ(renderer.udn, QStringLiteral("uuid:receiver"));
  EXPECT_EQ(renderer.address, kReceiver);
  EXPECT_EQ(renderer.transport_url, QUrl(QStringLiteral("http://192.0.2.10:8080/transport")));
  EXPECT_EQ(renderer.rendering_url, QUrl(QStringLiteral("http://192.0.2.10:8080/device/volume")));
  EXPECT_EQ(renderer.transport_type, QStringLiteral("urn:schemas-upnp-org:service:AVTransport:1"));
}

TEST_F(UpnpDiscoveryTest, RejectsCrossHostControlsAndMalformedDescriptions) {
  UpnpRenderer renderer;
  QByteArray description = kDescription;
  description.replace("/transport", "http://192.0.2.11/transport");
  EXPECT_FALSE(UpnpDiscovery::ParseDescription(description, kLocation, kReceiver, &renderer));
  description = kDescription;
  description.replace("<device>", "<URLBase>http://192.0.2.11/</URLBase><device>");
  EXPECT_FALSE(UpnpDiscovery::ParseDescription(description, kLocation, kReceiver, &renderer));
  EXPECT_FALSE(UpnpDiscovery::ParseDescription(kDescription + "<extra/>", kLocation, kReceiver, &renderer));
  EXPECT_FALSE(UpnpDiscovery::ParseDescription(QByteArray(256 * 1024 + 1, 'x'), kLocation, kReceiver, &renderer));
}

TEST_F(UpnpDiscoveryTest, ParsesEmbeddedRendererWithoutMixingParentServices) {
  const QByteArray xml = R"xml(<root><device>
    <deviceType>urn:schemas-upnp-org:device:MediaServer:1</deviceType><friendlyName>Parent</friendlyName><UDN>parent</UDN>
    <deviceList><device>
      <deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType><friendlyName>Child</friendlyName><UDN>child</UDN>
      <serviceList><service><serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType><controlURL>/child</controlURL></service></serviceList>
    </device></deviceList>
  </device></root>)xml";
  UpnpRenderer renderer;
  ASSERT_TRUE(UpnpDiscovery::ParseDescription(xml, kLocation, kReceiver, &renderer));
  EXPECT_EQ(renderer.name, QStringLiteral("Child"));
  EXPECT_TRUE(renderer.rendering_url.isEmpty());
}

TEST_F(UpnpDiscoveryTest, FetchesDescriptionAndReportsRenderer) {
  QTcpServer server;
  ASSERT_TRUE(server.listen(QHostAddress::LocalHost));
  QObject::connect(&server, &QTcpServer::newConnection, &server, [&server]() {
    QTcpSocket *socket = server.nextPendingConnection();
    QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket]() {
      socket->readAll();
      socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(kDescription.size()) + "\r\nConnection: close\r\n\r\n" + kDescription);
      socket->disconnectFromHost();
    });
  });
  UpnpDiscovery discovery;
  QString found_name;
  QHostAddress local;
  QObject::connect(&discovery, &UpnpDiscovery::RendererFound, &discovery, [&](const UpnpRenderer &renderer) {
    found_name = renderer.name;
    local = renderer.local_address;
  });
  QSignalSpy finished(&discovery, &UpnpDiscovery::Finished);
  Probe(discovery, QUrl(QStringLiteral("http://127.0.0.1:%1/description.xml").arg(server.serverPort())));
  ASSERT_TRUE(QTest::qWaitFor([&]() { return finished.size() == 1; }, 2000));
  EXPECT_EQ(found_name, QStringLiteral("Living room"));
  EXPECT_EQ(local, QHostAddress(QHostAddress::LocalHost));
}

TEST_F(UpnpDiscoveryTest, DoesNotFollowDescriptionRedirects) {
  QTcpServer server;
  ASSERT_TRUE(server.listen(QHostAddress::LocalHost));
  int connections = 0;
  QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
    ++connections;
    QTcpSocket *socket = server.nextPendingConnection();
    QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, &server]() {
      socket->readAll();
      socket->write("HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:" + QByteArray::number(server.serverPort()) + "/other\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
      socket->disconnectFromHost();
    });
  });
  UpnpDiscovery discovery;
  int found = 0;
  QObject::connect(&discovery, &UpnpDiscovery::RendererFound, &discovery, [&](const UpnpRenderer &) { ++found; });
  QSignalSpy finished(&discovery, &UpnpDiscovery::Finished);
  Probe(discovery, QUrl(QStringLiteral("http://127.0.0.1:%1/description.xml").arg(server.serverPort())));
  ASSERT_TRUE(QTest::qWaitFor([&]() { return finished.size() == 1; }, 2000));
  EXPECT_EQ(found, 0);
  EXPECT_EQ(connections, 1);
}

TEST_F(UpnpDiscoveryTest, StoppingCancelsPendingRequestsWithoutReportingCompletion) {
  QTcpServer server;
  ASSERT_TRUE(server.listen(QHostAddress::LocalHost));
  UpnpDiscovery discovery;
  QSignalSpy finished(&discovery, &UpnpDiscovery::Finished);
  int found = 0;
  QObject::connect(&discovery, &UpnpDiscovery::RendererFound, &discovery, [&](const UpnpRenderer &) { ++found; });
  Probe(discovery, QUrl(QStringLiteral("http://127.0.0.1:%1/description.xml").arg(server.serverPort())));
  discovery.Stop();
  QTest::qWait(50);
  EXPECT_EQ(finished.size(), 0);
  EXPECT_EQ(found, 0);
}
