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

#include <QObject>
#include <QPointer>
#include <QString>
#include <QSignalSpy>
#include <QCoreApplication>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/urlhandler.h"
#include "core/urlhandlers.h"
#include "streaming/streamingservice.h"
#include "streaming/streamingservices.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {

class FakeUrlHandler : public UrlHandler {
 public:
  explicit FakeUrlHandler(const QString &scheme, QObject *parent = nullptr) : UrlHandler(parent), scheme_(scheme) {}
  QString scheme() const override { return scheme_; }

 private:
  const QString scheme_;
};

// A service which registers a URL handler like the real services, and which exits when the test tells it to, since the real services exit asynchronously.
class FakeStreamingService : public StreamingService {
 public:
  explicit FakeStreamingService(const Song::Source source, const SharedPtr<UrlHandlers> url_handlers = SharedPtr<UrlHandlers>(), const bool exit_immediately = true)
      : StreamingService(source, u"Fake"_s, u"fake"_s, u"Fake"_s),
        exit_immediately_(exit_immediately),
        exit_called_(false),
        settings_loaded_(0) {
    if (url_handlers) {
      url_handlers->Register(new FakeUrlHandler(url_scheme(), this));
    }
  }

  void Exit() override {
    exit_called_ = true;
    if (exit_immediately_) Q_EMIT ExitFinished();
  }

  void ReloadSettings() override { ++settings_loaded_; }
  void ResetArtistsRequest() override { ++requests_reset_; }
  void ResetAlbumsRequest() override { ++requests_reset_; }
  void ResetSongsRequest() override { ++requests_reset_; }
  void CancelSearch() override { search_canceled_ = true; }

  void FinishExit() { Q_EMIT ExitFinished(); }

  bool exit_called() const { return exit_called_; }
  int settings_loaded() const { return settings_loaded_; }
  int requests_reset() const { return requests_reset_; }
  bool search_canceled() const { return search_canceled_; }

 private:
  const bool exit_immediately_;
  bool exit_called_;
  int settings_loaded_;
  int requests_reset_ = 0;
  bool search_canceled_ = false;
};

}  // namespace

TEST(StreamingServicesTest, AddServiceLoadsSettingsAndEmitsServiceAdded) {

  StreamingServices streaming_services;
  QSignalSpy spy_added(&streaming_services, &StreamingServices::ServiceAdded);

  SharedPtr<FakeStreamingService> service = make_shared<FakeStreamingService>(Song::Source::Tidal);
  streaming_services.AddService(service);

  EXPECT_EQ(service->settings_loaded(), 1);
  EXPECT_EQ(spy_added.count(), 1);
  EXPECT_EQ(streaming_services.ServiceBySource(Song::Source::Tidal), service);
  EXPECT_EQ(streaming_services.services().count(), 1);

}

TEST(StreamingServicesTest, AddServiceIgnoresSecondServiceForSameSource) {

  StreamingServices streaming_services;
  SharedPtr<FakeStreamingService> service1 = make_shared<FakeStreamingService>(Song::Source::Tidal);
  SharedPtr<FakeStreamingService> service2 = make_shared<FakeStreamingService>(Song::Source::Tidal);
  streaming_services.AddService(service1);

  QSignalSpy spy_added(&streaming_services, &StreamingServices::ServiceAdded);
  streaming_services.AddService(service2);

  EXPECT_EQ(spy_added.count(), 0);
  EXPECT_EQ(service2->settings_loaded(), 0);
  EXPECT_EQ(streaming_services.ServiceBySource(Song::Source::Tidal), service1);

}

TEST(StreamingServicesTest, RemoveServiceEmitsServiceRemovedAndExitsService) {

  StreamingServices streaming_services;
  SharedPtr<FakeStreamingService> service = make_shared<FakeStreamingService>(Song::Source::Tidal);
  streaming_services.AddService(service);

  QSignalSpy spy_removed(&streaming_services, &StreamingServices::ServiceRemoved);
  streaming_services.RemoveService(Song::Source::Tidal);

  EXPECT_EQ(spy_removed.count(), 1);
  EXPECT_TRUE(service->exit_called());
  EXPECT_EQ(streaming_services.ServiceBySource(Song::Source::Tidal), nullptr);
  EXPECT_TRUE(streaming_services.services().isEmpty());

}

// The removed service can be kept by its songs in the playlists, its requests would otherwise update the tables of the service which replaces it.
TEST(StreamingServicesTest, RemoveServiceStopsRequests) {

  StreamingServices streaming_services;
  SharedPtr<FakeStreamingService> service = make_shared<FakeStreamingService>(Song::Source::Tidal);
  streaming_services.AddService(service);

  streaming_services.RemoveService(Song::Source::Tidal);

  EXPECT_EQ(service->requests_reset(), 3);
  EXPECT_TRUE(service->search_canceled());

}

TEST(StreamingServicesTest, RemoveServiceWhichIsNotAddedDoesNothing) {

  StreamingServices streaming_services;
  QSignalSpy spy_removed(&streaming_services, &StreamingServices::ServiceRemoved);

  streaming_services.RemoveService(Song::Source::Tidal);

  EXPECT_EQ(spy_removed.count(), 0);

}

