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

#include <functional>
#include <iterator>
#include <optional>
#include <utility>

#include <QtGlobal>
#include <QCoreApplication>
#include <QMetaObject>
#include <QList>
#include <QWidget>
#include <QDialog>
#include <QtConcurrentRun>
#include <QFuture>
#include <QFutureWatcher>
#include <QByteArray>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QCheckBox>
#include <QComboBox>
#include <QGroupBox>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollBar>
#include <QListWidget>
#include <QListWidgetItem>
#include <QTableWidgetItem>
#include <QStackedWidget>
#include <QTableWidget>

#include "includes/shared_ptr.h"
#include "core/iconloader.h"
#include "core/musicstorage.h"
#include "widgets/freespacebar.h"
#include "connecteddevice.h"
#include "devicelister.h"
#include "devicemanager.h"
#include "deviceproperties.h"
#include "transcoder/transcoder.h"
#include "ui_deviceproperties.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// The supported formats, or nothing when they could not be loaded.
using SupportedFormatsResult = std::optional<QList<Song::FileType>>;

// The sizes album covers can be scaled down to.
constexpr int kAlbumCoverMaxSizes[] = { 300, 500, 600, 800, 1000, 1200, 1500 };

// The icons which can be chosen for a device.
constexpr QLatin1String kIconNames[] = { "device"_L1, "device-usb-drive"_L1, "device-usb-flash"_L1, "media-optical"_L1, "device-ipod"_L1, "device-ipod-nano"_L1, "device-phone"_L1 };

}  // namespace

DeviceProperties::DeviceProperties(QWidget *parent)
    : QDialog(parent),
      ui_(new Ui_DeviceProperties),
      device_manager_(nullptr),
      updating_formats_(false) {

  ui_->setupUi(this);

  QObject::connect(ui_->open_device, &QPushButton::clicked, this, &DeviceProperties::OpenDevice);
  QObject::connect(ui_->albumcover_copy, &QCheckBox::toggled, this, &DeviceProperties::AlbumCoverCopyToggled);

  ui_->albumcover_type->addItem(tr("Preserve as is"), static_cast<int>(MusicStorage::AlbumCoverType::PreserveAsIs));
  ui_->albumcover_type->addItem(tr("Embedded"), static_cast<int>(MusicStorage::AlbumCoverType::Embedded));
  ui_->albumcover_type->addItem(tr("File in album directory"), static_cast<int>(MusicStorage::AlbumCoverType::AlbumDirectory));

  ui_->albumcover_max_size->addItem(tr("Preserve as is"), 0);
  for (const int max_size : kAlbumCoverMaxSizes) {
    ui_->albumcover_max_size->addItem(u"%1x%1"_s.arg(max_size), max_size);
  }

  // Maximum height of the icon widget
  ui_->icon->setMaximumHeight(ui_->icon->iconSize().height() + ui_->icon->horizontalScrollBar()->sizeHint().height() + ui_->icon->spacing() * 2 + 5);

}

DeviceProperties::~DeviceProperties() { delete ui_; }

void DeviceProperties::Init(const SharedPtr<DeviceManager> device_manager) {

  device_manager_ = device_manager;
  QObject::connect(&*device_manager_, &DeviceManager::dataChanged, this, &DeviceProperties::ModelChanged);
  QObject::connect(&*device_manager_, &DeviceManager::rowsInserted, this, &DeviceProperties::ModelChanged);
  QObject::connect(&*device_manager_, &DeviceManager::rowsRemoved, this, &DeviceProperties::ModelChanged);

}

