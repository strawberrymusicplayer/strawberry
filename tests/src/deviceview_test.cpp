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

#include "gtest_include.h"

#include <QAbstractItemView>
#include <QCoreApplication>
#include <QFont>
#include <QFontInfo>
#include <QImage>
#include <QItemSelectionModel>
#include <QMimeData>
#include <QModelIndex>
#include <QPainter>
#include <QRect>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QString>
#include <QStringList>
#include <QStyleOptionViewItem>
#include <QTest>
#include <QTranslator>
#include <QTreeView>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "includes/scoped_ptr.h"
#include "core/memorydatabase.h"
#include "models/mergedproxymodel.h"
#include "core/musicstorage.h"
#include "core/song.h"
#include "core/songmimedata.h"
#include "models/treesortfilterproxymodel.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "collection/collectionmodel.h"
#include "device/devicemanager.h"
#include "device/deviceview.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

class TestStorage : public MusicStorage {
 public:
  Song::Source source() const override { return Song::Source::Device; }
  bool CopyToStorage(const CopyJob &job, QString &error_text) override {
    Q_UNUSED(job)
    Q_UNUSED(error_text)
    return true;
  }
  bool DeleteFromStorage(const DeleteJob &job) override {
    Q_UNUSED(job)
    return true;
  }
};

// Saves the texts which the device delegate translates, with the count.
class RecordingTranslator : public QTranslator {
 public:
  bool isEmpty() const override { return false; }
  QString translate(const char *context, const char *source_text, const char *disambiguation, int n) const override {
    Q_UNUSED(disambiguation)
    if (QLatin1String(context) == "DeviceItemDelegate"_L1) texts << QLatin1String(source_text) + u' ' + QString::number(n);
    return QString();
  }

  mutable QStringList texts;
};

Song MakeSong(const QString &title) {
  Song song;
  song.Init(title, u"Artist"_s, u"Album"_s, 123);
  return song;
}

// Regression test: the songs selected from more than one device were all deleted from the device of the first selected song.
TEST(DeviceViewTest, SongsAreGroupedByTheirStorage) {

  const SharedPtr<MusicStorage> storage1 = make_shared<TestStorage>();
  const SharedPtr<MusicStorage> storage2 = make_shared<TestStorage>();

  DeviceView::StorageSongsList list;
  DeviceView::AddStorageSongs(list, storage1, SongList() << MakeSong(u"First"_s));
  DeviceView::AddStorageSongs(list, storage2, SongList() << MakeSong(u"Second"_s));
  DeviceView::AddStorageSongs(list, storage1, SongList() << MakeSong(u"Third"_s));

  ASSERT_EQ(2, list.count());
  EXPECT_EQ(storage1, list[0].storage);
  ASSERT_EQ(2, list[0].songs.count());
  EXPECT_EQ(u"First"_s, list[0].songs[0].title());
  EXPECT_EQ(u"Third"_s, list[0].songs[1].title());
  EXPECT_EQ(storage2, list[1].storage);
  ASSERT_EQ(1, list[1].songs.count());
  EXPECT_EQ(u"Second"_s, list[1].songs[0].title());

}

