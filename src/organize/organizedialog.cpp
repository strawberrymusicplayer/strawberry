/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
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
#include <functional>
#include <memory>

#include <QtGlobal>
#include <QGuiApplication>
#include <QtConcurrentRun>
#include <QFuture>
#include <QFutureWatcher>
#include <QAbstractItemModel>
#include <QDialog>
#include <QScreen>
#include <QMap>
#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QAction>
#include <QMenu>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGroupBox>
#include <QListWidget>
#include <QPushButton>
#include <QStackedWidget>
#include <QToolButton>
#include <QShowEvent>
#include <QCloseEvent>
#include <QMessageBox>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/iconloader.h"
#include "core/musicstorage.h"
#include "settings/settings.h"
#include "utilities/strutils.h"
#include "utilities/screenutils.h"
#include "widgets/freespacebar.h"
#include "widgets/linetextedit.h"
#include "tagger/taggerclient.h"
#include "collection/collectionbackend.h"
#include "collection/collectiondirectorymodel.h"
#include "organize.h"
#include "organizeformat.h"
#include "organizesyntaxhighlighter.h"
#include "organizedialog.h"
#include "organizeerrordialog.h"
#include "ui_organizedialog.h"
#include "transcoder/transcoder.h"

using std::make_unique;
using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char kSettingsGroup[] = "OrganizeDialog";
constexpr char kDefaultFormat[] = "%albumartist/%album{ (Disc %disc)}/{%track - }{%albumartist - }%album{ (Disc %disc)} - %title.%extension";
constexpr char kGeometry[] = "geometry";
constexpr char kFormat[] = "format";
constexpr char kRemoveProblematic[] = "remove_problematic";
constexpr char kRemoveNonFat[] = "remove_non_fat";
constexpr char kRemoveNonAscii[] = "remove_non_ascii";
constexpr char kAllowAsciiExt[] = "allow_ascii_ext";
constexpr char kReplaceSpaces[] = "replace_spaces";
constexpr char kOverwrite[] = "overwrite";
constexpr char kAlbumCover[] = "albumcover";
constexpr char kEjectAfter[] = "eject_after";
constexpr char kDestination[] = "destination";
}  // namespace