void DeviceProperties::ShowDevice(const QModelIndex &idx) {

  if (ui_->icon->count() == 0) {
    // Only load the icons the first time the dialog is shown
    for (const QLatin1String icon_name : kIconNames) {
      AddIcon(icon_name);
    }

    // Load the transcode formats the first time the dialog is shown
    const QList<TranscoderPreset> presets = Transcoder::GetAllPresets();
    for (const TranscoderPreset &preset : presets) {
      ui_->transcode_format->addItem(preset.name_, QVariant::fromValue(preset.filetype_));
    }
    ui_->transcode_format->model()->sort(0);
  }

  index_ = idx;

  // Basic information
  ui_->name->setText(index_.data(DeviceManager::Role_FriendlyName).toString());

  // The formats are loaded for this device, also when they are being loaded for the device shown before.
  formats_device_.clear();

  LoadIcon();
  UpdateHardwareInfo();
  LoadTranscodeMode();
  LoadAlbumCoverOptions();
  UpdateFormats();

  show();

}

void DeviceProperties::AddHardwareInfo(const int row, const QString &key, const QString &value) {
  ui_->hardware_info->setItem(row, 0, new QTableWidgetItem(key));
  ui_->hardware_info->setItem(row, 1, new QTableWidgetItem(value));
}

void DeviceProperties::ModelChanged() {

  if (!isVisible()) return;

  if (!index_.isValid()) {
    reject();  // Device went away
  }
  else {
    UpdateHardwareInfo();
    UpdateFormats();
  }

}

void DeviceProperties::UpdateHardwareInfo() {

  // Hardware information
  QString id = index_.data(DeviceManager::Role_UniqueId).toString();
  if (DeviceLister *lister = device_manager_->GetLister(index_)) {
    QVariantMap info = lister->DeviceHardwareInfo(id);

    // Remove empty items
    QStringList keys = info.keys();
    for (const QString &key : std::as_const(keys)) {
      const QVariant v = info.value(key);
      if (v.isNull() || v.toString().isEmpty())
        info.remove(key);
    }

    ui_->hardware_info_stack->setCurrentWidget(ui_->hardware_info_page);
    ui_->hardware_info->clear();
    ui_->hardware_info->setRowCount(2 + static_cast<int>(info.count()));

    int row = 0;
    AddHardwareInfo(row++, tr("Model"), lister->DeviceModel(id));
    AddHardwareInfo(row++, tr("Manufacturer"), lister->DeviceManufacturer(id));
    keys = info.keys();
    for (const QString &key : std::as_const(keys)) {
      AddHardwareInfo(row++, QCoreApplication::translate(lister->metaObject()->className(), key.toUtf8().constData()), info.value(key).toString());
    }

    ui_->hardware_info->sortItems(0);
  }
  else {
    ui_->hardware_info_stack->setCurrentWidget(ui_->hardware_info_not_connected_page);
  }

  // Size
  quint64 total = index_.data(DeviceManager::Role_Capacity).toULongLong();

  QVariant free_var = index_.data(DeviceManager::Role_FreeSpace);
  if (free_var.isValid()) {
    quint64 free = free_var.toULongLong();

    ui_->free_space_bar->set_total_bytes(total);
    ui_->free_space_bar->set_free_bytes(free);
    ui_->free_space_bar->show();
  }
  else {
    ui_->free_space_bar->hide();
  }

}

void DeviceProperties::AddIcon(const QString &icon_name) {

  QListWidgetItem *item = new QListWidgetItem(IconLoader::Load(icon_name), QString(), ui_->icon);
  item->setData(Qt::UserRole, icon_name);

}

// An icon which is not in the list, for example from the system theme, is added for this device, so it's not changed when the properties are saved.
void DeviceProperties::LoadIcon() {

  // Remove the icon which was added for the device shown before.
  while (ui_->icon->count() > static_cast<int>(std::size(kIconNames))) {
    delete ui_->icon->takeItem(ui_->icon->count() - 1);
  }

  const QString icon_name = index_.data(DeviceManager::Role_IconName).toString();
  for (int i = 0; i < ui_->icon->count(); ++i) {
    if (ui_->icon->item(i)->data(Qt::UserRole).toString() == icon_name) {
      ui_->icon->setCurrentRow(i);
      return;
    }
  }

  AddIcon(icon_name);
  ui_->icon->setCurrentRow(ui_->icon->count() - 1);

}