// Regression test: the selected songs were in the order they were selected, and a song was included again for each selected container above it.
TEST(DeviceViewTest, SelectedSongsAreInTreeOrderAndIncludedOnce) {

  const SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(nullptr);
  const SharedPtr<CollectionBackend> backend = make_shared<CollectionBackend>();
  backend->Init(database, nullptr, Song::Source::Device, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  CollectionModel collection_model(backend, nullptr);
  backend->AddDirectory(u"/tmp"_s);
  SongList songs;
  const QStringList artists = QStringList() << u"Ac"_s << u"Aa"_s << u"Ab"_s;
  for (const QString &artist : artists) {
    for (int i = 2; i > 0; --i) {
      Song song(Song::Source::Device);
      song.Init(artist + QString::number(i), artist, u"Album %1"_s.arg(i), 123);
      song.set_url(QUrl::fromLocalFile(u"/tmp/"_s + song.title()));
      song.set_directory_id(1);
      song.set_mtime(1);
      song.set_ctime(1);
      song.set_filesize(1);
      songs << song;
    }
  }
  backend->AddOrUpdateSongs(songs);
  ASSERT_TRUE(QTest::qWaitFor([&collection_model]() { return collection_model.song_nodes().count() == 6; }, 10000));

  TreeSortFilterProxyModel sort_model;
  sort_model.setSourceModel(&collection_model);
  sort_model.setSortRole(CollectionModel::Role_SortText);
  sort_model.setSortLocaleAware(true);
  sort_model.sort(0);

  QStandardItemModel device_model;
  device_model.appendRow(new QStandardItem(u"Device"_s));
  MergedProxyModel merged_model;
  merged_model.setSourceModel(&device_model);
  merged_model.AddSubModel(device_model.index(0, 0), &sort_model);

  QTreeView view;
  view.setSelectionMode(QAbstractItemView::ExtendedSelection);
  view.setModel(&merged_model);
  const QModelIndex device_index = merged_model.index(0, 0, QModelIndex());
  view.expand(device_index);

  const auto artist_index = [&merged_model, &device_index](const QString &artist) {
    for (int row = 0; row < merged_model.rowCount(device_index); ++row) {
      const QModelIndex idx = merged_model.index(row, 0, device_index);
      if (idx.data().toString() == artist) return idx;
    }
    return QModelIndex();
  };
  const auto titles = [](const SongList &song_list) {
    QStringList song_titles;
    for (const Song &song : song_list) song_titles << song.title();
    return song_titles;
  };
  const auto selected_titles = [&view, &merged_model, &device_model, &titles]() {
    const DeviceView::DeviceSongsList device_songs_list = DeviceView::GetDeviceSongs(&merged_model, view.selectionModel()->selectedRows());
    if (device_songs_list.count() != 1) return QStringList();
    EXPECT_EQ(device_model.index(0, 0), device_songs_list.first().device_index);
    return titles(device_songs_list.first().songs);
  };
  const auto mime_data_titles = [&view, &merged_model, &titles]() {
    const ScopedPtr<QMimeData> mimedata(merged_model.mimeData(view.selectionModel()->selectedIndexes()));
    const SongMimeData *song_mimedata = qobject_cast<const SongMimeData*>(&*mimedata);
    return song_mimedata ? titles(song_mimedata->songs) : QStringList();
  };

  // An album and other artists, selected from the last to the first.
  const QModelIndex expanded_artist = artist_index(u"Ab"_s);
  ASSERT_TRUE(expanded_artist.isValid());
  view.expand(expanded_artist);
  ASSERT_EQ(2, merged_model.rowCount(expanded_artist));
  view.selectionModel()->select(artist_index(u"Ac"_s), QItemSelectionModel::Select);
  view.selectionModel()->select(merged_model.index(1, 0, expanded_artist), QItemSelectionModel::Select);
  view.selectionModel()->select(artist_index(u"Aa"_s), QItemSelectionModel::Select);
  const QStringList some_titles = QStringList() << u"Aa1"_s << u"Aa2"_s << u"Ab2"_s << u"Ac1"_s << u"Ac2"_s;
  EXPECT_EQ(some_titles, selected_titles());
  EXPECT_EQ(some_titles, mime_data_titles());

  view.selectionModel()->select(expanded_artist, QItemSelectionModel::Select);
  const QStringList all_titles = QStringList() << u"Aa1"_s << u"Aa2"_s << u"Ab1"_s << u"Ab2"_s << u"Ac1"_s << u"Ac2"_s;
  EXPECT_EQ(all_titles, selected_titles());
  EXPECT_EQ(all_titles, mime_data_titles());

}

TEST(DeviceViewTest, SongsWithoutStorageAreIgnored) {

  DeviceView::StorageSongsList list;
  DeviceView::AddStorageSongs(list, SharedPtr<MusicStorage>(), SongList() << MakeSong(u"First"_s));

  EXPECT_TRUE(list.isEmpty());

}

// Regression test: the plural was made by adding an "s" to the translation.
TEST(DeviceViewTest, SongCountIsTranslatedWithPluralForm) {

  QStandardItemModel model;
  QStandardItem *item = new QStandardItem(u"Device"_s);
  item->setData(static_cast<int>(DeviceManager::State::Connected), DeviceManager::Role_State);
  item->setData(5, DeviceManager::Role_SongCount);
  model.appendRow(item);

  QTreeView view;
  DeviceItemDelegate delegate(nullptr);
  QStyleOptionViewItem option;
  option.initFrom(&view);
  option.widget = &view;
  option.rect = QRect(0, 0, 200, 50);
  QImage image(200, 50, QImage::Format_ARGB32_Premultiplied);
  image.fill(Qt::white);

  RecordingTranslator translator;
  QCoreApplication::installTranslator(&translator);
  {
    QPainter painter(&image);
    delegate.paint(&painter, option, model.index(0, 0));
  }
  QCoreApplication::removeTranslator(&translator);

  EXPECT_EQ(QStringList() << u"%n song(s) 5"_s, translator.texts);

}

// Regression test: the status line had the same size as the name when the size of the font was set in pixels, like from a stylesheet.
TEST(DeviceViewTest, StatusFontIsSmallerThanNameFont) {

  QFont point_font;
  point_font.setPointSizeF(10.0);
  QFont pixel_font;
  pixel_font.setPixelSize(20);

  for (const QFont &font : {point_font, pixel_font}) {
    const QFont status_font = DeviceItemDelegate::StatusFont(font);
    EXPECT_GT(status_font.pointSizeF(), 0.0);
    // The size of the font which is used is unknown when there are no fonts, like on Windows in CI.
    if (QFontInfo(font).pixelSize() > 0) {
      EXPECT_LT(QFontInfo(status_font).pixelSize(), QFontInfo(font).pixelSize());
    }
  }

  EXPECT_LT(DeviceItemDelegate::StatusFont(point_font).pointSizeF(), point_font.pointSizeF());

  // The size is always valid.
  QFont small_font;
  small_font.setPointSizeF(1.0);
  EXPECT_GT(DeviceItemDelegate::StatusFont(small_font).pointSizeF(), 0.0);

}

}  // namespace
