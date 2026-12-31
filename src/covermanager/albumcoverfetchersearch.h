/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef ALBUMCOVERFETCHERSEARCH_H
#define ALBUMCOVERFETCHERSEARCH_H

#include "config.h"

#include <QtGlobal>
#include <QObject>
#include <QPair>
#include <QMap>
#include <QHash>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QImage>

#include "includes/shared_ptr.h"
#include "albumcoverfetcher.h"
#include "coversearchstatistics.h"
#include "albumcoverimageresult.h"

class QNetworkReply;
class QTimer;
class CoverProvider;
class CoverProviders;
class NetworkAccessManager;
class NetworkTimeouts;

class AlbumCoverFetcherSearch : public QObject {
  Q_OBJECT

 public:
  explicit AlbumCoverFetcherSearch(const CoverSearchRequest &request, SharedPtr<NetworkAccessManager> network, QObject *parent);
  ~AlbumCoverFetcherSearch() override;

  void Start(SharedPtr<CoverProviders> cover_providers);

  void Cancel();

  CoverSearchStatistics statistics() const { return statistics_; }

  static bool CoverProviderSearchResultCompareNumber(const CoverProviderSearchResult &a, const CoverProviderSearchResult &b);

 Q_SIGNALS:
  void SearchFinished(quint64, const CoverProviderSearchResults &results);

  void AlbumCoverFetched(const quint64 id, const AlbumCoverImageResult &result);

 private Q_SLOTS:
  void ProviderSearchResults(const int id, const CoverProviderSearchResults &results);
  void ProviderSearchFinished(const int id, const CoverProviderSearchResults &results);
  void ProviderCoverFetchFinished(QNetworkReply *reply);
  void TerminateSearch();

 private:
  struct PendingImageLoad {
    int number;
    CoverProviderSearchResult result;
  };

  struct CandidateImage {
    CandidateImage(const CoverProviderSearchResult &_result, const AlbumCoverImageResult &_album_cover) : result(_result), album_cover(_album_cover) {}
    CoverProviderSearchResult result;
    AlbumCoverImageResult album_cover;
  };

  void ProviderSearchResults(CoverProvider *provider, const CoverProviderSearchResults &results);
  void AllProvidersFinished();

  static bool IsEdition(const QString &text);
  static QString AlbumRemoveEdition(const QString &album);
  static QString ComparableAlbum(const QString &album);
  static bool IsSameAlbum(const QString &album1, const QString &album2);
  void FetchMoreImages();
  static float ScoreImage(const QSize size);
  QMap<int, CandidateImage>::const_iterator BestImage() const;
  void SendBestImage();

  static bool ProviderCompareOrder(CoverProvider *a, CoverProvider *b);
  static bool CoverProviderSearchResultCompareScore(const CoverProviderSearchResult &a, const CoverProviderSearchResult &b);

 private:
  CoverSearchStatistics statistics_;

  CoverSearchRequest request_;

  CoverProviderSearchResults results_;

  QMap<int, CoverProvider*> pending_requests_;
  QHash<QNetworkReply*, PendingImageLoad> pending_image_loads_;
  int next_image_load_number_;
  QTimer *timer_search_timeout_;
  NetworkTimeouts *image_load_timeout_;

  QMap<int, CandidateImage> candidate_images_;

  SharedPtr<NetworkAccessManager> network_;

  bool cancel_requested_;
};

#endif  // ALBUMCOVERFETCHERSEARCH_H
