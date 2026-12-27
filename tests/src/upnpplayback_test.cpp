#include "gtest_include.h"

#include <memory>

#include <QHostAddress>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryFile>
#include <QTest>
#include <QUrl>

#include "engine/upnpplayback_android.h"

namespace {

class FakeTransport : public QObject {
 public:
  FakeTransport() {
    QObject::connect(&server_, &QTcpServer::newConnection, this, [this]() {
      QTcpSocket *socket = server_.nextPendingConnection();
      const auto data = std::make_shared<QByteArray>();
      QObject::connect(socket, &QTcpSocket::readyRead, this, [this, socket, data]() {
        data->append(socket->readAll());
        const qsizetype end = data->indexOf("\r\n\r\n");
        if (end < 0) return;
        int length = -1;
        QByteArray action;
        for (const QByteArray &line : data->left(end).split('\n')) {
          if (line.toLower().startsWith("content-length:")) length = line.mid(line.indexOf(':') + 1).trimmed().toInt();
          if (line.toLower().startsWith("soapaction:")) {
            const qsizetype hash = line.indexOf('#');
            action = line.mid(hash + 1).trimmed();
            if (action.endsWith('"')) action.chop(1);
          }
        }
        if (length < 0 || data->size() < end + 4 + length) return;
        actions.append(action);
        if (action == "Play") transport = "PLAYING";
        else if (action == "Pause") transport = "PAUSED_PLAYBACK";
        else if (action == "Stop") transport = "STOPPED";
        if (action == failed_action) {
          const QByteArray body = "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><s:Fault><detail><UPnPError><errorCode>711</errorCode></UPnPError></detail></s:Fault></s:Body></s:Envelope>";
          socket->write("HTTP/1.1 500 Error\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
          socket->disconnectFromHost();
          return;
        }
        QByteArray contents;
        if (action == "GetTransportInfo") contents = "<CurrentTransportState>" + transport + "</CurrentTransportState>";
        else if (action == "GetPositionInfo") contents = "<TrackDuration>00:00:10</TrackDuration><RelTime>" + position + "</RelTime>";
        const QByteArray body = "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body><u:" + action +
                                "Response xmlns:u=\"urn:schemas-upnp-org:service:AVTransport:1\">" + contents +
                                "</u:" + action + "Response></s:Body></s:Envelope>";
        socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        socket->disconnectFromHost();
      });
    });
  }

  bool Start() { return server_.listen(QHostAddress::LocalHost); }
  UpnpRenderer renderer() const {
    UpnpRenderer result;
    result.address = QHostAddress::LocalHost;
    result.local_address = QHostAddress::LocalHost;
    result.transport_url = QUrl(QStringLiteral("http://127.0.0.1:%1/transport").arg(server_.serverPort()));
    result.transport_type = QStringLiteral("urn:schemas-upnp-org:service:AVTransport:1");
    return result;
  }

  QByteArray transport = "STOPPED";
  QByteArray position = "00:00:08";
  QByteArray failed_action;
  QList<QByteArray> actions;

 private:
  QTcpServer server_;
};

}  // namespace

TEST(UpnpPlaybackTest, PlaysSeeksPausesAndAdvancesAfterEnd) {
  FakeTransport server;
  ASSERT_TRUE(server.Start());
  QTemporaryFile file(QStringLiteral("XXXXXX.flac"));
  ASSERT_TRUE(file.open());
  ASSERT_EQ(file.write("audio"), 5);
  ASSERT_TRUE(file.flush());
  UpnpPlayback playback(server.renderer());
  QSignalSpy ended(&playback, &UpnpPlayback::TrackEnded);
  QSignalSpy valid(&playback, &UpnpPlayback::ValidSongRequested);
  QSignalSpy errors(&playback, &UpnpPlayback::Error);
  const QUrl url = QUrl::fromLocalFile(file.fileName());
  ASSERT_TRUE(playback.Load(url, url, 0, 0));
  ASSERT_TRUE(playback.Play(false, 2000000000));
  ASSERT_TRUE(QTest::qWaitFor([&]() { return valid.size() == 1 && playback.position_nanosec() == 8000000000LL; }, 4000));
  EXPECT_TRUE(server.actions.contains("SetAVTransportURI"));
  EXPECT_TRUE(server.actions.contains("Seek"));
  EXPECT_EQ(playback.length_nanosec(), 10000000000LL);
  playback.Pause();
  ASSERT_TRUE(QTest::qWaitFor([&]() { return playback.state() == EngineBase::State::Paused; }, 2000));
  playback.Unpause();
  ASSERT_TRUE(QTest::qWaitFor([&]() { return playback.state() == EngineBase::State::Playing; }, 2000));
  ASSERT_TRUE(QTest::qWaitFor([&]() { return server.actions.count("Play") == 2; }, 2000));
  server.transport = "STOPPED";
  ASSERT_TRUE(QTest::qWaitFor([&]() { return ended.size() == 1; }, 3000));
  EXPECT_EQ(playback.state(), EngineBase::State::Idle);
  EXPECT_EQ(errors.size(), 0);
}

TEST(UpnpPlaybackTest, RejectsNonFileSourcesWithoutExposingUrl) {
  FakeTransport server;
  ASSERT_TRUE(server.Start());
  UpnpPlayback playback(server.renderer());
  QSignalSpy errors(&playback, &UpnpPlayback::Error);
  const QUrl url(QStringLiteral("https://example.invalid/audio?token=private"));
  EXPECT_FALSE(playback.Load(url, url, 0, 0));
  ASSERT_TRUE(QTest::qWaitFor([&]() { return errors.size() == 1; }, 1000));
  EXPECT_EQ(playback.state(), EngineBase::State::Error);
  EXPECT_FALSE(errors.first().first().toString().contains(QStringLiteral("private")));
  EXPECT_TRUE(server.actions.isEmpty());
}

TEST(UpnpPlaybackTest, ReportsEarlyReceiverStopInsteadOfAdvancing) {
  FakeTransport server;
  ASSERT_TRUE(server.Start());
  server.position = "00:00:02";
  QTemporaryFile file(QStringLiteral("XXXXXX.flac"));
  ASSERT_TRUE(file.open());
  ASSERT_EQ(file.write("audio"), 5);
  ASSERT_TRUE(file.flush());
  UpnpPlayback playback(server.renderer());
  QSignalSpy ended(&playback, &UpnpPlayback::TrackEnded);
  QSignalSpy valid(&playback, &UpnpPlayback::ValidSongRequested);
  QSignalSpy errors(&playback, &UpnpPlayback::Error);
  const QUrl url = QUrl::fromLocalFile(file.fileName());
  ASSERT_TRUE(playback.Load(url, url, 0, 0));
  ASSERT_TRUE(playback.Play(false, 0));
  ASSERT_TRUE(QTest::qWaitFor([&]() { return valid.size() == 1 && playback.position_nanosec() == 2000000000LL; }, 4000));
  server.transport = "STOPPED";
  ASSERT_TRUE(QTest::qWaitFor([&]() { return !errors.isEmpty(); }, 3000));
  EXPECT_EQ(playback.state(), EngineBase::State::Error);
  EXPECT_EQ(ended.size(), 0);
}

TEST(UpnpPlaybackTest, SeekFailureStopsRemotePlayback) {
  FakeTransport server;
  ASSERT_TRUE(server.Start());
  server.failed_action = "Seek";
  QTemporaryFile file(QStringLiteral("XXXXXX.flac"));
  ASSERT_TRUE(file.open());
  ASSERT_EQ(file.write("audio"), 5);
  ASSERT_TRUE(file.flush());
  UpnpPlayback playback(server.renderer());
  QSignalSpy errors(&playback, &UpnpPlayback::Error);
  const QUrl url = QUrl::fromLocalFile(file.fileName());
  ASSERT_TRUE(playback.Load(url, url, 0, 0));
  ASSERT_TRUE(playback.Play(false, 1000000000));
  ASSERT_TRUE(QTest::qWaitFor([&]() { return !errors.isEmpty() && server.actions.contains("Stop"); }, 4000));
  EXPECT_EQ(playback.state(), EngineBase::State::Error);
  EXPECT_TRUE(errors.first().first().toString().contains(QStringLiteral("711")));
}

TEST(UpnpPlaybackTest, DoesNotChangeVolumeBeforeReadingReceiverState) {
  FakeTransport server;
  ASSERT_TRUE(server.Start());
  UpnpPlayback playback(server.renderer());
  QSignalSpy errors(&playback, &UpnpPlayback::Error);
  playback.SetVolume(100);
  playback.SetMute(false);
  EXPECT_EQ(errors.size(), 2);
  QTest::qWait(50);
  EXPECT_TRUE(server.actions.isEmpty());
}

TEST(UpnpPlaybackTest, StopBeforeRelayStartsCancelsPlayback) {
  FakeTransport server;
  ASSERT_TRUE(server.Start());
  QTemporaryFile file(QStringLiteral("XXXXXX.flac"));
  ASSERT_TRUE(file.open());
  ASSERT_EQ(file.write("audio"), 5);
  ASSERT_TRUE(file.flush());
  UpnpPlayback playback(server.renderer());
  const QUrl url = QUrl::fromLocalFile(file.fileName());
  ASSERT_TRUE(playback.Load(url, url, 0, 0));
  ASSERT_TRUE(playback.Play(false, 0));
  playback.Stop();
  QTest::qWait(150);
  EXPECT_EQ(playback.state(), EngineBase::State::Empty);
  EXPECT_TRUE(server.actions.isEmpty());
}

TEST(UpnpPlaybackTest, PausedOutputSwitchDoesNotStartReceiverUntilResumed) {
  FakeTransport server;
  ASSERT_TRUE(server.Start());
  QTemporaryFile file(QStringLiteral("XXXXXX.flac"));
  ASSERT_TRUE(file.open());
  ASSERT_EQ(file.write("audio"), 5);
  ASSERT_TRUE(file.flush());
  UpnpPlayback playback(server.renderer());
  const QUrl url = QUrl::fromLocalFile(file.fileName());
  ASSERT_TRUE(playback.Load(url, url, 0, 0));
  ASSERT_TRUE(playback.Play(true, 2000000000));
  ASSERT_TRUE(QTest::qWaitFor([&]() { return server.actions.contains("SetAVTransportURI"); }, 3000));
  QTest::qWait(100);
  EXPECT_FALSE(server.actions.contains("Play"));
  EXPECT_EQ(playback.state(), EngineBase::State::Paused);
  playback.Seek(4000000000);
  playback.Unpause();
  ASSERT_TRUE(QTest::qWaitFor([&]() { return server.actions.contains("Seek"); }, 3000));
  EXPECT_TRUE(server.actions.contains("Play"));
}

TEST(UpnpPlaybackTest, RapidPauseAndResumeKeepsLatestRequestedState) {
  FakeTransport server;
  ASSERT_TRUE(server.Start());
  QTemporaryFile file(QStringLiteral("XXXXXX.flac"));
  ASSERT_TRUE(file.open());
  ASSERT_EQ(file.write("audio"), 5);
  ASSERT_TRUE(file.flush());
  UpnpPlayback playback(server.renderer());
  QSignalSpy valid(&playback, &UpnpPlayback::ValidSongRequested);
  const QUrl url = QUrl::fromLocalFile(file.fileName());
  ASSERT_TRUE(playback.Load(url, url, 0, 0));
  ASSERT_TRUE(playback.Play(false, 0));
  ASSERT_TRUE(QTest::qWaitFor([&]() { return valid.size() == 1; }, 4000));
  playback.Pause();
  EXPECT_EQ(playback.state(), EngineBase::State::Paused);
  playback.Unpause();
  EXPECT_EQ(playback.state(), EngineBase::State::Playing);
  ASSERT_TRUE(QTest::qWaitFor([&]() { return server.actions.count("Play") == 2; }, 2000));
  EXPECT_EQ(server.transport, QByteArray("PLAYING"));
  EXPECT_EQ(playback.state(), EngineBase::State::Playing);
}

TEST(UpnpPlaybackTest, PreservesPositionWhileRelayStarts) {
  FakeTransport server;
  ASSERT_TRUE(server.Start());
  QTemporaryFile file(QStringLiteral("XXXXXX.flac"));
  ASSERT_TRUE(file.open());
  ASSERT_EQ(file.write("audio"), 5);
  ASSERT_TRUE(file.flush());
  UpnpPlayback playback(server.renderer());
  const QUrl url = QUrl::fromLocalFile(file.fileName());
  ASSERT_TRUE(playback.Load(url, url, 0, 0));
  ASSERT_TRUE(playback.Play(false, 4000000000));
  EXPECT_EQ(playback.position_nanosec(), 4000000000LL);
}

TEST(UpnpPlaybackTest, StopDuringPlayingNotificationDoesNotStartRelay) {
  FakeTransport server;
  ASSERT_TRUE(server.Start());
  QTemporaryFile file(QStringLiteral("XXXXXX.flac"));
  ASSERT_TRUE(file.open());
  ASSERT_EQ(file.write("audio"), 5);
  ASSERT_TRUE(file.flush());
  UpnpPlayback playback(server.renderer());
  QObject::connect(&playback, &UpnpPlayback::StateChanged, &playback, [&playback](const EngineBase::State state) {
    if (state == EngineBase::State::Playing) playback.Stop();
  });
  const QUrl url = QUrl::fromLocalFile(file.fileName());
  ASSERT_TRUE(playback.Load(url, url, 0, 0));
  EXPECT_FALSE(playback.Play(false, 0));
  QTest::qWait(150);
  EXPECT_EQ(playback.state(), EngineBase::State::Empty);
  EXPECT_TRUE(server.actions.isEmpty());
}
