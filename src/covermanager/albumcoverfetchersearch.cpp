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

#include "config.h"

#include <cmath>
#include <algorithm>
#include <utility>

#include <QObject>
#include <QMetaObject>
#include <QCoreApplication>
#include <QTimer>
#include <QList>
#include <QSet>
#include <QChar>
#include <QString>
#include <QStringList>
#include <QRegularExpression>
#include <QRegularExpressionMatch>
#include <QUrl>
#include <QImage>
#include <QImageReader>
#include <QNetworkRequest>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/song.h"
#include "network/networkaccessmanager.h"
#include "network/networktimeouts.h"
#include "utilities/imageutils.h"
#include "utilities/mimeutils.h"
#include "albumcoverfetcher.h"
#include "albumcoverfetchersearch.h"
#include "coverprovider.h"
#include "coverproviders.h"
#include "albumcoverimageresult.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr int kSearchTimeoutMs = 20000;
constexpr int kImageLoadTimeoutMs = 6000;
constexpr int kTargetSize = 500;
constexpr float kGoodScore = 4.0;

// Number of images loaded per round, counting only one image per album so that several sizes of the same cover do not fill the whole round.
constexpr int kImagesPerRound = 3;

constexpr float kScoreArtistMatch = 0.5;
constexpr float kScoreAlbumMatch = 0.5;
constexpr float kScoreMismatch = -1.5;
constexpr float kScoreArtistMismatch = -1.0;

// Penalty for another edition of the album, as large as the difference between the best and the worst provider, so that the album with the same name is preferred.
constexpr float kScoreOtherEdition = -1.5;

// Penalties for releases that are unlikely to be the album the song actually belongs to.
// These have to be large enough to drop the result below kGoodScore on their own, since a large cover from a good provider scores well above it.
// Without that the search stops at the first compilation cover that is big enough and never gets around to looking for the studio album.
constexpr float kScoreCompilation = -4.0;
constexpr float kScoreGenericAlbumTitle = -3.0;
constexpr float kScoreSoundtrack = -0.5;

// Album titles that read like an editorial compilation or playlist rather than a release by the artist we searched for.
// Only consulted when the search has no album title of its own to compare against.
const QRegularExpression &GenericAlbumTitleRegex() {

  static const QRegularExpression regex(QStringLiteral("\\b(?:%1)\\b").arg(QStringList({
      u"hits"_s,
      u"greatest"_s,
      u"best"_s,
      u"collection"_s,
      u"classics"_s,
      u"singles"_s,
      u"bootleg"_s,
      u"live"_s,
      u"concert"_s,
      u"essential"_s,
      u"ultimate"_s,
      u"karaoke"_s,
      u"mixtape"_s,
      u"anthems"_s,
      u"playlist"_s,
      u"compilation"_s,
      u"various artists"_s,
      u"soft rock"_s,
      u"mellow rock"_s,
      u"country rock"_s,
      u"rock songs"_s,
      u"indie folk"_s,
      u"folk music"_s,
      u"folk and blues"_s,
      u"classic psychedelic"_s,
      u"background music"_s,
      u"dinner accompaniment"_s,
      u"complete studio albums"_s,
      u"traffic jam jams"_s,
      u"rockfluence"_s,
      // Decades, covering "60s music", "the 60s", "late 60s", "70's gold", "rock 80s" and similar.
      u"\\d0'?s"_s,
      u"rock \\d{4}"_s,
      u"top \\d+"_s
    }).join(u'|')), QRegularExpression::CaseInsensitiveOption);

  return regex;

}

}  // namespace

AlbumCoverFetcherSearch::AlbumCoverFetcherSearch(const CoverSearchRequest &request, SharedPtr<NetworkAccessManager> network, QObject *parent)
    : QObject(parent),
      request_(request),
      next_image_load_number_(0),
      timer_search_timeout_(new QTimer(this)),
      image_load_timeout_(new NetworkTimeouts(kImageLoadTimeoutMs, this)),
      network_(network),
      cancel_requested_(false) {

  // We will terminate the search after kSearchTimeoutMs milliseconds if we are not able to find all of the results before that point in time
  timer_search_timeout_->setSingleShot(true);
  timer_search_timeout_->setInterval(kSearchTimeoutMs);
  QObject::connect(timer_search_timeout_, &QTimer::timeout, this, &AlbumCoverFetcherSearch::TerminateSearch);
  timer_search_timeout_->start();

}

AlbumCoverFetcherSearch::~AlbumCoverFetcherSearch() {
  pending_requests_.clear();
  Cancel();
}

