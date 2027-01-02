/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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
#include <cstring>

#include "gtest_include.h"

#include <QtGlobal>
#include <QCoreApplication>
#include <QMetaObject>
#include <QList>
#include <QByteArray>
#include <QString>
#include <QVariant>
#include <QUrl>
#include <QUrlQuery>
#include <QPointer>
#include <QComboBox>
#include <QPushButton>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QScopeGuard>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/taskmanager.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "constants/radiobrowsersettings.h"
#include "radios/radiobrowserservice.h"
#include "radios/radiobrowsersearchview.h"
#include "radios/radioviewcontainer.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {

// A reply which is finished or fails when the test tells it to.
class ControlledNetworkReply : public QNetworkReply {
 public:
  explicit ControlledNetworkReply(const QNetworkRequest &network_request, QObject *parent = nullptr) : QNetworkReply(parent), pos_(0) {
    setRequest(network_request);
    setUrl(network_request.url());
    setOperation(QNetworkAccessManager::GetOperation);
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
  }

  void abort() override {
    if (isFinished()) return;
    setError(QNetworkReply::OperationCanceledError, u"Operation canceled"_s);
    setFinished(true);
    Q_EMIT finished();
  }

  void Finish(const QByteArray &data) {
    if (isFinished()) return;
    data_ = data;
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
    setFinished(true);
    Q_EMIT finished();
  }

  void Fail() {
    if (isFinished()) return;
    setError(QNetworkReply::TemporaryNetworkFailureError, u"Temporary network failure"_s);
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

// Keeps the replies open until the test finishes them.
class ControlledNetworkAccessManager : public NetworkAccessManager {
 public:
  QList<QPointer<ControlledNetworkReply>> replies;
  // The URLs are kept, the replies are deleted when they're handled.
  QList<QUrl> urls;

  bool WaitForRequests(const int count) const {
    return QTest::qWaitFor([this, count]() { return replies.count() >= count; }, 5000) && replies.count() == count;
  }

  ControlledNetworkReply *Reply(const int i) const { return replies.value(i); }

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)
    ControlledNetworkReply *reply = new ControlledNetworkReply(network_request, this);
    replies << reply;
    urls << network_request.url();
    return reply;
  }
};

// Two stations, as many as the search limit of the test, so there are more results to load.
constexpr char kStations[] = R"([{"name": "Station 1", "url": "http://localhost/1"}, {"name": "Station 2", "url": "http://localhost/2"}])";

// Regression test: loading more results advanced the offset before the request, so loading more again after the request failed skipped the results which failed to load.
TEST(RadioBrowserSearchViewTest, LoadMoreAfterErrorLoadsSameResultsAgain) {

  {
    Settings s;
    s.beginGroup(QLatin1String(RadioBrowserSettings::kSettingsGroup));
    s.setValue(QLatin1String(RadioBrowserSettings::kSearchLimit), 2);
    s.endGroup();
  }
  const auto settings_guard = qScopeGuard([]() { Settings().remove(QLatin1String(RadioBrowserSettings::kSettingsGroup)); });

  SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  RadioBrowserService service(make_shared<TaskManager>(), network);
  RadioBrowserSearchView view;
  view.Init(&service);

  QPushButton *button_loadmore = view.findChild<QPushButton*>(u"button_loadmore"_s);
  ASSERT_NE(nullptr, button_loadmore);

  // The server is tested before the first search.
  ASSERT_TRUE(QMetaObject::invokeMethod(&view, "SearchTriggered", Qt::DirectConnection));
  ASSERT_TRUE(network->WaitForRequests(1));
  ASSERT_EQ(u"/json/stats"_s, network->urls.value(0).path());
  network->Reply(0)->Finish("{}");
  ASSERT_TRUE(network->WaitForRequests(2));
  ASSERT_EQ(u"/json/stations/search"_s, network->urls.value(1).path());
  EXPECT_EQ(u"0"_s, QUrlQuery(network->urls.value(1)).queryItemValue(u"offset"_s));
  network->Reply(1)->Finish(kStations);
  ASSERT_FALSE(button_loadmore->isHidden());

  button_loadmore->click();
  ASSERT_TRUE(network->WaitForRequests(3));
  EXPECT_EQ(u"2"_s, QUrlQuery(network->urls.value(2)).queryItemValue(u"offset"_s));
  network->Reply(2)->Fail();

  // The server is tested again after the search failed.
  button_loadmore->click();
  ASSERT_TRUE(network->WaitForRequests(4));
  ASSERT_EQ(u"/json/stats"_s, network->urls.value(3).path());
  network->Reply(3)->Finish("{}");
  ASSERT_TRUE(network->WaitForRequests(5));
  ASSERT_EQ(u"/json/stations/search"_s, network->urls.value(4).path());
  EXPECT_EQ(u"2"_s, QUrlQuery(network->urls.value(4)).queryItemValue(u"offset"_s));
  network->Reply(4)->Finish(kStations);

  // After the results were loaded, the next results are loaded after them.
  button_loadmore->click();
  ASSERT_TRUE(network->WaitForRequests(6));
  EXPECT_EQ(u"4"_s, QUrlQuery(network->urls.value(5)).queryItemValue(u"offset"_s));

}

