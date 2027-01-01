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

#include <algorithm>
#include <cstring>

#include <QByteArray>
#include <QBuffer>
#include <QList>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QSize>
#include <QColor>
#include <QImage>
#include <QPointer>
#include <QElapsedTimer>
#include <QCoreApplication>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QTest>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "covermanager/albumcoverfetcher.h"
#include "covermanager/albumcoverimageresult.h"
#include "covermanager/coverprovider.h"
#include "covermanager/coverproviders.h"
#include "covermanager/coversearchstatistics.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

// Finds the same albums by the artist for each search, all with covers of the same size.
class TestCoverProvider : public CoverProvider {
 public:
  explicit TestCoverProvider(const QStringList &albums, const SharedPtr<NetworkAccessManager> network, QObject *parent, const QString &name = u"Test"_s, const float quality = 2.5) : CoverProvider(name, true, false, quality, true, true, network, parent), albums_(albums) {}

  bool StartSearch(const QString &artist, const QString &album, const QString &title, const int id) override {
    Q_UNUSED(album)
    Q_UNUSED(title)
    CoverProviderSearchResults results;
    for (const QString &result_album : albums_) {
      CoverProviderSearchResult result;
      result.artist = artist;
      result.album = result_album;
      result.image_url = QUrl(QStringLiteral("https://localhost/%1.png").arg(results.count()) + u"?provider="_s + name());
      result.image_size = QSize(640, 640);
      results << result;
    }
    QMetaObject::invokeMethod(this, [this, id, results]() { Q_EMIT SearchFinished(id, results); }, Qt::QueuedConnection);
    return true;
  }

 protected:
  void Error(const QString &error, const QVariant &debug = QVariant()) override {
    Q_UNUSED(error)
    Q_UNUSED(debug)
  }

 private:
  const QStringList albums_;
};

// An image which is received when the test finishes it.
class TestImageReply : public QNetworkReply {
 public:
  explicit TestImageReply(const QNetworkRequest &network_request, QObject *parent = nullptr) : QNetworkReply(parent), pos_(0) {
    setRequest(network_request);
    setUrl(network_request.url());
    setOperation(QNetworkAccessManager::GetOperation);
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
  }

  void abort() override {}

  void Finish(const QColor &color) {
    QImage image(640, 640, QImage::Format_RGB32);
    image.fill(color);
    QBuffer buffer(&data_);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
    setHeader(QNetworkRequest::ContentTypeHeader, u"image/png"_s);
    setFinished(true);
    Q_EMIT finished();
  }

  qint64 bytesAvailable() const override { return data_.size() - pos_ + QNetworkReply::bytesAvailable(); }

 protected:
  qint64 readData(char *data, const qint64 maxlen) override {
    const qint64 len = std::min(maxlen, data_.size() - pos_);
    if (len <= 0) return -1;
    memcpy(data, data_.constData() + pos_, static_cast<size_t>(len));
    pos_ += len;
    return len;
  }

 private:
  QByteArray data_;
  qint64 pos_;
};

class TestNetworkAccessManager : public NetworkAccessManager {
 public:
  QList<QPointer<TestImageReply>> replies;

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)
    TestImageReply *reply = new TestImageReply(network_request, this);
    replies << reply;
    return reply;
  }
};