void AlbumCoverFetcherSearch::TerminateSearch() {

  const QList<int> ids = pending_requests_.keys();
  for (const int id : ids) {
    pending_requests_.take(id)->CancelSearch(id);
  }

  AllProvidersFinished();

}

void AlbumCoverFetcherSearch::Start(SharedPtr<CoverProviders> cover_providers) {

  // Ignore Radio Paradise "commercial" break.
  // The search is ended from the event loop, like when there are no providers.
  if (request_.artist.compare("commercial-free"_L1, Qt::CaseInsensitive) == 0 && request_.title.compare("listener-supported"_L1, Qt::CaseInsensitive) == 0) {
    QMetaObject::invokeMethod(this, &AlbumCoverFetcherSearch::TerminateSearch, Qt::QueuedConnection);
    return;
  }

  QList<CoverProvider*> cover_providers_sorted = cover_providers->List();
  std::stable_sort(cover_providers_sorted.begin(), cover_providers_sorted.end(), ProviderCompareOrder);

  for (CoverProvider *provider : std::as_const(cover_providers_sorted)) {

    if (!provider->enabled()) continue;

    // Skip any provider that requires authentication but is not authenticated.
    if (provider->authentication_required() && !provider->authenticated()) {
      continue;
    }

    // Skip provider if it does not have batch set and we are doing a batch - "Fetch Missing Covers".
    if (!provider->batch() && request_.batch) {
      continue;
    }

    // If artist and album is missing, check if we can still use this provider by searching using title.
    if (!provider->allow_missing_album() && request_.album.isEmpty() && !request_.title.isEmpty()) {
      continue;
    }

    QObject::connect(provider, &CoverProvider::SearchResults, this, QOverload<const int, const CoverProviderSearchResults&>::of(&AlbumCoverFetcherSearch::ProviderSearchResults));
    QObject::connect(provider, &CoverProvider::SearchFinished, this, &AlbumCoverFetcherSearch::ProviderSearchFinished);
    const int id = cover_providers->NextId();
    const bool success = provider->StartSearch(request_.artist, request_.album, request_.title, id);

    if (success) {
      pending_requests_[id] = provider;
      statistics_.network_requests_made_++;
    }
  }

  // End this search before it even began if there are no providers.
  // It's ended from the event loop, since the search is started when the request is added, and the caller has to get the request ID before the result is emitted.
  if (pending_requests_.isEmpty()) {
    QMetaObject::invokeMethod(this, &AlbumCoverFetcherSearch::TerminateSearch, Qt::QueuedConnection);
  }

}

void AlbumCoverFetcherSearch::ProviderSearchResults(const int id, const CoverProviderSearchResults &results) {

  if (!pending_requests_.contains(id)) return;
  CoverProvider *provider = pending_requests_.value(id);
  ProviderSearchResults(provider, results);

}

void AlbumCoverFetcherSearch::ProviderSearchResults(CoverProvider *provider, const CoverProviderSearchResults &results) {

  CoverProviderSearchResults results_copy(results);
  for (int i = 0; i < results_copy.count(); ++i) {

    results_copy[i].provider = provider->name();
    results_copy[i].score_provider = provider->quality();

    const QString &request_artist = request_.artist;
    const QString &request_album = request_.album;
    const QString &result_artist = results_copy[i].artist;
    // The disc, "Remastered" and "Explicit" are removed from the album of the request, so they are ignored in the album of the result too.
    const QString result_album = Song::AlbumRemoveDiscMisc(results_copy[i].album);

    if (result_artist.compare(request_artist, Qt::CaseInsensitive) == 0) {
      results_copy[i].score_match += kScoreArtistMatch;
    }
    if (result_album.compare(request_album, Qt::CaseInsensitive) == 0) {
      results_copy[i].score_match += kScoreAlbumMatch;
    }
    if (result_artist.compare(request_artist, Qt::CaseInsensitive) != 0 && result_album.compare(request_album, Qt::CaseInsensitive) != 0) {
      results_copy[i].score_match += kScoreMismatch;
    }

    if (request_album.isEmpty() && result_artist.compare(request_artist, Qt::CaseInsensitive) != 0) {
      results_copy[i].score_match += kScoreArtistMismatch;
    }

    // Decrease the score if the search was based on artist and song title, since we have no album title to match the result against.
    // A track by the artist we searched for turns up on any number of compilations, and those are credited to the artist of the track, so they look like a perfect artist match.
    // Release metadata from the provider is trusted over the album title, which is only a guess.
    if (request_album.isEmpty()) {
      if (results_copy[i].compilation || results_copy[i].album_artist.compare("Various Artists"_L1, Qt::CaseInsensitive) == 0) {
        results_copy[i].score_match += kScoreCompilation;
      }
      else if (GenericAlbumTitleRegex().match(result_album).hasMatch()) {
        results_copy[i].score_match += kScoreGenericAlbumTitle;
      }
      else if (result_album.contains("soundtrack"_L1, Qt::CaseInsensitive)) {
        results_copy[i].score_match += kScoreSoundtrack;
      }
    }

    // Set the initial image quality score based on the size returned by the API, this is recalculated when the image is received.
    results_copy[i].score_quality += ScoreImage(results_copy[i].image_size);

  }

  // Add results from the current provider to our pool
  results_.append(results_copy);
  statistics_.total_images_by_provider_[provider->name()]++;

}

