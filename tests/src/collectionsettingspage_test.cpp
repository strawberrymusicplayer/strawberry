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

#include <memory>

#include "gtest_include.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QListView>
#include <QPushButton>
#include <QSpinBox>
#include <QString>
#include <QStringList>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/memorydatabase.h"
#include "core/musicstorage.h"
#include "settings/settings.h"
#include "collection/collectionmanager.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmodel.h"
#include "collection/collectiondirectorymodel.h"
#include "constants/collectionsettings.h"
#include "settings/collectionsettingsdirectorymodel.h"
#include "settings/collectionsettingspage.h"

using std::make_shared;
using std::make_unique;
using namespace Qt::Literals::StringLiterals;
using namespace CollectionSettings;

namespace {

class CollectionSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings().remove(QLatin1String(kSettingsGroup));
    database_ = make_shared<MemoryDatabase>(nullptr);
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    model_ = make_unique<CollectionModel>(backend_, nullptr);
    directory_model_ = make_unique<CollectionDirectoryModel>(backend_);
    page_ = make_unique<CollectionSettingsPage>(nullptr, nullptr, backend_, &*model_, &*directory_model_);
  }

  void TearDown() override {
    page_.reset();
    Settings().remove(QLatin1String(kSettingsGroup));
  }

  static void SaveCacheSizes(const int cache_size, const CacheSizeUnit cache_size_unit, const int disk_cache_size, const CacheSizeUnit disk_cache_size_unit) {
    Settings s;
    s.beginGroup(QLatin1String(kSettingsGroup));
    s.setValue(QLatin1String(kSettingsCacheSize), cache_size);
    s.setValue(QLatin1String(kSettingsCacheSizeUnit), static_cast<int>(cache_size_unit));
    s.setValue(QLatin1String(kSettingsDiskCacheSize), disk_cache_size);
    s.setValue(QLatin1String(kSettingsDiskCacheSizeUnit), static_cast<int>(disk_cache_size_unit));
    s.endGroup();
  }

  QSpinBox *SpinBox(const QString &name) const { return page_->findChild<QSpinBox*>(name); }
  QComboBox *ComboBox(const QString &name) const { return page_->findChild<QComboBox*>(name); }

  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> backend_;
  std::unique_ptr<CollectionModel> model_;
  std::unique_ptr<CollectionDirectoryModel> directory_model_;
  std::unique_ptr<CollectionSettingsPage> page_;
};

// Regression test: the size was set before the unit, so when the unit shown was still GB from a cancelled change, the size in MB was limited to the maximum for GB.
TEST_F(CollectionSettingsPageTest, LoadingAfterCancelledUnitChangeKeepsDiskCacheSize) {

  SaveCacheSizes(160, CacheSizeUnit::MB, 360, CacheSizeUnit::MB);
  page_->Load();

  QSpinBox *spinbox_disk_cache_size = SpinBox(u"spinbox_disk_cache_size"_s);
  QComboBox *combobox_disk_cache_size = ComboBox(u"combobox_disk_cache_size"_s);
  ASSERT_NE(nullptr, spinbox_disk_cache_size);
  ASSERT_NE(nullptr, combobox_disk_cache_size);
  ASSERT_EQ(360, spinbox_disk_cache_size->value());

  // Changed to GB, then cancelled, which loads the settings again.
  combobox_disk_cache_size->setCurrentIndex(combobox_disk_cache_size->findData(static_cast<int>(CacheSizeUnit::GB)));
  page_->Load();

  EXPECT_EQ(static_cast<int>(CacheSizeUnit::MB), combobox_disk_cache_size->currentData().toInt());
  EXPECT_EQ(360, spinbox_disk_cache_size->value());

}

// Regression test: the maximum was only set when the unit changed, so with KB, which is the first unit, the size was limited to the maximum set in the user interface.
TEST_F(CollectionSettingsPageTest, LoadingLargeSizeInKBKeepsSize) {

  SaveCacheSizes(2000000, CacheSizeUnit::KB, 3000000, CacheSizeUnit::KB);
  page_->Load();

  QSpinBox *spinbox_cache_size = SpinBox(u"spinbox_cache_size"_s);
  QSpinBox *spinbox_disk_cache_size = SpinBox(u"spinbox_disk_cache_size"_s);
  ASSERT_NE(nullptr, spinbox_cache_size);
  ASSERT_NE(nullptr, spinbox_disk_cache_size);
  EXPECT_EQ(2000000, spinbox_cache_size->value());
  EXPECT_EQ(3000000, spinbox_disk_cache_size->value());

}