OrganizeDialog::OrganizeDialog(const SharedPtr<TaskManager> task_manager,
                               const SharedPtr<TaggerClient> tagger_client,
                               const SharedPtr<CollectionBackend> collection_backend,
                               QWidget *parentwindow,
                               QWidget *parent)
    : QDialog(parent),
      parentwindow_(parentwindow),
      ui_(new Ui_OrganizeDialog),
      task_manager_(task_manager),
      tagger_client_(tagger_client),
      collection_backend_(collection_backend),
      stop_loading_songs_(false),
      songs_generation_(0),
      loading_songs_(false),
      total_size_(0),
      devices_(false) {

  ui_->setupUi(this);

  setWindowFlags(windowFlags() | Qt::WindowMaximizeButtonHint);

  QPushButton *button_save = ui_->button_box->addButton(u"Save settings"_s, QDialogButtonBox::ApplyRole);
  QObject::connect(button_save, &QPushButton::clicked, this, &OrganizeDialog::SaveSettings);
  button_save->setIcon(IconLoader::Load(u"document-save"_s));
  ui_->button_box->button(QDialogButtonBox::RestoreDefaults)->setIcon(IconLoader::Load(u"edit-undo"_s));
  QObject::connect(ui_->button_box->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, this, &OrganizeDialog::RestoreDefaults);

  ui_->aftercopying->setItemIcon(1, IconLoader::Load(u"edit-delete"_s));

  // Valid tags
  QMap<QString, QString> tags;
  tags[tr("Title")] = u"title"_s;
  tags[tr("Album")] = u"album"_s;
  tags[tr("Artist")] = u"artist"_s;
  tags[tr("Artist's initial")] = u"artistinitial"_s;
  tags[tr("Album artist")] = u"albumartist"_s;
  tags[tr("Composer")] = u"composer"_s;
  tags[tr("Performer")] = u"performer"_s;
  tags[tr("Grouping")] = u"grouping"_s;
  tags[tr("Track")] = u"track"_s;
  tags[tr("Disc")] = u"disc"_s;
  tags[tr("Year")] = u"year"_s;
  tags[tr("Original year")] = u"originalyear"_s;
  tags[tr("Genre")] = u"genre"_s;
  tags[tr("Comment")] = u"comment"_s;
  tags[tr("Length")] = u"length"_s;
  tags[tr("Bitrate", "Refers to bitrate in file organize dialog.")] = u"bitrate"_s;
  tags[tr("Sample rate")] = u"samplerate"_s;
  tags[tr("Bit depth")] = u"bitdepth"_s;
  tags[tr("File extension")] = u"extension"_s;

  // Naming scheme input field
  new OrganizeSyntaxHighlighter(ui_->naming);

  QObject::connect(ui_->destination, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &OrganizeDialog::UpdatePreviews);
  QObject::connect(ui_->naming, &LineTextEdit::textChanged, this, &OrganizeDialog::UpdatePreviews);
  QObject::connect(ui_->remove_problematic, &QCheckBox::toggled, this, &OrganizeDialog::UpdatePreviews);
  QObject::connect(ui_->remove_non_fat, &QCheckBox::toggled, this, &OrganizeDialog::UpdatePreviews);
  QObject::connect(ui_->remove_non_ascii, &QCheckBox::toggled, this, &OrganizeDialog::UpdatePreviews);
  QObject::connect(ui_->allow_ascii_ext, &QCheckBox::toggled, this, &OrganizeDialog::UpdatePreviews);
  QObject::connect(ui_->replace_spaces, &QCheckBox::toggled, this, &OrganizeDialog::UpdatePreviews);
  QObject::connect(ui_->remove_non_ascii, &QCheckBox::toggled, this, &OrganizeDialog::AllowExtASCII);

  // Get the titles of the tags to put in the insert menu
  QStringList tag_titles = tags.keys();
  std::stable_sort(tag_titles.begin(), tag_titles.end());

  // Build the insert menu
  QMenu *tag_menu = new QMenu(this);
  for (const QString &title : std::as_const(tag_titles)) {
    QAction *action = tag_menu->addAction(title);
    QString tag = tags[title];
    QObject::connect(action, &QAction::triggered, this, [this, tag]() { InsertTag(tag); });
  }

  ui_->insert->setMenu(tag_menu);

}

OrganizeDialog::~OrganizeDialog() {

  stop_loading_songs_ = true;
  for (QFuture<SongList> &future : songs_futures_) {
    future.waitForFinished();
  }
  delete ui_;

}

// Empty directories left by moving songs are only removed inside the collection directories, the source roots, and the destination.
// The collection directories are used for every source, so songs moved from the collection to a device are also cleaned up.
void OrganizeDialog::SetCollectionDirectoryModel(CollectionDirectoryModel *collection_directory_model) {
  collection_directory_model_ = collection_directory_model;
}

// The device directories of the songs, when they are not in the collection.
void OrganizeDialog::SetSourceRoots(const QStringList &source_roots) {
  source_roots_ = source_roots;
}

void OrganizeDialog::SetDestinationModel(QAbstractItemModel *model, const bool devices) {

  ui_->destination->setModel(model);

  ui_->eject_after->setVisible(devices);
  // Devices have their own album cover options in the device properties.
  ui_->albumcover->setVisible(!devices);

  devices_ = devices;

}

// A spontaneous event is sent when the dialog is restored after it was minimized, the options changed in the dialog are kept then.
void OrganizeDialog::showEvent(QShowEvent *e) {

  if (e->spontaneous()) return;

  LoadGeometry();
  LoadSettings();

}

void OrganizeDialog::closeEvent(QCloseEvent *e) {

  Q_UNUSED(e)

  SaveGeometry();

}

