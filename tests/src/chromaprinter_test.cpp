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

#include <cmath>
#include <cstdint>

#include <gst/gst.h>

#include "gtest_include.h"

#include <QByteArray>
#include <QDataStream>
#include <QElapsedTimer>
#include <QFuture>
#include <QHostAddress>
#include <QIODevice>
#include <QList>
#include <QObject>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThreadPool>
#include <QTimer>
#include <QVariant>
#include <QUrl>
#include <QtConcurrentRun>

#include "engine/chromaprinter.h"
#include "gststartup_test_utils.h"
#include "gststall_test_utils.h"
#include "test_utils.h"

using namespace Qt::Literals::StringLiterals;

// Declared at file scope so that Chromaprinter's "friend class ChromaprinterTest;" resolves to this class.
class ChromaprinterTest {
 public:
  static void SetTimeouts(Chromaprinter &chromaprinter, const int timeout_ms, const int stalled_timeout_ms) {
    chromaprinter.timeout_ms_ = timeout_ms;
    chromaprinter.legacy_stalled_timeout_ms_ = stalled_timeout_ms;
  }
};

namespace {

constexpr int kSampleRate = 11025;
constexpr int kDurationSecs = 10;

// A WAV file with a tone which changes twice per second.
QByteArray CreateWav() {

  QByteArray samples;
  QDataStream samples_stream(&samples, QIODevice::WriteOnly);
  samples_stream.setByteOrder(QDataStream::LittleEndian);
  for (int i = 0; i < kSampleRate * kDurationSecs; ++i) {
    const double frequency = 300.0 + 100.0 * ((i / (kSampleRate / 2)) * 7 % 13);
    samples_stream << static_cast<qint16>(6000.0 * std::sin(2.0 * 3.14159265358979 * frequency * i / kSampleRate));
  }

  QByteArray wav;
  QDataStream stream(&wav, QIODevice::WriteOnly);
  stream.setByteOrder(QDataStream::LittleEndian);
  stream.writeRawData("RIFF", 4);
  stream << static_cast<quint32>(36 + samples.size());
  stream.writeRawData("WAVEfmt ", 8);
  stream << static_cast<quint32>(16) << static_cast<quint16>(1) << static_cast<quint16>(1) << static_cast<quint32>(kSampleRate) << static_cast<quint32>(kSampleRate * 2) << static_cast<quint16>(2) << static_cast<quint16>(16);
  stream.writeRawData("data", 4);
  stream << static_cast<quint32>(samples.size());
  wav.append(samples);

  return wav;

}

// Serves the file in 10 parts with a delay between them, and stops sending after the number of parts.
class SlowServer {
 public:
  explicit SlowServer(const int delay_msec, const int parts = 10) : wav_(CreateWav()), delay_msec_(delay_msec), parts_(parts) {
    QObject::connect(&server_, &QTcpServer::newConnection, &server_, [this]() {
      while (QTcpSocket *socket = server_.nextPendingConnection()) {
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket]() { ReadRequest(socket); });
      }
    });
    listening_ = server_.listen(QHostAddress::LocalHost);
  }

  bool listening() const { return listening_; }
  QUrl url() const { return QUrl(u"http://127.0.0.1:%1/song.wav"_s.arg(server_.serverPort())); }

 private:
  void ReadRequest(QTcpSocket *socket) {
    const QByteArray request = socket->property("request").toByteArray() + socket->readAll();
    socket->setProperty("request", request);
    if (!request.contains("\r\n\r\n")) return;
    socket->disconnect(SIGNAL(readyRead()));
    socket->write("HTTP/1.1 200 OK\r\nContent-Type: audio/x-wav\r\nConnection: close\r\nContent-Length: ");
    socket->write(QByteArray::number(wav_.size()));
    socket->write("\r\n\r\n");
    WritePart(socket, 0);
  }

  void WritePart(QTcpSocket *socket, const int part) {
    if (part >= parts_) return;
    const qsizetype part_size = wav_.size() / 10 + 1;
    socket->write(wav_.mid(part * part_size, part_size));
    QTimer::singleShot(delay_msec_, socket, [this, socket, part]() { WritePart(socket, part + 1); });
  }

  const QByteArray wav_;
  const int delay_msec_;
  const int parts_;
  QTcpServer server_;
  bool listening_ = false;
};

bool HasHttpSource() {

  GstElement *element = gst_element_make_from_uri(GST_URI_SRC, "http://127.0.0.1/", nullptr, nullptr);
  if (!element) return false;
  gst_object_unref(gst_object_ref_sink(element));
  return true;

}

struct Result {
  QString fingerprint;
  QString error;
};

// Creates the fingerprint in another thread, since the server runs in this thread.
Result CreateFingerprint(const QUrl &url, const int timeout_ms, const int stalled_timeout_ms) {

  QFuture<Result> future = QtConcurrent::run([url, timeout_ms, stalled_timeout_ms]() {
    Chromaprinter chromaprinter(url);
    ChromaprinterTest::SetTimeouts(chromaprinter, timeout_ms, stalled_timeout_ms);
    Result result;
    result.fingerprint = chromaprinter.CreateFingerprint();
    result.error = chromaprinter.LastError();
    return result;
  });
  while (!future.isFinished()) {
    QTest::qWait(10);
  }

  return future.result();

}