// Regression test: the size of the pixmap cache could be set to 0, then the album covers in the collection were loaded over and over, and never shown.
TEST_F(CollectionSettingsPageTest, CacheSizeHasMinimum) {

  QSpinBox *spinbox_cache_size = SpinBox(u"spinbox_cache_size"_s);
  QComboBox *combobox_cache_size = ComboBox(u"combobox_cache_size"_s);
  ASSERT_NE(nullptr, spinbox_cache_size);
  ASSERT_NE(nullptr, combobox_cache_size);

  SaveCacheSizes(0, CacheSizeUnit::MB, 360, CacheSizeUnit::MB);
  page_->Load();
  EXPECT_EQ(10, spinbox_cache_size->value());

  combobox_cache_size->setCurrentIndex(combobox_cache_size->findData(static_cast<int>(CacheSizeUnit::KB)));
  EXPECT_EQ(10240, spinbox_cache_size->value());

  SaveCacheSizes(0, CacheSizeUnit::KB, 360, CacheSizeUnit::MB);
  page_->Load();
  EXPECT_EQ(10240, spinbox_cache_size->value());

}

// Regression test: the size was limited to the range of the other unit when the unit was changed, and stayed changed when the unit was changed back, so 160 MB became 10240 MB for the pixmap cache, and 360 MB became 4 MB for the disk cache.
TEST_F(CollectionSettingsPageTest, ChangingUnitAndBackKeepsSize) {

  SaveCacheSizes(160, CacheSizeUnit::MB, 360, CacheSizeUnit::MB);
  page_->Load();

  QSpinBox *spinbox_cache_size = SpinBox(u"spinbox_cache_size"_s);
  QComboBox *combobox_cache_size = ComboBox(u"combobox_cache_size"_s);
  QSpinBox *spinbox_disk_cache_size = SpinBox(u"spinbox_disk_cache_size"_s);
  QComboBox *combobox_disk_cache_size = ComboBox(u"combobox_disk_cache_size"_s);
  ASSERT_NE(nullptr, spinbox_cache_size);
  ASSERT_NE(nullptr, combobox_cache_size);
  ASSERT_NE(nullptr, spinbox_disk_cache_size);
  ASSERT_NE(nullptr, combobox_disk_cache_size);

  const auto set_units = [combobox_cache_size, combobox_disk_cache_size](const CacheSizeUnit cache_size_unit, const CacheSizeUnit disk_cache_size_unit) {
    combobox_cache_size->setCurrentIndex(combobox_cache_size->findData(static_cast<int>(cache_size_unit)));
    combobox_disk_cache_size->setCurrentIndex(combobox_disk_cache_size->findData(static_cast<int>(disk_cache_size_unit)));
  };

  set_units(CacheSizeUnit::KB, CacheSizeUnit::GB);
  EXPECT_EQ(10240, spinbox_cache_size->value());
  EXPECT_EQ(4, spinbox_disk_cache_size->value());
  set_units(CacheSizeUnit::MB, CacheSizeUnit::MB);
  EXPECT_EQ(160, spinbox_cache_size->value());
  EXPECT_EQ(360, spinbox_disk_cache_size->value());

  // A size entered before or after changing the unit is used.
  spinbox_cache_size->setValue(20000);
  spinbox_disk_cache_size->setValue(2);
  set_units(CacheSizeUnit::KB, CacheSizeUnit::GB);
  EXPECT_EQ(20000, spinbox_cache_size->value());
  EXPECT_EQ(2, spinbox_disk_cache_size->value());
  spinbox_cache_size->setValue(30000);
  spinbox_disk_cache_size->setValue(3);
  set_units(CacheSizeUnit::MB, CacheSizeUnit::MB);
  EXPECT_EQ(30000, spinbox_cache_size->value());
  EXPECT_EQ(3, spinbox_disk_cache_size->value());

}

// The size from before the unit was changed is not used after the limited size was applied, or the settings were loaded again.
TEST_F(CollectionSettingsPageTest, PreviousSizeIsNotKeptAfterSaving) {

  SaveCacheSizes(160, CacheSizeUnit::MB, 360, CacheSizeUnit::MB);
  page_->Load();

  QSpinBox *spinbox_disk_cache_size = SpinBox(u"spinbox_disk_cache_size"_s);
  QComboBox *combobox_disk_cache_size = ComboBox(u"combobox_disk_cache_size"_s);
  ASSERT_NE(nullptr, spinbox_disk_cache_size);
  ASSERT_NE(nullptr, combobox_disk_cache_size);
  const int index_mb = combobox_disk_cache_size->findData(static_cast<int>(CacheSizeUnit::MB));
  const int index_gb = combobox_disk_cache_size->findData(static_cast<int>(CacheSizeUnit::GB));

  combobox_disk_cache_size->setCurrentIndex(index_gb);
  page_->Apply();
  combobox_disk_cache_size->setCurrentIndex(index_mb);
  EXPECT_EQ(4, spinbox_disk_cache_size->value());

  SaveCacheSizes(160, CacheSizeUnit::MB, 360, CacheSizeUnit::MB);
  page_->Load();
  combobox_disk_cache_size->setCurrentIndex(index_gb);
  SaveCacheSizes(160, CacheSizeUnit::MB, 4, CacheSizeUnit::GB);
  page_->Load();
  combobox_disk_cache_size->setCurrentIndex(index_mb);
  EXPECT_EQ(4, spinbox_disk_cache_size->value());

}