void OrganizeDialog::accept() {

  SaveGeometry();

  const QModelIndex destination = ui_->destination->model()->index(ui_->destination->currentIndex(), 0);
  SharedPtr<MusicStorage> storage = destination.data(MusicStorage::Role_StorageForceConnect).value<SharedPtr<MusicStorage>>();

  if (!storage) return;

  // Empty directories left by moving songs are only removed inside the collection directories, the source roots and the destination.
  QStringList original_roots = source_roots_;
  if (collection_directory_model_) {
    original_roots << collection_directory_model_->paths();
  }

  // It deletes itself when it's finished.
  const bool copy = ui_->aftercopying->currentIndex() == 0;
  Organize *organize = new Organize(task_manager_, tagger_client_, storage, format_, copy, ui_->overwrite->isChecked(), devices_ || ui_->albumcover->isChecked(), new_songs_info_, original_roots, ui_->eject_after->isChecked(), playlist_);
  QObject::connect(organize, &Organize::Finished, this, &OrganizeDialog::OrganizeFinished);
  QObject::connect(organize, &Organize::FileCopied, this, &OrganizeDialog::FileCopied);
  if (collection_backend_) {
    QObject::connect(organize, &Organize::SongPathChanged, &*collection_backend_, &CollectionBackend::SongPathChanged);
  }

  organize->Start();

  QDialog::accept();

}

void OrganizeDialog::reject() {

  SaveGeometry();
  QDialog::reject();

}

void OrganizeDialog::LoadGeometry() {

  if (devices_) {
    AdjustSize();
  }
  else {
    Settings s;
    s.beginGroup(kSettingsGroup);
    if (s.contains(kGeometry)) {
      restoreGeometry(s.value(kGeometry).toByteArray());
    }
    s.endGroup();
  }

  if (parentwindow_) {
    // Center the window on the same screen as the parentwindow.
    Utilities::CenterWidgetOnScreen(parentwindow_->screen(), this);
  }

}

void OrganizeDialog::SaveGeometry() {

  if (devices_) return;

  if (parentwindow_) {
    Settings s;
    s.beginGroup(kSettingsGroup);
    s.setValue(kGeometry, saveGeometry());
    s.endGroup();
  }

}

void OrganizeDialog::AdjustSize() {

  QScreen *screen = this->screen();
  int max_width = 0;
  int max_height = 0;
  if (screen) {
    max_width = static_cast<int>(static_cast<float>(screen->geometry().size().width()) / static_cast<float>(0.5));
    max_height = static_cast<int>(static_cast<float>(screen->geometry().size().height()) / static_cast<float>(1.5));
  }

  int min_width = 0;
  int min_height = 0;
  if (ui_->preview->isVisible()) {
    int h = ui_->layout_copying->sizeHint().height() +
            ui_->button_box->sizeHint().height() +
            ui_->eject_after->sizeHint().height() +
            ui_->free_space->sizeHint().height() +
            ui_->groupbox_naming->sizeHint().height();
    if (ui_->preview->count() > 0) h += ui_->preview->sizeHintForRow(0) * ui_->preview->count();
    else h += ui_->loading_page->sizeHint().height();
    min_width = std::min(ui_->preview->sizeHintForColumn(0), max_width);
    min_height = std::min(h, max_height);
  }

  setMinimumSize(min_width, min_height);
  adjustSize();

}

void OrganizeDialog::RestoreDefaults() {

  ui_->naming->setPlainText(QLatin1String(kDefaultFormat));
  ui_->remove_problematic->setChecked(true);
  ui_->remove_non_fat->setChecked(false);
  ui_->remove_non_ascii->setChecked(false);
  ui_->allow_ascii_ext->setChecked(false);
  ui_->replace_spaces->setChecked(true);
  ui_->overwrite->setChecked(false);
  ui_->albumcover->setChecked(true);
  ui_->eject_after->setChecked(false);

}