// Regression test: a search without any provider which can search finished before FetchAlbumCover() returned, so the result was emitted before the caller had the request ID, and the request was never finished for the caller.
TEST(AlbumCoverFetcherTest, ResultWithoutProvidersIsEmittedAfterRequestIdIsReturned) {

  AlbumCoverFetcher fetcher(make_shared<CoverProviders>(), make_shared<NetworkAccessManager>());

  QList<quint64> fetched_ids;
  QObject::connect(&fetcher, &AlbumCoverFetcher::AlbumCoverFetched, &fetcher, [&fetched_ids](const quint64 request_id, const AlbumCoverImageResult &result, const CoverSearchStatistics &statistics) {
    Q_UNUSED(result)
    Q_UNUSED(statistics)
    fetched_ids << request_id;
  });

  const quint64 request_id = fetcher.FetchAlbumCover(u"Artist"_s, u"Album"_s, QString(), true);
  EXPECT_TRUE(fetched_ids.isEmpty());

  QElapsedTimer timer;
  timer.start();
  while (fetched_ids.isEmpty() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  EXPECT_EQ(QList<quint64>() << request_id, fetched_ids);

}

// Regression test: when covers had the same score, the one received first was used, which could be the cover of another album, instead of the best search result.
TEST(AlbumCoverFetcherTest, BestSearchResultIsUsedForCoversWithTheSameScore) {

  const QList<QColor> colors = QList<QColor>() << Qt::green << Qt::red << Qt::blue;
  const QList<QList<int>> finish_orders = QList<QList<int>>() << (QList<int>() << 0 << 1 << 2) << (QList<int>() << 2 << 1 << 0) << (QList<int>() << 1 << 0 << 2);

  // None of the albums have exactly the same name as the album searched for in the first search, the last album has in the second search, so it has a higher score.
  for (const QString &album : {u"Album"_s, u"Album (Bonus Tracks)"_s}) {
    const QColor expected_color = album == u"Album"_s ? colors.first() : colors.last();
    for (const QList<int> &finish_order : finish_orders) {
      SharedPtr<TestNetworkAccessManager> network = make_shared<TestNetworkAccessManager>();
      SharedPtr<CoverProviders> cover_providers = make_shared<CoverProviders>();
      cover_providers->AddProvider(new TestCoverProvider(QStringList() << u"Album (Deluxe Edition)"_s << u"Album (Special Edition)"_s << u"Album (Bonus Tracks)"_s, network, &*cover_providers));
      AlbumCoverFetcher fetcher(cover_providers, network);

      QList<QImage> images;
      QObject::connect(&fetcher, &AlbumCoverFetcher::AlbumCoverFetched, &fetcher, [&images](const quint64 request_id, const AlbumCoverImageResult &result, const CoverSearchStatistics &statistics) {
        Q_UNUSED(request_id)
        Q_UNUSED(statistics)
        images << result.image;
      });
      fetcher.FetchAlbumCover(u"Artist"_s, album, QString(), true);
      ASSERT_TRUE(QTest::qWaitFor([&network]() { return network->replies.count() == 3; }, 5000));

      // The images are requested in the order of the score, so the reply is found by the URL.
      for (const int i : finish_order) {
        for (const QPointer<TestImageReply> &reply : std::as_const(network->replies)) {
          if (reply && reply->url().path() == QStringLiteral("/%1.png").arg(i)) {
            reply->Finish(colors.at(i));
            break;
          }
        }
      }

      ASSERT_EQ(1, images.count());
      ASSERT_FALSE(images.first().isNull());
      EXPECT_EQ(expected_color.rgb(), images.first().pixel(0, 0)) << album.toStdString() << " " << finish_order.first();
    }
  }

}

// Regression test: the disc, "Remastered" and "Explicit" were only removed from the album searched for, so a result with exactly the same album didn't match it, and got the same score as other albums by the artist.
TEST(AlbumCoverFetcherTest, AlbumMatchesResultWithDiscOrRemastered) {

  for (const QString &album : {u"Album"_s, u"Album (2009 Remaster)"_s, u"Album [Remastered]"_s, u"Album (Explicit)"_s, u"Album (Disc 1)"_s}) {
    SharedPtr<NetworkAccessManager> network = make_shared<NetworkAccessManager>();
    SharedPtr<CoverProviders> cover_providers = make_shared<CoverProviders>();
    cover_providers->AddProvider(new TestCoverProvider(QStringList() << u"Another Album"_s << album << u"Album (Live)"_s, network, &*cover_providers));
    AlbumCoverFetcher fetcher(cover_providers, network);

    QList<CoverProviderSearchResults> searches;
    QObject::connect(&fetcher, &AlbumCoverFetcher::SearchFinished, &fetcher, [&searches](const quint64 request_id, const CoverProviderSearchResults &results, const CoverSearchStatistics &statistics) {
      Q_UNUSED(request_id)
      Q_UNUSED(statistics)
      searches << results;
    });
    fetcher.SearchForCovers(u"Artist"_s, album);
    ASSERT_TRUE(QTest::qWaitFor([&searches]() { return !searches.isEmpty(); }, 5000));

    const CoverProviderSearchResults results = searches.first();
    ASSERT_EQ(3, results.count());
    EXPECT_GT(results.at(1).score(), results.at(0).score()) << album.toStdString();
    EXPECT_GT(results.at(1).score(), results.at(2).score()) << album.toStdString();
    // The full name is still shown in the search dialog.
    EXPECT_EQ(album, results.at(1).album);
  }

}

// Regression test: when the album wasn't found, the cover of any other album in the search results was used without asking.
TEST(AlbumCoverFetcherTest, CoverOfAnotherAlbumIsNotFetched) {

  struct AlbumMatch {
    QString album;
    QString result_album;
    bool match;
  };
  const QList<AlbumMatch> album_matches = QList<AlbumMatch>() << AlbumMatch{u"Album"_s, u"Album"_s, true}
                                                              << AlbumMatch{u"Album"_s, u"Another Album"_s, false}
                                                              << AlbumMatch{u"Album"_s, u"Album II"_s, false}
                                                              << AlbumMatch{u"Album"_s, QString(), false}
                                                              << AlbumMatch{u"Album"_s, u"Album (Deluxe Edition) [Explicit]"_s, true}
                                                              << AlbumMatch{u"Album (Deluxe)"_s, u"Album (Deluxe Edition)"_s, true}
                                                              << AlbumMatch{u"Album (Disc 2)"_s, u"ALBUM (2009 Remaster)"_s, true}
                                                              << AlbumMatch{u"Homogénic, Vol. 1"_s, u"Homogenic Vol 1"_s, true}
                                                              << AlbumMatch{u"Rock & Roll"_s, u"Rock and Roll"_s, true}
                                                              << AlbumMatch{u"(One) Two"_s, u"Two"_s, false}
                                                              // Only editions are ignored, other text in brackets can be another album.
                                                              << AlbumMatch{u"Album"_s, u"Album (Live)"_s, false}
                                                              << AlbumMatch{u"Album"_s, u"Album (Live Edition)"_s, false}
                                                              << AlbumMatch{u"Album (Blue Album)"_s, u"Album (Green Album)"_s, false}
                                                              << AlbumMatch{u"Album (Blue Album)"_s, u"Album (Blue Album) [Deluxe Edition]"_s, true}
                                                              << AlbumMatch{u"Album"_s, u"Album (Someone's Version)"_s, false}
                                                              << AlbumMatch{u"Album (1977)"_s, u"Album (1980)"_s, false}
                                                              << AlbumMatch{u"Album"_s, u"Album (30th Anniversary Collector's Edition)"_s, true}
                                                              << AlbumMatch{u"Album"_s, u"Album (Deluxe) (Disc 1)"_s, true}
                                                              << AlbumMatch{u"Album"_s, u"Album (Original Motion Picture Soundtrack)"_s, true}
                                                              << AlbumMatch{u"(Deluxe Edition)"_s, u"(Deluxe Edition)"_s, true}
                                                              << AlbumMatch{u"( )"_s, u"( )"_s, true}
                                                              << AlbumMatch{u"+"_s, u"-"_s, false}
                                                              << AlbumMatch{u"アルバム"_s, u"アルバム"_s, true}
                                                              << AlbumMatch{u"アルバム"_s, u"別"_s, false}
                                                              // Without an album, the title is searched for, so there is no album to compare.
                                                              << AlbumMatch{QString(), u"Another Album"_s, true};

  for (const AlbumMatch &album_match : album_matches) {
    SharedPtr<TestNetworkAccessManager> network = make_shared<TestNetworkAccessManager>();
    SharedPtr<CoverProviders> cover_providers = make_shared<CoverProviders>();
    cover_providers->AddProvider(new TestCoverProvider(QStringList() << album_match.result_album, network, &*cover_providers));
    AlbumCoverFetcher fetcher(cover_providers, network);

    QList<QImage> images;
    qsizetype search_results = 0;
    QObject::connect(&fetcher, &AlbumCoverFetcher::AlbumCoverFetched, &fetcher, [&images](const quint64 request_id, const AlbumCoverImageResult &result, const CoverSearchStatistics &statistics) {
      Q_UNUSED(request_id)
      EXPECT_EQ(result.image.isNull() ? 1U : 0U, statistics.missing_images_);
      images << result.image;
    });
    QObject::connect(&fetcher, &AlbumCoverFetcher::SearchFinished, &fetcher, [&search_results](const quint64 request_id, const CoverProviderSearchResults &results, const CoverSearchStatistics &statistics) {
      Q_UNUSED(request_id)
      Q_UNUSED(statistics)
      search_results = results.count();
    });

    fetcher.FetchAlbumCover(u"Artist"_s, album_match.album, u"Title"_s, true);
    ASSERT_TRUE(QTest::qWaitFor([&network, &images]() { return !network->replies.isEmpty() || !images.isEmpty(); }, 5000));
    if (!network->replies.isEmpty() && network->replies.first()) network->replies.first()->Finish(Qt::green);
    ASSERT_EQ(1, images.count());
    EXPECT_EQ(album_match.match, !images.first().isNull()) << album_match.album.toStdString() << " / " << album_match.result_album.toStdString();

    // All the results are still shown in the search dialog, where the user chooses the cover.
    fetcher.SearchForCovers(u"Artist"_s, album_match.album, u"Title"_s);
    ASSERT_TRUE(QTest::qWaitFor([&search_results]() { return search_results > 0; }, 5000));
    EXPECT_EQ(1, search_results);
  }

}

// Regression test: the cover of another edition was used when it was from a better provider, also when another provider had exactly the album.
TEST(AlbumCoverFetcherTest, ExactAlbumIsPreferredToOtherEdition) {

  for (const QString &album : {u"Album"_s, u"Album (Deluxe Edition)"_s}) {
    const QString other_album = album == u"Album"_s ? u"Album (Deluxe Edition)"_s : u"Album"_s;
    SharedPtr<TestNetworkAccessManager> network = make_shared<TestNetworkAccessManager>();
    SharedPtr<CoverProviders> cover_providers = make_shared<CoverProviders>();
    cover_providers->AddProvider(new TestCoverProvider(QStringList() << other_album, network, &*cover_providers, u"Best"_s, 2.5));
    cover_providers->AddProvider(new TestCoverProvider(QStringList() << album, network, &*cover_providers, u"Worst"_s, 1.0));
    AlbumCoverFetcher fetcher(cover_providers, network);

    QList<QImage> images;
    QObject::connect(&fetcher, &AlbumCoverFetcher::AlbumCoverFetched, &fetcher, [&images](const quint64 request_id, const AlbumCoverImageResult &result, const CoverSearchStatistics &statistics) {
      Q_UNUSED(request_id)
      Q_UNUSED(statistics)
      images << result.image;
    });
    fetcher.FetchAlbumCover(u"Artist"_s, album, QString(), true);
    ASSERT_TRUE(QTest::qWaitFor([&network]() { return network->replies.count() == 2; }, 5000));
    for (const QPointer<TestImageReply> &reply : std::as_const(network->replies)) {
      if (reply) reply->Finish(reply->url().query().endsWith(u"Worst"_s) ? Qt::green : Qt::red);
    }

    ASSERT_EQ(1, images.count());
    ASSERT_FALSE(images.first().isNull());
    EXPECT_EQ(QColor(Qt::green).rgb(), images.first().pixel(0, 0)) << album.toStdString();
  }

}

}  // namespace