void AlbumCoverFetcherSearch::ProviderSearchFinished(const int id, const CoverProviderSearchResults &results) {

  if (!pending_requests_.contains(id)) return;

  CoverProvider *provider = pending_requests_.take(id);
  ProviderSearchResults(provider, results);

  // Do we have more providers left?
  if (!pending_requests_.isEmpty()) {
    return;
  }

  AllProvidersFinished();

}

void AlbumCoverFetcherSearch::AllProvidersFinished() {

  // Only finish the search once, the timeout would otherwise finish it again while the images are loading, and report no cover when the results are already taken for loading.
  timer_search_timeout_->stop();

  qLog(Debug) << "Search finished, got" << results_.count() << "results";

  if (cancel_requested_) {
    return;
  }

  // If we only wanted to do the search then we're done
  if (request_.search) {
    Q_EMIT SearchFinished(request_.id, results_);
    return;
  }

  // The cover is used without asking, so don't use the cover of another album when the album wasn't found.
  if (!request_.album.isEmpty()) {
    results_.removeIf([this](const CoverProviderSearchResult &result) { return !IsSameAlbum(request_.album, result.album); });
    qLog(Debug) << results_.count() << "results match the album" << request_.album;
    const QString comparable_request_album = ComparableAlbum(request_.album);
    for (CoverProviderSearchResult &result : results_) {
      if (ComparableAlbum(result.album) != comparable_request_album) result.score_match += kScoreOtherEdition;
    }
  }

  // No results?
  if (results_.isEmpty()) {
    statistics_.missing_images_++;
    Q_EMIT AlbumCoverFetched(request_.id, AlbumCoverImageResult());
    return;
  }

  // Now we have to load some images and figure out which one is the best.
  // We'll sort the list of results by current score, then load the first 3 images from each category and use some heuristics for additional score.
  // If no images are good enough we'll keep loading more images until we find one that is or we run out of results.

  std::stable_sort(results_.begin(), results_.end(), CoverProviderSearchResultCompareScore);

  FetchMoreImages();

}

// Returns true if the text only describes an edition of an album, like "Deluxe Edition" or "2009 Remaster", and not another album, like "Live" or "Blue Album".
bool AlbumCoverFetcherSearch::IsEdition(const QString &text) {

  static const QSet<QString> edition_words = {u"edition"_s, u"version"_s, u"deluxe"_s, u"expanded"_s, u"anniversary"_s, u"remaster"_s, u"remastered"_s, u"reissue"_s, u"bonus"_s, u"explicit"_s, u"clean"_s, u"mono"_s, u"stereo"_s, u"soundtrack"_s, u"ost"_s, u"picture"_s};
  // Words which are only ignored together with one of the words above.
  static const QSet<QString> additional_words = {u"super"_s, u"special"_s, u"limited"_s, u"collectors"_s, u"digital"_s, u"international"_s, u"japanese"_s, u"original"_s, u"motion"_s, u"movie"_s, u"film"_s, u"video"_s, u"game"_s, u"television"_s, u"tv"_s, u"music"_s, u"from"_s, u"track"_s, u"tracks"_s, u"with"_s, u"and"_s, u"the"_s};
  static const QRegularExpression regex_separators(u"[^\\p{L}\\p{N}]+"_s);
  static const QRegularExpression regex_year_or_ordinal(u"^([0-9]{4}|[0-9]+(st|nd|rd|th))$"_s);

  const QStringList words = text.toCaseFolded().remove(u'\'').remove(QChar(0x2019)).split(regex_separators, Qt::SkipEmptyParts);
  bool edition = false;
  for (const QString &word : words) {
    if (edition_words.contains(word)) {
      edition = true;
    }
    else if (!additional_words.contains(word) && !regex_year_or_ordinal.match(word).hasMatch()) {
      return false;
    }
  }

  return edition;

}