void OrganizeDialog::LoadSettings() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  ui_->naming->setPlainText(s.value(kFormat, QLatin1String(kDefaultFormat)).toString());
  ui_->remove_problematic->setChecked(s.value(kRemoveProblematic, true).toBool());
  ui_->remove_non_fat->setChecked(s.value(kRemoveNonFat, false).toBool());
  ui_->remove_non_ascii->setChecked(s.value(kRemoveNonAscii, false).toBool());
  ui_->allow_ascii_ext->setChecked(s.value(kAllowAsciiExt, false).toBool());
  ui_->replace_spaces->setChecked(s.value(kReplaceSpaces, true).toBool());
  ui_->overwrite->setChecked(s.value(kOverwrite, false).toBool());
  ui_->albumcover->setChecked(s.value(kAlbumCover, true).toBool());
  ui_->eject_after->setChecked(s.value(kEjectAfter, false).toBool());

  QString destination = s.value(kDestination).toString();
  int index = ui_->destination->findText(destination);
  if (index != -1 && !destination.isEmpty()) {
    ui_->destination->setCurrentIndex(index);
  }

  s.endGroup();

  AllowExtASCII(ui_->remove_non_ascii->isChecked());

}

void OrganizeDialog::SaveSettings() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kFormat, ui_->naming->toPlainText());
  s.setValue(kRemoveProblematic, ui_->remove_problematic->isChecked());
  s.setValue(kRemoveNonFat, ui_->remove_non_fat->isChecked());
  s.setValue(kRemoveNonAscii, ui_->remove_non_ascii->isChecked());
  s.setValue(kAllowAsciiExt, ui_->allow_ascii_ext->isChecked());
  s.setValue(kReplaceSpaces, ui_->replace_spaces->isChecked());
  s.setValue(kOverwrite, ui_->overwrite->isChecked());
  s.setValue(kAlbumCover, ui_->albumcover->isChecked());
  s.setValue(kDestination, ui_->destination->currentText());
  s.setValue(kEjectAfter, ui_->eject_after->isChecked());
  s.endGroup();

}

// SetSongs(), SetUrls() and SetFilenames() return true if any songs were actually added to the dialog.
// SetSongs() returns immediately, SetUrls() and SetFilenames() load the songs in the background, they return false when there are no files, otherwise true, and when none of the files could be loaded, the dialog is closed when it's shown, and a warning is shown.
bool OrganizeDialog::SetSongs(const SongList &songs) {

  ++songs_generation_;
  loading_songs_ = false;
  total_size_ = 0;
  songs_.clear();

  for (const Song &song : songs) {
    if (!song.url().isLocalFile()) {
      continue;
    }

    if (song.filesize() > 0) total_size_ += song.filesize();

    songs_ << song;
  }

  ui_->free_space->set_additional_bytes(total_size_);
  UpdatePreviews();
  SetLoadingSongs(false);

  return !songs_.isEmpty();

}

bool OrganizeDialog::SetUrls(const QList<QUrl> &urls) {

  QStringList filenames;
  for (const QUrl &url : urls) {
    if (url.isLocalFile()) {
      filenames << url.toLocalFile();
    }
  }

  return SetFilenames(filenames);

}

void OrganizeDialog::ShowNoSongsWarning() {

  QMessageBox *messagebox = new QMessageBox(QMessageBox::Warning, tr("Error"), devices_ ? tr("None of the selected songs were suitable for copying to a device") : tr("None of the selected songs were suitable for organizing"), QMessageBox::Ok, parentwindow_ ? parentwindow_ : this);
  messagebox->setAttribute(Qt::WA_DeleteOnClose);
  messagebox->open();

}