// Regression test: the button for removing a folder was enabled before a folder was selected.
TEST_F(CollectionSettingsPageTest, RemoveFolderIsOnlyEnabledWithSelectedFolder) {

  backend_->AddDirectory(u"/tmp/a"_s);
  page_->Load();

  QListView *list = page_->findChild<QListView*>(u"list"_s);
  QPushButton *button_remove_directory = page_->findChild<QPushButton*>(u"remove_directory"_s);
  ASSERT_NE(nullptr, list);
  ASSERT_NE(nullptr, button_remove_directory);
  ASSERT_EQ(1, list->model()->rowCount());
  EXPECT_FALSE(button_remove_directory->isEnabled());

  list->setCurrentIndex(list->model()->index(0, 0));
  EXPECT_TRUE(button_remove_directory->isEnabled());

  // No folder is selected after the settings are loaded again.
  page_->Load();
  EXPECT_FALSE(button_remove_directory->isEnabled());

  list->setCurrentIndex(list->model()->index(0, 0));
  button_remove_directory->click();
  EXPECT_EQ(0, list->model()->rowCount());
  EXPECT_FALSE(button_remove_directory->isEnabled());

}

// Regression test: the row of a removed directory was removed before its storage, so the views which read the storage when the row was removed, like an open organize dialog, got the storage of another directory.
TEST_F(CollectionSettingsPageTest, RemovedDirectoryRowMatchesStorage) {

  backend_->AddDirectory(u"/tmp/a"_s);
  backend_->AddDirectory(u"/tmp/b"_s);
  ASSERT_EQ(2, directory_model_->rowCount());

  QStringList storage_paths;
  QObject::connect(&*directory_model_, &QAbstractItemModel::rowsRemoved, &*directory_model_, [this, &storage_paths]() {
    for (int row = 0; row < directory_model_->rowCount(); ++row) {
      const SharedPtr<MusicStorage> storage = directory_model_->index(row, 0).data(MusicStorage::Role_Storage).value<SharedPtr<MusicStorage>>();
      storage_paths << (storage ? storage->LocalPath() : QString());
    }
  });

  const CollectionDirectoryList directories = backend_->GetAllDirectories();
  for (const CollectionDirectory &directory : directories) {
    if (directory.path == u"/tmp/a"_s) backend_->RemoveDirectory(directory);
  }

  ASSERT_EQ(1, directory_model_->rowCount());
  EXPECT_EQ(QStringList() << u"/tmp/b"_s, storage_paths);

}

// Regression test: only the row of a directory added before the dialog was cancelled was removed, so it was added to the collection the next time the settings were saved.
TEST_F(CollectionSettingsPageTest, CancelledDirectoryIsNotAddedLater) {

  backend_->AddDirectory(u"/tmp/a"_s);
  page_->Load();

  QListView *list = page_->findChild<QListView*>(u"list"_s);
  ASSERT_NE(nullptr, list);
  CollectionSettingsDirectoryModel *settings_directory_model = qobject_cast<CollectionSettingsDirectoryModel*>(list->model());
  ASSERT_NE(nullptr, settings_directory_model);

  settings_directory_model->AddDirectory(u"/tmp/b"_s);
  page_->Reject();
  page_->Load();
  EXPECT_EQ(1, settings_directory_model->rowCount());
  EXPECT_EQ(QStringList() << u"/tmp/a"_s, settings_directory_model->paths());

  QCheckBox *startup_scan = page_->findChild<QCheckBox*>(u"startup_scan"_s);
  ASSERT_NE(nullptr, startup_scan);
  startup_scan->toggle();
  page_->Accept();
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList() << u"/tmp/a"_s, directory_model_->paths());

}