// Returns the name of the album without the editions in brackets at the end, since they differ between the providers.
QString AlbumCoverFetcherSearch::AlbumRemoveEdition(const QString &album) {

  static const QRegularExpression regex_brackets(u"\\s*(?:\\(([^()]*)\\)|\\[([^\\[\\]]*)\\])\\s*$"_s);

  QString name = Song::AlbumRemoveDiscMisc(album).trimmed();
  Q_FOREVER {
    const QRegularExpressionMatch match = regex_brackets.match(name);
    // Keep an album with the whole name in brackets.
    if (!match.hasMatch() || match.capturedStart() == 0 || !IsEdition(match.captured(1) + match.captured(2))) break;
    name = Song::AlbumRemoveDiscMisc(name.left(match.capturedStart())).trimmed();
  }

  return name;

}

// Returns the name of the album without case, accents, punctuation and spaces, since they differ between the providers.
QString AlbumCoverFetcherSearch::ComparableAlbum(const QString &album) {

  const QString name = Song::AlbumRemoveDiscMisc(album).trimmed();

  QString comparable_name;
  comparable_name.reserve(name.length());
  const QString normalized_name = QString(name).replace(u'&', "and"_L1).normalized(QString::NormalizationForm_KD).toCaseFolded();
  for (const QChar c : normalized_name) {
    if (c.isLetterOrNumber() || c.isSurrogate()) comparable_name.append(c);
  }

  // The name can have punctuation only.
  return comparable_name.isEmpty() ? name : comparable_name;

}

bool AlbumCoverFetcherSearch::IsSameAlbum(const QString &album1, const QString &album2) {
  return ComparableAlbum(AlbumRemoveEdition(album1)) == ComparableAlbum(AlbumRemoveEdition(album2));
}

void AlbumCoverFetcherSearch::FetchMoreImages() {

  // Take the highest scoring results, but at most one image per album.
  // Providers commonly return the same cover in several sizes, and loading three sizes of the same album tells us nothing the first one did not.
  // The sizes we skip are left in the list, so they are still available as a fallback in a later round if this one fails to load.
  QList<CoverProviderSearchResult> results_to_load;
  QStringList albums_to_load;
  for (int i = 0; i < results_.count() && results_to_load.count() < kImagesPerRound;) {
    const QString album_key = QStringLiteral("%1 - %2").arg(results_[i].artist.toLower(), results_[i].album.toLower());
    if (albums_to_load.contains(album_key)) {
      ++i;
      continue;
    }
    albums_to_load << album_key;
    results_to_load << results_.takeAt(i);
  }

  for (const CoverProviderSearchResult &result : std::as_const(results_to_load)) {

    qLog(Debug) << "Loading" << result.artist << result.album << result.image_url << "from" << result.provider << "with current score" << result.score();

    QNetworkRequest network_request(result.image_url);
    network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    QNetworkReply *image_reply = network_->get(network_request);
    QObject::connect(image_reply, &QNetworkReply::finished, this, [this, image_reply]() { ProviderCoverFetchFinished(image_reply); });
    pending_image_loads_.insert(image_reply, PendingImageLoad{next_image_load_number_++, result});
    image_load_timeout_->AddReply(image_reply);

    ++statistics_.network_requests_made_;

  }

  if (pending_image_loads_.isEmpty()) {
    // There were no more results?  Time to give up.
    SendBestImage();
  }

}