bool OrganizeDialog::SetFilenames(const QStringList &filenames) {

  // Without files, it's known now that there are no songs, so the dialog is not shown.
  if (filenames.isEmpty()) return SetSongs(SongList());

  const QFuture<SongList> future = QtConcurrent::run(&OrganizeDialog::LoadSongsBlocking, this, filenames);
  songs_futures_ << future;
  const quint64 songs_generation = ++songs_generation_;
  QFutureWatcher<SongList> *watcher = new QFutureWatcher<SongList>(this);
  QObject::connect(watcher, &QFutureWatcher<SongList>::finished, this, [this, watcher, songs_generation]() {
    watcher->deleteLater();
    songs_futures_.removeIf([](const QFuture<SongList> &songs_future) { return songs_future.isFinished(); });
    // Other songs were set while loading these.
    if (songs_generation != songs_generation_) return;
    // The dialog is shown while the songs are loaded, so when none of the files could be loaded, it's closed, otherwise an empty dialog would be shown.
    if (!SetSongs(watcher->result()) && isVisible()) {
      reject();
      ShowNoSongsWarning();
    }
  });
  watcher->setFuture(future);

  SetLoadingSongs(true);
  return true;

}

void OrganizeDialog::SetLoadingSongs(const bool loading) {

  loading_songs_ = loading;

  if (loading) {
    ui_->preview_stack->setCurrentWidget(ui_->loading_page);
    ui_->button_box->button(QDialogButtonBox::Ok)->setEnabled(false);
  }
  else {
    ui_->preview_stack->setCurrentWidget(ui_->preview_page);
    // The Ok button is enabled by UpdatePreviews
  }

}

SongList OrganizeDialog::LoadSongsBlocking(const QStringList &filenames) const {

  SongList songs;

  QStringList filenames_copy = filenames;
  // The dialog is deleted, for example when quitting, so don't read the remaining files.
  while (!filenames_copy.isEmpty() && !stop_loading_songs_) {
    const QString filename = filenames_copy.takeFirst();

    // If it's a directory, add all the files inside.
    if (QFileInfo(filename).isDir()) {
      const QDir dir(filename);
      const QStringList entries = dir.entryList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::Readable);
      for (const QString &entry : entries) {
        filenames_copy << dir.filePath(entry);
      }
      continue;
    }

    Song song;
    const TaggerResult result = tagger_client_->ReadFileBlocking(filename, song);
    if (result.success() && song.is_valid()) {
      songs << song;
    }
    else {
      qLog(Error) << "Could not read file" << filename << result.error_string();
    }
  }

  return songs;

}

void OrganizeDialog::SetCopy(const bool copy) {
  ui_->aftercopying->setCurrentIndex(copy ? 0 : 1);
}

// The original files can't always be deleted, like the files on an iPod, which are also in its database.
void OrganizeDialog::SetCanMove(const bool can_move) {

  if (!can_move) SetCopy(true);
  ui_->aftercopying->setEnabled(can_move);

}

void OrganizeDialog::SetPlaylist(const QString &playlist) {
  playlist_ = playlist;
}

void OrganizeDialog::InsertTag(const QString &tag) {
  ui_->naming->insertPlainText(QLatin1Char('%') + tag);
}

// root is the destination directory, to keep the current files of the songs in it from being overwritten by other songs.
Organize::NewSongInfoList OrganizeDialog::ComputeNewSongsFilenames(const SongList &songs, const OrganizeFormat &format, const QString &extension, const QString &root) {

  // Check if we will have multiple files with the same name.
  // If so, they will erase each other if the overwrite flag is set.
  // Better to rename them: e.g. foo.bar -> foo(2).bar
  // Organize checks again when copying, since transcoding can change the extensions.
  Organize::UniqueFilenames unique_filenames(root, songs);
  Organize::NewSongInfoList new_songs_info;
  new_songs_info.reserve(songs.count());
  for (const Song &song : songs) {
    OrganizeFormat::GetFilenameForSongResult result = format.GetFilenameForSong(song, extension);
    if (result.filename.isEmpty()) {
      return Organize::NewSongInfoList();
    }
    if (result.unique_filename) {
      result.filename = unique_filenames.Make(result.filename, song.url().toLocalFile());
    }
    new_songs_info << Organize::NewSongInfo(song, result.filename, result.unique_filename);
  }

  return new_songs_info;

}