TEST(StreamingServicesTest, RemovedServiceIsReleasedWhenItHasExited) {

  StreamingServices streaming_services;
  SharedPtr<FakeStreamingService> service = make_shared<FakeStreamingService>(Song::Source::Tidal, SharedPtr<UrlHandlers>(), false);
  QPointer<FakeStreamingService> service_pointer(&*service);
  streaming_services.AddService(service);
  streaming_services.RemoveService(Song::Source::Tidal);
  service.reset();

  // The service is kept until it has exited, since its collection backends are in the database thread.
  QCoreApplication::processEvents();
  ASSERT_FALSE(service_pointer.isNull());

  service_pointer->FinishExit();
  // It's not released while it's emitting the signal.
  ASSERT_FALSE(service_pointer.isNull());

  QCoreApplication::processEvents();
  EXPECT_TRUE(service_pointer.isNull());

}

TEST(StreamingServicesTest, RemovedServiceWhichExitedDoesNotFinishExit) {

  StreamingServices streaming_services;
  SharedPtr<FakeStreamingService> service = make_shared<FakeStreamingService>(Song::Source::Tidal);
  streaming_services.AddService(service);

  QSignalSpy spy_exit_finished(&streaming_services, &StreamingServices::ExitFinished);
  streaming_services.RemoveService(Song::Source::Tidal);

  EXPECT_EQ(spy_exit_finished.count(), 0);

}

TEST(StreamingServicesTest, ExitWaitsForServiceWhichIsBeingRemoved) {

  StreamingServices streaming_services;
  SharedPtr<FakeStreamingService> removed_service = make_shared<FakeStreamingService>(Song::Source::Tidal, SharedPtr<UrlHandlers>(), false);
  SharedPtr<FakeStreamingService> service = make_shared<FakeStreamingService>(Song::Source::Qobuz, SharedPtr<UrlHandlers>(), false);
  streaming_services.AddService(removed_service);
  streaming_services.AddService(service);
  streaming_services.RemoveService(Song::Source::Tidal);

  QSignalSpy spy_exit_finished(&streaming_services, &StreamingServices::ExitFinished);
  streaming_services.Exit();
  EXPECT_TRUE(service->exit_called());
  EXPECT_EQ(spy_exit_finished.count(), 0);

  service->FinishExit();
  EXPECT_EQ(spy_exit_finished.count(), 0);

  removed_service->FinishExit();
  EXPECT_EQ(spy_exit_finished.count(), 1);

}

TEST(StreamingServicesTest, ExitWithoutServicesFinishesExit) {

  StreamingServices streaming_services;
  QSignalSpy spy_exit_finished(&streaming_services, &StreamingServices::ExitFinished);

  streaming_services.Exit();

  EXPECT_EQ(spy_exit_finished.count(), 1);

}

TEST(StreamingServicesTest, RemoveServiceUnregistersUrlHandler) {

  SharedPtr<UrlHandlers> url_handlers = make_shared<UrlHandlers>();
  StreamingServices streaming_services(url_handlers);
  SharedPtr<FakeStreamingService> service = make_shared<FakeStreamingService>(Song::Source::Tidal, url_handlers, false);
  streaming_services.AddService(service);
  ASSERT_TRUE(url_handlers->CanHandle(u"fake"_s));

  // The removed service is kept by the test, like by songs in the playlists, the URL handler is unregistered anyway.
  streaming_services.RemoveService(Song::Source::Tidal);
  EXPECT_FALSE(url_handlers->CanHandle(u"fake"_s));

  // So the URL handler of a new service for the same source can be registered.
  SharedPtr<FakeStreamingService> new_service = make_shared<FakeStreamingService>(Song::Source::Tidal, url_handlers);
  streaming_services.AddService(new_service);
  UrlHandler *url_handler = url_handlers->GetUrlHandler(u"fake"_s);
  ASSERT_NE(url_handler, nullptr);
  EXPECT_EQ(url_handler->parent(), &*new_service);

  service->FinishExit();
  QCoreApplication::processEvents();

}

TEST(StreamingServicesTest, RemoveServiceDoesNotUnregisterUrlHandlerOfOtherService) {

  SharedPtr<UrlHandlers> url_handlers = make_shared<UrlHandlers>();
  StreamingServices streaming_services(url_handlers);

  // A handler for the same scheme which is not from the service.
  FakeUrlHandler *other_url_handler = new FakeUrlHandler(u"fake"_s);
  url_handlers->Register(other_url_handler);

  // The service can't register its URL handler, since the scheme is taken.
  SharedPtr<FakeStreamingService> service = make_shared<FakeStreamingService>(Song::Source::Tidal, url_handlers);
  streaming_services.AddService(service);
  streaming_services.RemoveService(Song::Source::Tidal);

  EXPECT_EQ(url_handlers->GetUrlHandler(u"fake"_s), other_url_handler);

  url_handlers->Unregister(other_url_handler);
  delete other_url_handler;

}