class RadioBrowserSearchViewSettingsTest : public ::testing::Test {
 protected:
  RadioBrowserSearchViewSettingsTest() : network_(make_shared<ControlledNetworkAccessManager>()), service_(make_shared<TaskManager>(), network_) {}

  void SetUp() override { Settings().remove(QLatin1String(RadioBrowserSettings::kSettingsGroup)); }
  void TearDown() override { Settings().remove(QLatin1String(RadioBrowserSettings::kSettingsGroup)); }

  static void SaveSetting(const char *key, const QVariant &value) {
    Settings s;
    s.beginGroup(QLatin1String(RadioBrowserSettings::kSettingsGroup));
    s.setValue(QLatin1String(key), value);
    s.endGroup();
  }

  // Loads the countries like when the view is shown, which also starts the first search.
  void LoadCountriesAndSearch() {
    service_.FetchCountries();
    ASSERT_TRUE(network_->WaitForRequests(1));
    network_->Reply(0)->Finish("{}");
    ASSERT_TRUE(network_->WaitForRequests(2));
    ASSERT_EQ(u"/json/countrycodes"_s, network_->urls.value(1).path());
    network_->Reply(1)->Finish(R"([{"name": "NO", "stationcount": 1}, {"name": "SE", "stationcount": 1}])");
    ASSERT_TRUE(network_->WaitForRequests(3));
    network_->Reply(2)->Finish(kStations);
  }

  QString SearchParameter(const int request, const QString &name) const { return QUrlQuery(network_->urls.value(request)).queryItemValue(name); }

  static QComboBox *ComboBox(const RadioViewContainer &container, const QString &name) { return container.findChild<QComboBox*>(name); }

  SharedPtr<ControlledNetworkAccessManager> network_;
  RadioBrowserService service_;
};

// Regression test: the default sort order and country were only read at startup, so changing them in the settings had no effect until restart.
TEST_F(RadioBrowserSearchViewSettingsTest, ChangedDefaultsAreUsed) {

  RadioViewContainer container;
  container.search_view()->Init(&service_);
  LoadCountriesAndSearch();
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_EQ(u"votes"_s, SearchParameter(2, u"order"_s));
  EXPECT_EQ(QString(), SearchParameter(2, u"countrycode"_s));

  // Both are changed with one search.
  SaveSetting(RadioBrowserSettings::kDefaultSort, u"name"_s);
  SaveSetting(RadioBrowserSettings::kDefaultCountry, u"NO"_s);
  container.ReloadSettings();
  ASSERT_TRUE(network_->WaitForRequests(4));
  EXPECT_EQ(u"name"_s, SearchParameter(3, u"order"_s));
  EXPECT_EQ(u"NO"_s, SearchParameter(3, u"countrycode"_s));
  network_->Reply(3)->Finish(kStations);

  // No default country selects all countries again.
  SaveSetting(RadioBrowserSettings::kDefaultCountry, QString());
  container.ReloadSettings();
  ASSERT_TRUE(network_->WaitForRequests(5));
  EXPECT_EQ(u"name"_s, SearchParameter(4, u"order"_s));
  EXPECT_EQ(QString(), SearchParameter(4, u"countrycode"_s));

}