void DeviceProperties::LoadTranscodeMode() {

  MusicStorage::TranscodeMode mode = static_cast<MusicStorage::TranscodeMode>(index_.data(DeviceManager::Role_TranscodeMode).toInt());
  switch (mode) {
    case MusicStorage::TranscodeMode::Transcode_Always:
      ui_->transcode_all->setChecked(true);
      break;

    case MusicStorage::TranscodeMode::Transcode_Never:
      ui_->transcode_off->setChecked(true);
      break;

    case MusicStorage::TranscodeMode::Transcode_Unsupported:
    default:
      ui_->transcode_unsupported->setChecked(true);
      break;
  }

}

void DeviceProperties::LoadAlbumCoverOptions() {

  ui_->albumcover_copy->setChecked(index_.data(DeviceManager::Role_AlbumCoverCopy).toBool());

  const int type_index = ui_->albumcover_type->findData(index_.data(DeviceManager::Role_AlbumCoverType).toInt());
  ui_->albumcover_type->setCurrentIndex(type_index == -1 ? 0 : type_index);

  // A size which is not in the list, for example from a later version, is added, so it's not changed when the properties are saved.
  const int max_size = index_.data(DeviceManager::Role_AlbumCoverMaxSize).toInt();
  int max_size_index = ui_->albumcover_max_size->findData(max_size);
  if (max_size_index == -1 && max_size > 0) {
    ui_->albumcover_max_size->addItem(u"%1x%1"_s.arg(max_size), max_size);
    max_size_index = ui_->albumcover_max_size->count() - 1;
  }
  ui_->albumcover_max_size->setCurrentIndex(max_size_index == -1 ? 0 : max_size_index);

  AlbumCoverCopyToggled(ui_->albumcover_copy->isChecked());

}

void DeviceProperties::AlbumCoverCopyToggled(const bool checked) {

  ui_->albumcover_type->setEnabled(checked);
  ui_->albumcover_max_size->setEnabled(checked);

}

void DeviceProperties::UpdateFormats() {

  DeviceLister *lister = device_manager_->GetLister(index_);
  SharedPtr<ConnectedDevice> device = device_manager_->GetConnectedDevice(index_);

  // If there's no lister then the device is physically disconnected
  if (!lister) {
    formats_device_.clear();
    ui_->formats_stack->setCurrentWidget(ui_->formats_page_not_connected);
    ui_->open_device->setEnabled(false);
    return;
  }

  // If there's a lister but no device then the user just needs to open the
  // device.  This will cause a rescan so we don't do it automatically.
  if (!device) {
    formats_device_.clear();
    ui_->formats_stack->setCurrentWidget(ui_->formats_page_not_connected);
    ui_->open_device->setEnabled(true);
    return;
  }

  // The model also changes for the progress of a scan or copy, loading the formats again then would replace the page with the choices the user is making.
  if (!updating_formats_ && formats_device_ != device.get()) {
    formats_device_ = device.get();

    // Get the device's supported formats list.  This takes a long time and it blocks, so do it in the background.
    // The formats are returned instead of written to this dialog, which can be deleted before the formats are loaded.
    QFuture<SupportedFormatsResult> future = QtConcurrent::run([device]() mutable {
      QList<Song::FileType> supported_formats;
      const bool success = device->GetSupportedFiletypes(supported_formats);
      // The reference to the device is released in the thread of the device, it's the last one when the device was closed while the formats were loaded, and the device must not be deleted in this thread-pool thread.
      // It's released when the call runs, not when the call is deleted, before Qt 6.6 this thread can delete the call after it ran.
      ConnectedDevice *device_context = &*device;
      QMetaObject::invokeMethod(device_context, [device = std::move(device)]() mutable { device.reset(); }, Qt::QueuedConnection);
      return success ? SupportedFormatsResult(supported_formats) : SupportedFormatsResult();
    });
    QFutureWatcher<SupportedFormatsResult> *watcher = new QFutureWatcher<SupportedFormatsResult>(this);
    QObject::connect(watcher, &QFutureWatcher<SupportedFormatsResult>::finished, this, &DeviceProperties::UpdateFormatsFinished);
    watcher->setFuture(future);

    ui_->formats_stack->setCurrentWidget(ui_->formats_page_loading);
    updating_formats_ = true;
  }

}

