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

#include <QList>
#include <QString>
#include <QElapsedTimer>
#include <QCoreApplication>

#include "includes/shared_ptr.h"
#include "core/networkaccessmanager.h"
#include "covermanager/albumcoverfetcher.h"
#include "covermanager/albumcoverimageresult.h"
#include "covermanager/coverproviders.h"
#include "covermanager/coversearchstatistics.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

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

}  // namespace