void OrganizeDialog::UpdatePreviews() {

  if (loading_songs_) {
    return;
  }

  const QModelIndex destination = ui_->destination->model()->index(ui_->destination->currentIndex(), 0);
  SharedPtr<MusicStorage> storage;
  bool has_local_destination = false;

  if (destination.isValid()) {
    storage = destination.data(MusicStorage::Role_Storage).value<SharedPtr<MusicStorage>>();
    if (storage) {
      has_local_destination = !storage->LocalPath().isEmpty();
    }
  }

  // Update the free space bar
  quint64 capacity = destination.data(MusicStorage::Role_Capacity).toULongLong();
  quint64 free = destination.data(MusicStorage::Role_FreeSpace).toULongLong();

  if (capacity > 0) {
    ui_->free_space->show();
    ui_->free_space->set_free_bytes(free);
    ui_->free_space->set_total_bytes(capacity);
  }
  else {
    ui_->free_space->hide();
  }

  // Update the format object
  format_.set_format(ui_->naming->toPlainText());
  format_.set_remove_problematic(ui_->remove_problematic->isChecked());
  format_.set_remove_non_fat(ui_->remove_non_fat->isChecked());
  format_.set_remove_non_ascii(ui_->remove_non_ascii->isChecked());
  format_.set_allow_ascii_ext(ui_->allow_ascii_ext->isChecked());
  format_.set_replace_spaces(ui_->replace_spaces->isChecked());

  const bool format_valid = !has_local_destination || format_.IsValid();

  // Are we going to enable the ok button?
  bool ok = destination.isValid() && format_valid && !songs_.isEmpty();
  if (capacity != 0 && total_size_ > free) ok = false;

  if (ok) {
    QString extension;
    if (storage && storage->GetTranscodeMode() == MusicStorage::TranscodeMode::Transcode_Always) {
      const Song::FileType format = storage->GetTranscodeFormat();
      TranscoderPreset preset = Transcoder::PresetForFileType(format);
      extension = preset.extension_;
    }
    new_songs_info_ = ComputeNewSongsFilenames(songs_, format_, extension, storage ? storage->LocalPath() : QString());
    if (new_songs_info_.isEmpty()) {
      ok = false;
    }
  }
  else {
    new_songs_info_.clear();
  }

  // Update the previews
  ui_->preview->clear();
  ui_->groupbox_preview->setVisible(has_local_destination);
  ui_->groupbox_naming->setVisible(has_local_destination);
  if (has_local_destination) {
    for (const Organize::NewSongInfo &song_info : std::as_const(new_songs_info_)) {
      QString filename = storage->LocalPath() + QLatin1Char('/') + song_info.new_filename_;
      QListWidgetItem *item = new QListWidgetItem(song_info.unique_filename_ ? IconLoader::Load(u"dialog-ok-apply"_s) : IconLoader::Load(u"dialog-warning"_s), QDir::toNativeSeparators(filename), ui_->preview);
      ui_->preview->addItem(item);
      if (!song_info.unique_filename_) {
        ok = false;
      }
    }
  }

  if (devices_) {
    AdjustSize();
  }

  ui_->button_box->button(QDialogButtonBox::Ok)->setEnabled(ok);

}

void OrganizeDialog::OrganizeFinished(const QStringList &files_with_errors, const QStringList &log, const bool success) {

  // Finishing can fail when all files were copied, for example when writing the device database or removing the originals fails, the error is in the log.
  if (success && files_with_errors.isEmpty()) return;

  error_dialog_ = make_unique<OrganizeErrorDialog>();
  error_dialog_->Show(OrganizeErrorDialog::OperationType::Copy, files_with_errors, log);

}

void OrganizeDialog::AllowExtASCII(const bool checked) {
  ui_->allow_ascii_ext->setEnabled(checked);
}