void DeviceProperties::accept() {

  QDialog::accept();

  // Transcode mode
  MusicStorage::TranscodeMode mode = MusicStorage::TranscodeMode::Transcode_Unsupported;
  if (ui_->transcode_all->isChecked())
    mode = MusicStorage::TranscodeMode::Transcode_Always;
  else if (ui_->transcode_off->isChecked())
    mode = MusicStorage::TranscodeMode::Transcode_Never;
  else if (ui_->transcode_unsupported->isChecked())
    mode = MusicStorage::TranscodeMode::Transcode_Unsupported;

  // Transcode format
  // The format can only be chosen when the formats of the device are loaded, otherwise the format is not set for this device, so the saved format is kept.
  Song::FileType format = static_cast<Song::FileType>(index_.data(DeviceManager::Role_TranscodeFormat).toInt());
  if (ui_->formats_stack->currentWidget() == ui_->formats_page) {
    format = static_cast<Song::FileType>(ui_->transcode_format->itemData(ui_->transcode_format->currentIndex()).toInt());
  }

  // By default no icon is selected and thus no current item is selected
  QString icon_name;
  if (ui_->icon->currentItem() != nullptr) {
    icon_name = ui_->icon->currentItem()->data(Qt::UserRole).toString();
  }

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.copy = ui_->albumcover_copy->isChecked();
  albumcover_options.type = static_cast<MusicStorage::AlbumCoverType>(ui_->albumcover_type->currentData().toInt());
  albumcover_options.max_size = ui_->albumcover_max_size->currentData().toInt();

  device_manager_->SetDeviceOptions(index_, ui_->name->text(), icon_name, mode, format, albumcover_options);

}

void DeviceProperties::OpenDevice() { device_manager_->Connect(index_); }

void DeviceProperties::UpdateFormatsFinished() {

  QFutureWatcher<SupportedFormatsResult> *watcher = static_cast<QFutureWatcher<SupportedFormatsResult>*>(sender());
  const SupportedFormatsResult result = watcher->result();
  watcher->deleteLater();

  updating_formats_ = false;

  // The dialog was opened for another device, or the device went away, while the formats were loaded.
  if (!formats_device_) {
    UpdateFormats();
    return;
  }

  supported_formats_ = result.value_or(QList<Song::FileType>());

  // Hide widgets if there are no supported types
  ui_->supported_formats_container->setVisible(!supported_formats_.isEmpty());
  ui_->transcode_unsupported->setEnabled(!supported_formats_.isEmpty());

  if (ui_->transcode_unsupported->isChecked() && supported_formats_.isEmpty()) {
    ui_->transcode_off->setChecked(true);
  }

  // Populate supported types list
  ui_->supported_formats->clear();
  for (Song::FileType type : std::as_const(supported_formats_)) {
    QListWidgetItem *item = new QListWidgetItem(Song::TextForFiletype(type));
    ui_->supported_formats->addItem(item);
  }
  ui_->supported_formats->sortItems();

  // Set the format combobox item
  TranscoderPreset preset = Transcoder::PresetForFileType(static_cast<Song::FileType>(index_.data(DeviceManager::Role_TranscodeFormat).toInt()));
  if (preset.filetype_ == Song::FileType::Unknown) {
    // The user hasn't chosen a format for this device yet,
    // so work our way down a list of some preferred formats, picking the first one that is supported
    preset = Transcoder::PresetForFileType(Transcoder::PickBestFormat(supported_formats_));
  }
  ui_->transcode_format->setCurrentIndex(ui_->transcode_format->findText(preset.name_));

  ui_->formats_stack->setCurrentWidget(ui_->formats_page);

}
