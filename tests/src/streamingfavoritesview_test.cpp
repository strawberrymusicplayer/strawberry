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

#include <gtest/gtest.h>

#include <QObject>
#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include <QList>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QMenu>
#include <QPoint>
#include <QString>
#include <QStringList>
#include <QTreeView>
#include <QWidget>
#include <QAction>

#include "includes/shared_ptr.h"
#include "includes/scoped_ptr.h"
#include "core/memorydatabase.h"
#include "settings/settings.h"
#include "collection/collectionmanager.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmodel.h"
#include "collection/collectionfilterwidget.h"
#include "collection/savedgroupingmanager.h"
#include "covermanager/albumcoverloader.h"
#include "tagger/taggerclient.h"
#include "streaming/streamingservice.h"
#include "streaming/streamingfavoritesview.h"
#include "streaming/streamingsearchview.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kSettingsGroup[] = "StreamingFavoritesViewTest";

// A service with collections of artists and albums, they share the saved groupings with the search.
class FakeStreamingService : public StreamingService {
 public:
  FakeStreamingService() : StreamingService(Song::Source::Tidal, u"Fake"_s, u"fake"_s, QLatin1String(kSettingsGroup)) {
    database_ = make_shared<MemoryDatabase>(nullptr);
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, nullptr, Song::Source::Tidal, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    artists_model_.reset(new CollectionModel(backend_, nullptr));
    albums_model_.reset(new CollectionModel(backend_, nullptr));
  }

  void Exit() override {}

  CollectionModel *artists_collection_model() override { return &*artists_model_; }
  CollectionModel *albums_collection_model() override { return &*albums_model_; }
  CollectionFilter *artists_collection_filter_model() override { return artists_model_->filter(); }
  CollectionFilter *albums_collection_filter_model() override { return albums_model_->filter(); }

 private:
  SharedPtr<MemoryDatabase> database_;
  SharedPtr<CollectionBackend> backend_;
  ScopedPtr<CollectionModel> artists_model_;
  ScopedPtr<CollectionModel> albums_model_;
};

// Returns if the filter widget is in the container of the collection view, the header of the container includes a generated header.
bool InSameContainer(const QWidget *filter_widget, const QWidget *collection_view) {

  for (const QWidget *widget = filter_widget->parentWidget(); widget; widget = widget->parentWidget()) {
    if (widget->inherits("StreamingCollectionViewContainer")) return widget->isAncestorOf(collection_view);
  }

  return false;

}

bool HasAction(const QObject *object, const QString &text) {

  const QList<QAction*> actions = object->findChildren<QAction*>();
  for (const QAction *action : actions) {
    if (action->text() == text) return true;
  }

  return false;

}

// Regression test: the collections of a streaming service and its search share the saved groupings, but only the collection where a grouping was saved updated its menu, the others only had it after a restart.
TEST(StreamingFavoritesViewTest, SavedGroupingIsAddedToAllMenus) {

  const QString saved_groupings_settings_group = SavedGroupingManager::GetSavedGroupingsSettingsGroup(QLatin1String(kSettingsGroup));
  Settings().remove(saved_groupings_settings_group);

  SharedPtr<FakeStreamingService> service = make_shared<FakeStreamingService>();
  StreamingFavoritesView view(service, make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()), QLatin1String(kSettingsGroup));

  CollectionFilterWidget *artists_filter_widget = nullptr;
  CollectionFilterWidget *albums_filter_widget = nullptr;
  const QList<CollectionFilterWidget*> filter_widgets = view.findChildren<CollectionFilterWidget*>();
  for (CollectionFilterWidget *filter_widget : filter_widgets) {
    if (InSameContainer(filter_widget, view.artists_collection_view())) artists_filter_widget = filter_widget;
    if (InSameContainer(filter_widget, view.albums_collection_view())) albums_filter_widget = filter_widget;
  }
  ASSERT_NE(nullptr, artists_filter_widget);
  ASSERT_NE(nullptr, albums_filter_widget);
  ASSERT_NE(artists_filter_widget, albums_filter_widget);

  // A grouping is saved in the collection of the artists.
  {
    Settings s;
    s.beginGroup(saved_groupings_settings_group);
    QByteArray buffer;
    QDataStream datastream(&buffer, QIODevice::WriteOnly);
    datastream << CollectionModel::Grouping(CollectionModel::GroupBy::Genre, CollectionModel::GroupBy::Album);
    SavedGroupingManager::SaveGrouping(s, u"Saved grouping"_s, buffer);
    s.endGroup();
  }
  artists_filter_widget->UpdateGroupByActions();
  Q_EMIT artists_filter_widget->SavedGroupingsChanged();

  EXPECT_TRUE(HasAction(artists_filter_widget, u"Saved grouping"_s));
  EXPECT_TRUE(HasAction(albums_filter_widget, u"Saved grouping"_s));
  EXPECT_TRUE(HasAction(view.search_view(), u"Saved grouping"_s));

  Settings().remove(saved_groupings_settings_group);

}

// Regression test: the internal name of the service was shown in the menus, which is in lower case.
TEST(StreamingFavoritesViewTest, MenusHaveDisplayNameOfService) {

  Settings().remove(QLatin1String(kSettingsGroup));

  StreamingFavoritesView view(make_shared<FakeStreamingService>(), make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>()), QLatin1String(kSettingsGroup));

  // The context menu of the search results is created when it's opened.
  QTreeView *results = view.search_view()->findChild<QTreeView*>(u"results"_s);
  ASSERT_NE(nullptr, results);
#if QT_VERSION >= QT_VERSION_CHECK(6, 13, 0)
  QContextMenuEvent event(QPoint(1, 1), results->mapToGlobal(QPoint(1, 1)));
#else
  QContextMenuEvent event(QContextMenuEvent::Mouse, QPoint(1, 1), results->mapToGlobal(QPoint(1, 1)));
#endif
  QCoreApplication::sendEvent(results, &event);

  QStringList texts;
  const QList<QAction*> actions = view.findChildren<QAction*>();
  for (const QAction *action : actions) {
    if (action->text().startsWith(u"Configure "_s)) texts << action->text();
  }
  // The favorites, the settings menu of the search, and the context menu of the search results.
  EXPECT_EQ(QStringList() << u"Configure Tidal..."_s << u"Configure Tidal..."_s << u"Configure Tidal..."_s, texts);

  const QList<QMenu*> menus = view.search_view()->findChildren<QMenu*>();
  for (QMenu *menu : menus) menu->close();

  Settings().remove(QLatin1String(kSettingsGroup));

}

}  // namespace
