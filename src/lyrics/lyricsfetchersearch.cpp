/*
 * Strawberry Music Player
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>
#include <utility>

#include <QTimer>
#include <QList>

#include "core/logging.h"
#include "includes/shared_ptr.h"
#include "lyricsfetchersearch.h"
#include "lyricssearchrequest.h"
#include "lyricssearchresult.h"
#include "lyricsprovider.h"
#include "lyricsproviders.h"

using namespace Qt::Literals::StringLiterals;

namespace {
// Two-stage search timeout: at kSearchEarlyTimeoutMs we finish the search if any provider has returned results so far; at kSearchTimeoutMs we finish unconditionally even if some providers haven't responded yet.
constexpr int kSearchEarlyTimeoutMs = 6000;
constexpr int kSearchTimeoutMs = 15000;
constexpr int kGoodLyricsLength = 60;
constexpr float kHighScore = 2.5;
constexpr float kHighScoreWithoutAlbum = 2.0;
}  // namespace

// With search, all providers are searched and all results are emitted with SearchFinished, otherwise the best lyrics are emitted with LyricsFetched.
// With synced, only the providers with synchronized lyrics are searched, and only lyrics with synchronized lyrics are used.
LyricsFetcherSearch::LyricsFetcherSearch(const quint64 id, const LyricsSearchRequest &request, const bool search, const bool synced, QObject *parent)
    : QObject(parent),
      id_(id),
      request_(request),
      search_(search),
      synced_(synced),
      timer_search_early_timeout_(new QTimer(this)),
      timer_search_timeout_(new QTimer(this)),
      cancel_requested_(false),
      finished_(false) {

  QObject::connect(timer_search_early_timeout_, &QTimer::timeout, this, &LyricsFetcherSearch::EarlyTimeout);
  QObject::connect(timer_search_timeout_, &QTimer::timeout, this, &LyricsFetcherSearch::SearchTimeout);

  timer_search_early_timeout_->setSingleShot(true);
  timer_search_early_timeout_->setInterval(kSearchEarlyTimeoutMs);

  timer_search_timeout_->setSingleShot(true);
  timer_search_timeout_->setInterval(kSearchTimeoutMs);

}

void LyricsFetcherSearch::CancelRequests() {

  const QList<int> keys = pending_requests_.keys();
  for (const int id : keys) {
    pending_requests_.take(id)->CancelSearch(id);
  }

}

void LyricsFetcherSearch::Start(SharedPtr<LyricsProviders> lyrics_providers) {

  // Ignore Radio Paradise "commercial" break.
  if (request_.artist.compare("commercial-free"_L1, Qt::CaseInsensitive) == 0 && request_.title.compare("listener-supported"_L1, Qt::CaseInsensitive) == 0) {
    FinishSearch();
    return;
  }

  QList<LyricsProvider*> lyrics_providers_sorted = lyrics_providers->List();
  std::stable_sort(lyrics_providers_sorted.begin(), lyrics_providers_sorted.end(), ProviderCompareOrder);

  for (LyricsProvider *provider : std::as_const(lyrics_providers_sorted)) {
    if (!provider->is_enabled() || (provider->authentication_required() && !provider->authenticated())) continue;
    // Only the providers with synchronized lyrics when searching for synchronized lyrics.
    if (synced_ && !provider->synced_lyrics()) continue;
    provider_orders_.insert(provider->name(), provider->order());
    QObject::connect(provider, &LyricsProvider::SearchFinished, this, &LyricsFetcherSearch::ProviderSearchFinished);
    const int id = lyrics_providers->NextId();
    const bool success = provider->StartSearchAsync(id, request_);
    if (success) {
      pending_requests_.insert(id, provider);
    }
  }

  if (pending_requests_.isEmpty()) {
    FinishSearch();
    return;
  }

  timer_search_early_timeout_->start();
  timer_search_timeout_->start();

}

// Without an album, like for radio streams, the album is not part of the score, otherwise lyrics from a provider which does not return the album would have a higher score than lyrics from a provider which does.
void LyricsFetcherSearch::ProviderSearchFinished(const int id, const LyricsSearchResults &results) {

  if (!pending_requests_.contains(id)) return;
  LyricsProvider *provider = pending_requests_.take(id);

  // Only the lyrics with synchronized lyrics when searching for synchronized lyrics.
  LyricsSearchResults results_copy;
  for (const LyricsSearchResult &result : results) {
    if (!synced_ || !result.synced_lyrics.isEmpty()) {
      results_copy << result;
    }
  }
  for (int i = 0; i < results_copy.size(); ++i) {
    results_copy[i].provider = provider->name();
    results_copy[i].score = 0.0;
    if (LyricsProvider::TextMatches(request_.albumartist, results_copy[i].artist) || LyricsProvider::TextMatches(request_.artist, results_copy[i].artist)) {
      results_copy[i].score += 0.5;
    }
    if (!request_.album.isEmpty() && LyricsProvider::TextMatches(request_.album, results_copy[i].album)) {
      results_copy[i].score += 0.5;
    }
    if (LyricsProvider::TextMatches(request_.title, results_copy[i].title)) {
      results_copy[i].score += 0.5;
    }
    if (!LyricsProvider::TextMatches(request_.artist, results_copy[i].artist) && !LyricsProvider::TextMatches(request_.title, results_copy[i].title)) {
      results_copy[i].score -= 1.5;
    }
    if (results_copy[i].lyrics.size() > kGoodLyricsLength) results_copy[i].score += 1.0;
  }

  results_.append(results_copy);
  // The best lyrics first, the order of the providers decides between lyrics with the same score, not the order in which the providers replied.
  std::stable_sort(results_.begin(), results_.end(), [this](const LyricsSearchResult &a, const LyricsSearchResult &b) { return LyricsSearchResultBetter(a, b); });

  if (!pending_requests_.isEmpty()) {
    const float high_score = request_.album.isEmpty() ? kHighScoreWithoutAlbum : kHighScore;
    // When searching all providers, wait for all of them.
    // With the highest score, there's no need to wait for providers after the provider of the best lyrics in the order of the providers, since they can't have better lyrics.
    if (!search_ && !results_.isEmpty() && results_.first().score >= high_score && !ProviderBeforePending(results_.first().provider)) {
      qLog(Debug) << "Got lyrics with high score from" << results_.first().provider << "for" << request_.artist << request_.title << "score" << results_.first().score << "finishing search.";
      FinishSearch();
    }
    return;
  }

  FinishSearch();

}

void LyricsFetcherSearch::EarlyTimeout() {

  if (finished_) return;

  // Wait for the hard timeout if no provider has produced results yet, or when searching all providers.
  if (search_ || results_.isEmpty()) return;

  qLog(Debug) << "Lyrics search for" << request_.artist << request_.album << request_.title << "finishing at early timeout with" << results_.size() << "result(s) from" << pending_requests_.size() << "still-pending provider(s)";

  FinishSearch();

}

void LyricsFetcherSearch::SearchTimeout() {

  if (finished_) return;

  qLog(Debug) << "Lyrics search for" << request_.artist << request_.album << request_.title << "timed out for remaining" << pending_requests_.size() << "providers";

  FinishSearch();

}

void LyricsFetcherSearch::FinishSearch() {

  if (cancel_requested_ || finished_) return;

  if (!pending_requests_.isEmpty()) {
    CancelRequests();
  }

  if (timer_search_early_timeout_->isActive()) {
    timer_search_early_timeout_->stop();
  }
  if (timer_search_timeout_->isActive()) {
    timer_search_timeout_->stop();
  }

  // Set before emitting, since the receiver can delete this search.
  finished_ = true;

  if (search_) {
    qLog(Debug) << "Found" << results_.size() << "lyrics for" << request_.artist << request_.title;
    Q_EMIT SearchFinished(id_, results_);
  }
  else if (results_.isEmpty()) {
    qLog(Debug) << "No lyrics for" << request_.artist << request_.title;
    Q_EMIT LyricsFetched(id_);
  }
  else {
    qLog(Debug) << "Using lyrics from" << results_.first().provider << "for" << request_.artist << request_.title << "with score" << results_.first().score;
    Q_EMIT LyricsFetched(id_, results_.constFirst());
  }

}

void LyricsFetcherSearch::Cancel() {

  cancel_requested_ = true;

  if (!pending_requests_.isEmpty()) {
    CancelRequests();
  }

}

bool LyricsFetcherSearch::ProviderCompareOrder(LyricsProvider *a, LyricsProvider *b) {
  return a->order() < b->order();
}

// Returns true if a provider before the given provider in the order of the providers hasn't replied yet.
bool LyricsFetcherSearch::ProviderBeforePending(const QString &provider_name) const {

  // The order of the providers when the search started, the same as for sorting the lyrics, since the order can be changed in the settings during the search.
  const int order = provider_orders_.value(provider_name);
  for (LyricsProvider *provider : pending_requests_) {
    if (provider_orders_.value(provider->name()) < order) return true;
  }

  return false;

}

bool LyricsFetcherSearch::LyricsSearchResultBetter(const LyricsSearchResult &a, const LyricsSearchResult &b) const {

  if (a.score != b.score) return a.score > b.score;

  return provider_orders_.value(a.provider) < provider_orders_.value(b.provider);

}