void AlbumCoverFetcherSearch::ProviderCoverFetchFinished(QNetworkReply *reply) {

  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  if (!pending_image_loads_.contains(reply)) return;
  const PendingImageLoad image_load = pending_image_loads_.take(reply);
  CoverProviderSearchResult result = image_load.result;

  statistics_.bytes_transferred_ += reply->bytesAvailable();

  if (cancel_requested_) return;

  if (reply->error() != QNetworkReply::NoError) {
    qLog(Error) << "Error requesting" << reply->url() << reply->errorString();
  }
  else if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
    qLog(Error) << "Error requesting" << reply->url() << "received HTTP code" << reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  }
  else {
    const QString mimetype = Utilities::MimeTypeFromContentType(reply->header(QNetworkRequest::ContentTypeHeader).toString());
    if (ImageUtils::IsSupportedImageType(mimetype)) {
      QByteArray image_data = reply->readAll();
      QString mime_type = Utilities::MimeTypeFromData(image_data);
      QImage image;
      if (image.loadFromData(image_data)) {
        if (result.image_size != QSize(0, 0) && result.image_size != image.size()) {
          qLog(Debug) << "API size for image" << result.image_size << "for" << reply->url() << "from" << result.provider << "did not match retrieved size" << image.size();
        }
        result.image_size = image.size();
        result.score_quality = ScoreImage(image.size());
        candidate_images_.insert(image_load.number, CandidateImage(result, AlbumCoverImageResult(result.image_url, mime_type, image_data, image)));
        qLog(Debug) << reply->url() << "from" << result.provider << "scored" << result.score();
      }
      else {
        qLog(Error) << "Error decoding image data from" << reply->url();
      }
    }
    else {
      qLog(Error) << "Unsupported mimetype for image reader:" << mimetype << "from" << reply->url();
    }
  }

  if (pending_image_loads_.isEmpty()) {
    // We've fetched everything we wanted to fetch for now, check if we have an image that's good enough.
    float best_score = 0.0;

    if (!candidate_images_.isEmpty()) {
      best_score = BestImage()->result.score();
      qLog(Debug) << "Best image so far has a score of" << best_score;
    }

    if (best_score >= kGoodScore) {
      SendBestImage();
    }
    else {
      FetchMoreImages();
    }
  }

}

float AlbumCoverFetcherSearch::ScoreImage(const QSize size) {

  if (size.width() == 0 || size.height() == 0) return 0.0;

  // A 500x500px image scores 1.0, bigger scores higher
  const float size_score = std::sqrt(static_cast<float>(size.width() * size.height())) / kTargetSize;

  // A 1:1 image scores 1.0, anything else scores less
  const float aspect_score = static_cast<float>(1.0) - static_cast<float>(std::max(size.width(), size.height()) - std::min(size.width(), size.height())) / static_cast<float>(std::max(size.height(), size.width()));

  return size_score + aspect_score;

}

// Returns the image with the highest score, there has to be at least one image.
// Images can have the same score, like when a provider returns all covers in the same size, then the one which was the best search result is used, no matter which one was received first.
QMap<int, AlbumCoverFetcherSearch::CandidateImage>::const_iterator AlbumCoverFetcherSearch::BestImage() const {

  return std::max_element(candidate_images_.constBegin(), candidate_images_.constEnd(), [](const CandidateImage &a, const CandidateImage &b) { return a.result.score() < b.result.score(); });

}

void AlbumCoverFetcherSearch::SendBestImage() {

  AlbumCoverImageResult result;

  if (!candidate_images_.isEmpty()) {
    const CandidateImage &best_image = *BestImage();
    result = best_image.album_cover;

    qLog(Info) << "Using" << best_image.result.image_url << "from" << best_image.result.provider << "with score" << best_image.result.score();

    statistics_.chosen_images_by_provider_[best_image.result.provider]++;
    statistics_.chosen_images_++;
    statistics_.chosen_width_ += result.image.width();
    statistics_.chosen_height_ += result.image.height();
  }
  else {
    statistics_.missing_images_++;
  }

  Q_EMIT AlbumCoverFetched(request_.id, result);

}

// Cancels all pending requests.  No Finished signals will be emitted, and it is the caller's responsibility to delete the AlbumCoverFetcherSearch.
void AlbumCoverFetcherSearch::Cancel() {

  cancel_requested_ = true;

  if (!pending_requests_.isEmpty()) {
    TerminateSearch();
  }
  else if (!pending_image_loads_.isEmpty()) {
    const QList<QNetworkReply*> replies = pending_image_loads_.keys();
    for (QNetworkReply *reply : replies) {
      QObject::disconnect(reply, &QNetworkReply::finished, this, nullptr);
      reply->abort();
      reply->deleteLater();
    }
    pending_image_loads_.clear();
  }

}

bool AlbumCoverFetcherSearch::ProviderCompareOrder(CoverProvider *a, CoverProvider *b) {
  return a->order() < b->order();
}

bool AlbumCoverFetcherSearch::CoverProviderSearchResultCompareScore(const CoverProviderSearchResult &a, const CoverProviderSearchResult &b) {
  return a.score() > b.score();
}

bool AlbumCoverFetcherSearch::CoverProviderSearchResultCompareNumber(const CoverProviderSearchResult &a, const CoverProviderSearchResult &b) {
  return a.number < b.number;
}