// The settings are also reloaded when other settings were changed, the sort order and country selected in the view must be kept then.
TEST_F(RadioBrowserSearchViewSettingsTest, SelectionIsKeptWhenDefaultsAreNotChanged) {

  RadioViewContainer container;
  container.search_view()->Init(&service_);
  LoadCountriesAndSearch();
  ASSERT_FALSE(HasFatalFailure());

  QComboBox *combo_sort = ComboBox(container, u"combo_sort"_s);
  QComboBox *combo_country = ComboBox(container, u"combo_country"_s);
  combo_sort->setCurrentIndex(combo_sort->findData(u"bitrate"_s));
  combo_country->setCurrentIndex(combo_country->findData(u"SE"_s));
  ASSERT_TRUE(network_->WaitForRequests(5));

  container.ReloadSettings();
  QCoreApplication::processEvents();
  EXPECT_EQ(5, network_->urls.count());
  EXPECT_EQ(u"bitrate"_s, combo_sort->currentData().toString());
  EXPECT_EQ(u"SE"_s, combo_country->currentData().toString());

  // Only the sort order is changed when only the default sort order was changed.
  SaveSetting(RadioBrowserSettings::kDefaultSort, u"name"_s);
  container.ReloadSettings();
  ASSERT_TRUE(network_->WaitForRequests(6));
  EXPECT_EQ(u"name"_s, SearchParameter(5, u"order"_s));
  EXPECT_EQ(u"SE"_s, SearchParameter(5, u"countrycode"_s));

}

// Regression test: the search limit and "Hide broken stations" were only read at startup.
// They are used from the next search, loading more results must use the same as the search, otherwise results would be skipped or added twice.
TEST_F(RadioBrowserSearchViewSettingsTest, ChangedSearchOptionsAreUsedForNextSearch) {

  SaveSetting(RadioBrowserSettings::kSearchLimit, 2);

  RadioViewContainer container;
  container.search_view()->Init(&service_);
  LoadCountriesAndSearch();
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_EQ(u"2"_s, SearchParameter(2, u"limit"_s));
  EXPECT_EQ(u"true"_s, SearchParameter(2, u"hidebroken"_s));

  SaveSetting(RadioBrowserSettings::kSearchLimit, 50);
  SaveSetting(RadioBrowserSettings::kHideBroken, false);
  container.ReloadSettings();

  container.findChild<QPushButton*>(u"button_loadmore"_s)->click();
  ASSERT_TRUE(network_->WaitForRequests(4));
  EXPECT_EQ(u"2"_s, SearchParameter(3, u"offset"_s));
  EXPECT_EQ(u"2"_s, SearchParameter(3, u"limit"_s));
  EXPECT_EQ(u"true"_s, SearchParameter(3, u"hidebroken"_s));
  network_->Reply(3)->Finish(kStations);

  ASSERT_TRUE(QMetaObject::invokeMethod(container.search_view(), "SearchTriggered", Qt::DirectConnection));
  ASSERT_TRUE(network_->WaitForRequests(5));
  EXPECT_EQ(u"0"_s, SearchParameter(4, u"offset"_s));
  EXPECT_EQ(u"50"_s, SearchParameter(4, u"limit"_s));
  EXPECT_EQ(QString(), SearchParameter(4, u"hidebroken"_s));

}

// Regression test: selecting a default sort order other than votes at startup started a search, also when the view was never shown.
TEST_F(RadioBrowserSearchViewSettingsTest, NoSearchBeforeViewIsShown) {

  SaveSetting(RadioBrowserSettings::kDefaultSort, u"name"_s);

  RadioViewContainer container;
  container.search_view()->Init(&service_);
  SaveSetting(RadioBrowserSettings::kDefaultSort, u"bitrate"_s);
  container.ReloadSettings();
  QCoreApplication::processEvents();
  EXPECT_EQ(0, network_->urls.count());
  EXPECT_EQ(u"bitrate"_s, ComboBox(container, u"combo_sort"_s)->currentData().toString());

}

}  // namespace