TEST(ChromaprinterTest, SlowFileHasTheSameFingerprint) {

  InitializeGStreamer();
  if (!HasHttpSource()) GTEST_SKIP() << "No HTTP source";

  SlowServer fast_server(0);
  SlowServer slow_server(300);
  ASSERT_TRUE(fast_server.listening());
  ASSERT_TRUE(slow_server.listening());

  const Result expected = CreateFingerprint(fast_server.url(), 30000, 10000);
  ASSERT_FALSE(expected.fingerprint.isEmpty()) << expected.error.toStdString();

  // It takes longer than the timeout to read the file, but it's never stalled for that long.
  const Result result = CreateFingerprint(slow_server.url(), 30000, 1500);
  EXPECT_EQ(expected.fingerprint, result.fingerprint) << result.error.toStdString();

}

TEST(ChromaprinterTest, NoFingerprintWhenFileIsStalled) {

  InitializeGStreamer();
  if (!HasHttpSource()) GTEST_SKIP() << "No HTTP source";

  SlowServer server(0, 6);
  ASSERT_TRUE(server.listening());

  const Result result = CreateFingerprint(server.url(), 30000, 1000);
  EXPECT_EQ(QString(), result.fingerprint);
  EXPECT_EQ(u"Timed out while decoding"_s, result.error);

}

TEST(ChromaprinterTest, NoFingerprintWhenFileIsTooSlow) {

  InitializeGStreamer();
  if (!HasHttpSource()) GTEST_SKIP() << "No HTTP source";

  SlowServer server(300);
  ASSERT_TRUE(server.listening());

  const Result result = CreateFingerprint(server.url(), 1500, 10000);
  EXPECT_EQ(QString(), result.fingerprint);
  EXPECT_EQ(u"Timed out while decoding"_s, result.error);

}

// Regression test: creating fingerprints for several songs at the same time could crash when Chromaprint is built with FFTW.
TEST(ChromaprinterTest, FingerprintsAreCreatedAtTheSameTime) {

  InitializeGStreamer();

  constexpr int kThreads = 8;
  constexpr int kFingerprintsPerThread = 10;

  const TemporaryDataFile file(u"wav"_s, CreateWav());
  const QUrl url = QUrl::fromLocalFile(file.fileName());

  const Result expected = CreateFingerprint(url, 30000, 10000);
  ASSERT_FALSE(expected.fingerprint.isEmpty()) << expected.error.toStdString();

  QThreadPool threadpool;
  threadpool.setMaxThreadCount(kThreads);
  QList<QFuture<int>> futures;
  futures.reserve(kThreads);
  for (int i = 0; i < kThreads; ++i) {
    futures << QtConcurrent::run(&threadpool, [url, expected]() {
      int equal = 0;
      for (int j = 0; j < kFingerprintsPerThread; ++j) {
        Chromaprinter chromaprinter(url);
        if (chromaprinter.CreateFingerprint() == expected.fingerprint) ++equal;
      }
      return equal;
    });
  }
  for (QFuture<int> &future : futures) {
    EXPECT_EQ(kFingerprintsPerThread, future.result());
  }

}

// Regression test: loading an AIFF file sometimes stopped without an error, so the song got no fingerprint.
TEST(ChromaprinterTest, SeeksWhenLoadingStops) {

  InitializeGStreamer();

  const TemporaryDataFile file(u"wav"_s, CreateWav());
  const QUrl url = QUrl::fromLocalFile(file.fileName());

  const Result expected = CreateFingerprint(url, 30000, 10000);
  ASSERT_FALSE(expected.fingerprint.isEmpty()) << expected.error.toStdString();

  // The audio is dropped until the pipeline is flushed by a seek.
  const WavParserStaller staller;
  const Result result = CreateFingerprint(url, 30000, 10000);
  EXPECT_EQ(1, staller.stalled());
  EXPECT_EQ(expected.fingerprint, result.fingerprint) << result.error.toStdString();

}

// Regression test: loading an AIFF file sometimes ended without any audio, so the song got no fingerprint.
TEST(ChromaprinterTest, StartsAgainWhenThereIsNoAudio) {

  InitializeGStreamer();

  const TemporaryDataFile file(u"wav"_s, CreateWav());
  const QUrl url = QUrl::fromLocalFile(file.fileName());

  const Result expected = CreateFingerprint(url, 30000, 10000);
  ASSERT_FALSE(expected.fingerprint.isEmpty()) << expected.error.toStdString();

  // The audio is dropped the first time the file is loaded, but not the end of the file.
  const WavParserStaller staller(false);
  const Result result = CreateFingerprint(url, 30000, 10000);
  EXPECT_EQ(1, staller.stalled());
  EXPECT_EQ(expected.fingerprint, result.fingerprint) << result.error.toStdString();

}

}  // namespace