// A directory added and applied is added to the collection, and a directory removed before the dialog was cancelled is kept.
TEST_F(CollectionSettingsPageTest, AddedDirectoryIsSavedAndCancelledRemovalIsNot) {

  backend_->AddDirectory(u"/tmp/a"_s);
  page_->Load();

  QListView *list = page_->findChild<QListView*>(u"list"_s);
  ASSERT_NE(nullptr, list);
  CollectionSettingsDirectoryModel *settings_directory_model = qobject_cast<CollectionSettingsDirectoryModel*>(list->model());
  ASSERT_NE(nullptr, settings_directory_model);

  settings_directory_model->AddDirectory(u"/tmp/b"_s);
  page_->set_changed();
  page_->Accept();
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList() << u"/tmp/a"_s << u"/tmp/b"_s, directory_model_->paths());

  page_->Load();
  settings_directory_model->RemoveDirectory(settings_directory_model->index(0, 0));
  page_->Reject();
  page_->Load();
  page_->set_changed();
  page_->Accept();
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList() << u"/tmp/a"_s << u"/tmp/b"_s, directory_model_->paths());

}

// Regression test: a directory added twice had two rows, removing one of them removed the directory and its songs from the collection, while the other row was still shown.
TEST_F(CollectionSettingsPageTest, DirectoryIsOnlyListedOnce) {

  backend_->AddDirectory(u"/tmp/a"_s);
  backend_->AddDirectory(u"/tmp/b"_s);
  page_->Load();

  QListView *list = page_->findChild<QListView*>(u"list"_s);
  ASSERT_NE(nullptr, list);
  CollectionSettingsDirectoryModel *settings_directory_model = qobject_cast<CollectionSettingsDirectoryModel*>(list->model());
  ASSERT_NE(nullptr, settings_directory_model);

  settings_directory_model->AddDirectory(u"/tmp/a"_s);
  EXPECT_EQ(2, settings_directory_model->rowCount());
  EXPECT_EQ(QStringList() << u"/tmp/a"_s << u"/tmp/b"_s, settings_directory_model->paths());

  // The directories shown are the directories in the collection after saving.
  settings_directory_model->RemoveDirectory(settings_directory_model->index(settings_directory_model->rowCount() - 1, 0));
  QStringList paths_shown;
  for (int row = 0; row < settings_directory_model->rowCount(); ++row) {
    paths_shown << settings_directory_model->index(row, 0).data().toString();
  }
  page_->set_changed();
  page_->Accept();
  QCoreApplication::processEvents();
  EXPECT_EQ(paths_shown, directory_model_->paths());

  // A removed directory can be added again.
  settings_directory_model->AddDirectory(u"/tmp/b"_s);
  EXPECT_EQ(2, settings_directory_model->rowCount());

}

#ifdef HAVE_SONGTRACKING
// Regression test: turning on song tracking also turns on marking songs unavailable, which stayed on when song tracking was turned off again, also after the settings were saved.
TEST_F(CollectionSettingsPageTest, MarkSongsUnavailableIsRestoredAfterSongTracking) {

  QCheckBox *song_tracking = page_->findChild<QCheckBox*>(u"song_tracking"_s);
  QCheckBox *mark_songs_unavailable = page_->findChild<QCheckBox*>(u"mark_songs_unavailable"_s);
  ASSERT_NE(nullptr, song_tracking);
  ASSERT_NE(nullptr, mark_songs_unavailable);

  for (const bool checked : { false, true }) {
    page_->Load();
    song_tracking->setChecked(false);
    mark_songs_unavailable->setChecked(checked);

    song_tracking->setChecked(true);
    EXPECT_TRUE(mark_songs_unavailable->isChecked());
    EXPECT_FALSE(mark_songs_unavailable->isEnabled());
    song_tracking->setChecked(false);
    EXPECT_EQ(checked, mark_songs_unavailable->isChecked());
    EXPECT_TRUE(mark_songs_unavailable->isEnabled());

    // Saved with song tracking on, and turned off after the settings are loaded again.
    song_tracking->setChecked(true);
    page_->Accept();
    page_->Load();
    EXPECT_TRUE(song_tracking->isChecked());
    EXPECT_TRUE(mark_songs_unavailable->isChecked());
    EXPECT_FALSE(mark_songs_unavailable->isEnabled());
    song_tracking->setChecked(false);
    EXPECT_EQ(checked, mark_songs_unavailable->isChecked());

    // Turning it off is cancelled.
    page_->Reject();
    page_->Load();
    EXPECT_TRUE(mark_songs_unavailable->isChecked());
    EXPECT_FALSE(mark_songs_unavailable->isEnabled());
  }

}
#endif  // HAVE_SONGTRACKING

}  // namespace
