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
#include <functional>
#include <utility>

#include <QtGlobal>
#include <QObject>
#include <QDialog>
#include <QFuture>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QList>
#include <QModelIndex>
#include <QPersistentModelIndex>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QRegularExpression>
#include <QUrl>
#include <QAbstractItemModel>
#include <QScrollBar>
#include <QMessageBox>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "settings/settings.h"
#include "constants/filenameconstants.h"
#include "utilities/timeutils.h"
#include "utilities/fileutils.h"
#include "collection/collectionbackend.h"
#include "covermanager/currentalbumcoverloader.h"
#include "constants/playlistsettings.h"
#include "playlist.h"
#include "playlistbackend.h"
#include "playlistcontainer.h"
#include "playlistfilter.h"
#include "playlistmanager.h"
#include "playlistitem.h"
#include "playlistview.h"
#include "playlistsaveoptionsdialog.h"
#include "playlistparsers/playlistparser.h"
#include "dialogs/saveplaylistsdialog.h"

using namespace Qt::Literals::StringLiterals;

class ParserBase;

PlaylistManager::PlaylistManager(const SharedPtr<TaskManager> task_manager,
                                 const SharedPtr<TaggerClient> tagger_client,
                                 const SharedPtr<UrlHandlers> url_handlers,
                                 const SharedPtr<PlaylistBackend> playlist_backend,
                                 const SharedPtr<CollectionBackend> collection_backend,
                                 const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader,
                                 QObject *parent)
    : PlaylistManagerInterface(parent),
      task_manager_(task_manager),
      tagger_client_(tagger_client),
      url_handlers_(url_handlers),
      playlist_backend_(playlist_backend),
      collection_backend_(collection_backend),
      current_albumcover_loader_(current_albumcover_loader),
      sequence_(nullptr),
      parser_(nullptr),
      playlist_container_(nullptr),
      current_(-1),
      active_(-1),
      remove_duplicates_(REMOVE_DUPLICATES_DEFAULT),
      auto_sort_(false),
      save_sequence_(0),
      pending_file_saves_(0),
      saving_pending_playlists_(false) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

  QObject::connect(&*playlist_backend_, &PlaylistBackend::PlaylistSaved, this, &PlaylistManager::ClosedPlaylistSaved);

}

PlaylistManager::~PlaylistManager() {

  // Deleting a playlist which is waited for when exiting checks the other playlists, which can already be deleted.
  saving_pending_playlists_ = false;

  const QList<Data> datas = playlists_.values();
  for (const Data &data : datas) delete data.p;

}

void PlaylistManager::update_setting(const bool remove_duplicates) {
  remove_duplicates_ = remove_duplicates;

  QList<Data> datas = playlists_.values();
  for (Data &data : datas) {
    data.p->update_setting(remove_duplicates);
  }
  QList<ClosedPlaylist> closeds = closed_playlists_.values();
  for (ClosedPlaylist &data : closeds) {
    data.playlist->update_setting(remove_duplicates);
  }
}

void PlaylistManager::Init(PlaylistSequence *sequence, PlaylistContainer *playlist_container) {

  sequence_ = sequence;
  playlist_container_ = playlist_container;

  parser_ = new PlaylistParser(tagger_client_, collection_backend_, this);

  QObject::connect(&*collection_backend_, &CollectionBackend::SongsChanged, this, &PlaylistManager::UpdateCollectionSongs);
  QObject::connect(&*collection_backend_, &CollectionBackend::SongsStatisticsChanged, this, &PlaylistManager::UpdateCollectionSongs);
  QObject::connect(&*collection_backend_, &CollectionBackend::SongsRatingChanged, this, &PlaylistManager::UpdateCollectionSongs);
  QObject::connect(&*collection_backend_, &CollectionBackend::SongsLyricsChanged, this, &PlaylistManager::UpdateCollectionSongs);

  QObject::connect(parser_, &PlaylistParser::Error, this, &PlaylistManager::Error);

  ReloadSettings();

  const PlaylistBackend::PlaylistList playlists = playlist_backend_->GetAllOpenPlaylists();
  for (const PlaylistBackend::Playlist &p : playlists) {
    AddPlaylist(p.id, p.name, p.special_type, p.ui_path, p.favorite);
  }

  // If no playlist exists then make a new one
  if (playlists_.isEmpty() && !New(tr("Playlist"))) {
    // There always has to be a current and an active playlist.
    qFatal("Couldn't create playlist");
  }

  // A restore can be cancelled and a playlist can be deleted while it's restoring, both have to count as loaded, since playback and the command-line options wait for all the playlists.
  for (const Data &data : std::as_const(playlists_)) {
    Playlist *playlist = data.p;
    if (!playlist->is_restoring()) continue;
    playlists_loading_ << playlist;
    QObject::connect(playlist, &Playlist::RestoreDone, this, [this, playlist]() { PlaylistLoadingFinished(playlist); }, Qt::SingleShotConnection);
  }

  Q_EMIT PlaylistManagerInitialized();

  if (playlists_loading_.isEmpty()) {
    Q_EMIT AllPlaylistsLoaded();
  }

}

void PlaylistManager::PlaylistLoadingFinished(Playlist *playlist) {

  if (!playlists_loading_.remove(playlist)) return;

  if (playlists_loading_.isEmpty()) {
    Q_EMIT AllPlaylistsLoaded();
  }

}

// Saves the changes of the playlists waiting to be saved, before the playlist backend exits.
// Playlists still being restored are saved when they are restored, PendingPlaylistsSaved() is emitted when all playlists are saved, and the playlists being saved to files are written.
void PlaylistManager::SavePendingPlaylistsAsync() {

  for (const Data &data : std::as_const(playlists_)) {
    Playlist *playlist = data.p;
    playlist->CancelFileTasks();
    // This can start restoring the playlist again when that failed before.
    if (!playlist->is_restoring()) playlist->SavePending();
    if (playlist->is_restoring()) WaitForRestoreAndSave(playlist);
  }

  // The closed favorite playlists which are restoring save their pending changes when they are restored.
  for (const ClosedPlaylist &closed_playlist : std::as_const(closed_playlists_)) {
    Playlist *playlist = closed_playlist.playlist;
    playlist->CancelFileTasks();
    // It can have changed after it was closed, like when songs which were still loading finished loading.
    if (!playlist->is_restoring()) playlist->SavePending();
    // It's usually saved by SaveClosedPlaylist(), saving it here too saves it when it's opened again before it's restored.
    if (playlist->is_restoring()) WaitForRestoreAndSave(playlist);
  }

  saving_pending_playlists_ = true;
  CheckPendingPlaylistsSaved();

}

// Makes exiting wait until the playlist is restored and its pending changes are saved, or until it's deleted.
void PlaylistManager::WaitForRestoreAndSave(Playlist *playlist) {

  playlists_restoring_ << playlist;
  QObject::connect(playlist, &Playlist::RestoreDone, this, [this, playlist]() { SavePendingWhenRestored(playlist); }, Qt::SingleShotConnection);
  QObject::connect(playlist, &QObject::destroyed, this, [this, playlist]() { PendingPlaylistSaved(playlist); }, Qt::SingleShotConnection);

}

void PlaylistManager::SavePendingWhenRestored(Playlist *playlist) {

  // Saving can start restoring the playlist again when that failed, the changes are saved when that's done.
  playlist->SavePending();
  if (playlist->is_restoring()) {
    QObject::connect(playlist, &Playlist::RestoreDone, this, [this, playlist]() { SavePendingWhenRestored(playlist); }, Qt::SingleShotConnection);
    return;
  }

  PendingPlaylistSaved(playlist);

}

void PlaylistManager::PendingPlaylistSaved(Playlist *playlist) {

  if (!playlists_restoring_.remove(playlist)) return;

  CheckPendingPlaylistsSaved();

}

void PlaylistManager::FileSaveFinished() {

  --pending_file_saves_;
  CheckPendingPlaylistsSaved();

}

// Saves the changes made while waiting, and emits PendingPlaylistsSaved() when exiting and nothing is left to wait for.
void PlaylistManager::CheckPendingPlaylistsSaved() {

  if (!saving_pending_playlists_ || !playlists_restoring_.isEmpty() || pending_file_saves_ > 0) return;

  // The playlists can have changed while waiting, and their save timers don't run out before the playlist backend exits.
  QList<Playlist*> playlists = GetAllPlaylists();
  for (const ClosedPlaylist &closed_playlist : std::as_const(closed_playlists_)) {
    playlists << closed_playlist.playlist;
  }
  for (Playlist *playlist : std::as_const(playlists)) {
    playlist->SavePending();
    // It can have been opened while waiting, or saving can start restoring it again, the changes are saved when it's restored.
    if (playlist->is_restoring() && playlist->has_unsaved_changes()) WaitForRestoreAndSave(playlist);
  }
  if (!playlists_restoring_.isEmpty()) return;

  saving_pending_playlists_ = false;
  Q_EMIT PendingPlaylistsSaved();

}

QList<Playlist*> PlaylistManager::GetAllPlaylists() const {

  QList<Playlist*> result;

  const QList<Data> datas = playlists_.values();
  result.reserve(datas.count());
  for (const Data &data : datas) {
    result.append(data.p);
  }

  return result;

}

QItemSelection PlaylistManager::selection(const int id) const {

  QMap<int, Data>::const_iterator it = playlists_.find(id);
  if (it == playlists_.constEnd()) return QItemSelection();

  QList<int> rows;
  rows.reserve(it->selected_rows.count());
  for (const QPersistentModelIndex &idx : it->selected_rows) {
    if (idx.isValid()) rows << idx.row();
  }
  std::sort(rows.begin(), rows.end());
  rows.erase(std::unique(rows.begin(), rows.end()), rows.end());

  // Rows next to each other are selected as one range, selecting many ranges is slow.
  const QAbstractItemModel *model = it->p->filter();
  const int last_column = model->columnCount() - 1;
  QItemSelection selection;
  for (qsizetype i = 0; i < rows.count();) {
    qsizetype j = i;
    while (j + 1 < rows.count() && rows[j + 1] == rows[j] + 1) ++j;
    selection.append(QItemSelectionRange(model->index(rows[i], 0), model->index(rows[j], last_column)));
    i = j + 1;
  }

  return selection;

}

// The index which was current in the view when the playlist was shown the last time, or an invalid index.
QModelIndex PlaylistManager::view_index(const int id) const {
  QMap<int, Data>::const_iterator it = playlists_.find(id);
  if (it == playlists_.constEnd()) return QModelIndex();
  return it->view_index;
}

void PlaylistManager::ReloadSettings() {

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  auto_sort_ = s.value(PlaylistSettings::kAutoSort, PlaylistSettings::kDefaultAutoSort).toBool();
  s.endGroup();

  for (const Data &data : std::as_const(playlists_)) {
    data.p->set_auto_sort(auto_sort_);
  }

}

Playlist *PlaylistManager::AddPlaylist(const int id, const QString &name, const QString &special_type, const QString &ui_path, const bool favorite) {

  Playlist *ret = new Playlist(task_manager_, url_handlers_, playlist_backend_, collection_backend_, tagger_client_, id, special_type, favorite, remove_duplicates_);
  ret->set_sequence(sequence_);
  ret->set_ui_path(ui_path);

  RegisterPlaylist(ret, id, name, favorite);

  return ret;

}

// Connects the playlist to the playlist manager, and adds it to the open playlists.
void PlaylistManager::RegisterPlaylist(Playlist *playlist, const int id, const QString &name, const bool favorite) {

  playlist->set_auto_sort(auto_sort_);

  QObject::connect(playlist, &Playlist::CurrentSongChanged, this, &PlaylistManager::CurrentSongChanged);
  QObject::connect(playlist, &Playlist::CurrentSongMetadataChanged, this, &PlaylistManager::CurrentSongMetadataChanged);
  QObject::connect(playlist, &Playlist::CurrentItemReplaced, this, &PlaylistManager::CurrentItemReplaced);
  QObject::connect(playlist, &Playlist::PlaylistChanged, this, &PlaylistManager::OneOfPlaylistsChanged);
  QObject::connect(playlist, &Playlist::QueueChanged, this, &PlaylistManager::OneOfPlaylistsQueueChanged);
  QObject::connect(playlist, &Playlist::PlayableItemsChanged, this, &PlaylistManager::OneOfPlaylistsPlayableItemsChanged);
  QObject::connect(playlist, &Playlist::DynamicModeChanged, this, &PlaylistManager::OneOfPlaylistsDynamicModeChanged);
  QObject::connect(playlist, &Playlist::PlaylistChanged, this, &PlaylistManager::UpdateSummaryText);
  QObject::connect(playlist, &Playlist::EditingFinished, this, &PlaylistManager::EditingFinished);
  QObject::connect(playlist, &Playlist::Error, this, &PlaylistManager::Error);
  QObject::connect(playlist, &Playlist::PlayRequested, this, &PlaylistManager::PlayRequested);
  QObject::connect(playlist, &Playlist::Rename, this, &PlaylistManager::Rename);
  QObject::connect(playlist, &Playlist::NewDynamicPlaylistRequested, this, &PlaylistManager::NewDynamicPlaylist);
  QObject::connect(playlist, &Playlist::PlaylistItemsAdded, this, &PlaylistManager::PlaylistItemsAdded);
  QObject::connect(playlist, &Playlist::PlaylistItemsRemoved, this, &PlaylistManager::PlaylistItemsRemoved);
  QObject::connect(playlist, &Playlist::PlaylistItemMetadataChanged, this, &PlaylistManager::PlaylistItemMetadataChanged);
  QObject::connect(playlist_container_->view(), &PlaylistView::ColumnAlignmentChanged, playlist, &Playlist::SetColumnAlignment);
  QObject::connect(&*current_albumcover_loader_, &CurrentAlbumCoverLoader::AlbumCoverLoaded, playlist, &Playlist::AlbumCoverLoaded);

  playlists_[id] = Data(playlist, name);
  opened_playlist_ids_ << id;

  Q_EMIT PlaylistAdded(id, name, favorite);

  if (current_ == -1) {
    SetCurrentPlaylist(id);
  }
  if (active_ == -1) {
    SetActivePlaylist(id);
  }

}

bool PlaylistManager::New(const QString &name, const SongList &songs, const QString &special_type) {

  if (name.isNull()) return false;

  const int id = playlist_backend_->CreatePlaylist(name, special_type);

  if (id == -1) {
    Q_EMIT Error(tr("Couldn't create playlist"));
    return false;
  }

  Playlist *playlist = AddPlaylist(id, name, special_type, QString(), false);
  playlist->InsertSongsOrCollectionItems(songs);

  SetCurrentPlaylist(id);

  // If the name is just "Playlist", append the id
  if (name == tr("Playlist")) {
    Rename(id, QStringLiteral("%1 %2").arg(name, QString::number(id)));
  }

  return true;

}

void PlaylistManager::Load(const QString &filename) {

  QFileInfo fileinfo(filename);

  const int id = playlist_backend_->CreatePlaylist(fileinfo.completeBaseName(), QString());

  if (id == -1) {
    Q_EMIT Error(tr("Couldn't create playlist"));
    return;
  }

  Playlist *playlist = AddPlaylist(id, fileinfo.completeBaseName(), QString(), QString(), false);

  playlist->InsertUrls(QList<QUrl>() << QUrl::fromLocalFile(filename), -1, false, false, false, false, true);

}

void PlaylistManager::Save(const int id, const QString &playlist_name, const QString &filename, const PlaylistSettings::PathType path_type) {

  // Exiting waits until the file is written, otherwise it would be lost without an error.
  ++pending_file_saves_;
  LoadSongs(id, [this, playlist_name, filename, path_type](const bool success, const SongList &songs) {
    if (success) parser_->Save(playlist_name, songs, filename, path_type);
    FileSaveFinished();
  });

}

// Calls the function with all the songs of the playlist, also when it's closed, still restoring, or could not be restored, then the saved songs are read from the database first.
// The function is called directly when the playlist is restored, and with success set to false when the songs could not be read.
void PlaylistManager::LoadSongs(const int id, const std::function<void(const bool success, const SongList &songs)> &finished) {

  Playlist *playlist = nullptr;
  if (playlists_.contains(id)) {
    playlist = playlists_.value(id).p;
  }
  else if (closed_playlists_.contains(id)) {
    playlist = closed_playlists_.value(id).playlist;
  }

  if (playlist && !playlist->has_unrestored_items()) {
    finished(true, playlist->GetAllSongs());
    return;
  }

  // The playlist isn't loaded, like when it's saved from the playlist list, or it's restoring, or could not be restored, then it only has the items added since then, which are inserted after the restored items.
  // The songs are read from the database instead of waiting for the playlist to be restored, since it can be cleared or closed before that.
  const SongList added_songs = playlist ? playlist->GetAllSongs() : SongList();
  QFutureWatcher<PlaylistItemPtrList> *watcher = new QFutureWatcher<PlaylistItemPtrList>(this);
  QObject::connect(watcher, &QFutureWatcher<PlaylistItemPtrList>::finished, this, [this, watcher, added_songs, finished]() {
    watcher->deleteLater();
    if (watcher->future().resultCount() == 0) {
      finished(false, SongList());
      return;
    }
    const PlaylistItemPtrList playlist_items = watcher->result();
    if (!PlaylistBackend::HasCueData(playlist_items)) {
      finished(true, PlaylistBackend::SongsFromItems(playlist_items) + added_songs);
      return;
    }
    // The CUE sheets are read in the file threads of the playlists, like when the playlist is restored, since they can be on a slow or unreachable network share, then saving the playlists and exiting would wait for them in the database thread.
    QFuture<SongList> cue_future = QtConcurrent::run(Playlist::FileThreadPool(), [playlist_backend = playlist_backend_](PlaylistItemPtrList items) {
      playlist_backend->RestoreCueData(items);
      return PlaylistBackend::SongsFromItems(items);
    }, playlist_items);
    QFutureWatcher<SongList> *cue_watcher = new QFutureWatcher<SongList>(this);
    QObject::connect(cue_watcher, &QFutureWatcher<SongList>::finished, this, [cue_watcher, added_songs, finished]() {
      cue_watcher->deleteLater();
      finished(true, cue_watcher->result() + added_songs);
    });
    cue_watcher->setFuture(cue_future);
  });
  watcher->setFuture(playlist_backend_->ReadPlaylistItemsAsync(id));

}

void PlaylistManager::SaveWithUI(const int id, const QString &playlist_name) {

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  QString last_save_filter = s.value(PlaylistSettings::kLastSaveFilter, parser()->default_filter()).toString();
  QString last_save_path = s.value(PlaylistSettings::kLastSavePath, QDir::homePath()).toString();
  QString last_save_extension = s.value(PlaylistSettings::kLastSaveExtension, parser()->default_extension()).toString();
  s.endGroup();

  // The saved filter can be from before each extension had its own filter, then use the filter for the last extension.
  const QString filters = parser()->filters(PlaylistParser::Type::Save);
  if (!filters.split(u";;"_s).contains(last_save_filter)) {
    last_save_filter = parser()->save_filter(last_save_extension);
    if (last_save_filter.isEmpty()) last_save_filter = parser()->default_filter();
  }

  QString suggested_filename = playlist_name;
  QString filename = last_save_path + QLatin1Char('/') + suggested_filename.remove(u'/').remove(QRegularExpression(QLatin1String(kProblematicCharactersRegex), QRegularExpression::CaseInsensitiveOption)) + QLatin1Char('.') + last_save_extension;

  QFileInfo fileinfo;
  Q_FOREVER {
    filename = GetSaveFileName(filename, filters, last_save_filter);
    if (filename.isEmpty()) return;
    fileinfo.setFile(filename);

    // A playlist extension that was entered is kept, without one, add the extension of the selected filter.
    const QString filter_extension = parser()->save_extension(last_save_filter);
    if (!filter_extension.isEmpty() && !parser_->ParserForExtension(PlaylistParser::Type::Save, fileinfo.suffix())) {
      filename += QLatin1Char('.') + filter_extension;
      fileinfo.setFile(filename);
      // The file dialog only asked about replacing the file it returned.
      if (fileinfo.exists() && QMessageBox::question(playlist_container_, tr("Save playlist", "Title of the playlist save dialog."), tr("%1 already exists. Do you want to replace it?").arg(fileinfo.fileName()), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        continue;
      }
    }

    ParserBase *parser = parser_->ParserForExtension(PlaylistParser::Type::Save, fileinfo.suffix());
    if (parser) {
      // Remember the filter of the extension that is saved, it differs from the selected filter when another playlist extension was entered.
      const QString saved_filter = parser_->save_filter(fileinfo.suffix());
      if (!saved_filter.isEmpty()) last_save_filter = saved_filter;
      break;
    }
    QMessageBox::warning(playlist_container_, tr("Unknown playlist extension"), tr("Unknown file extension for playlist."));
  }

  s.beginGroup(PlaylistSettings::kSettingsGroup);
  PlaylistSettings::PathType path_type = static_cast<PlaylistSettings::PathType>(s.value(PlaylistSettings::kPathType, static_cast<int>(PlaylistSettings::kDefaultPathType)).toInt());
  s.endGroup();
  if (path_type == PlaylistSettings::PathType::Ask_User) {
    PlaylistSaveOptionsDialog optionsdialog(playlist_container_);
    optionsdialog.setModal(true);
    if (optionsdialog.exec() != QDialog::Accepted) return;
    path_type = optionsdialog.path_type();
  }

  s.beginGroup(PlaylistSettings::kSettingsGroup);
  s.setValue(PlaylistSettings::kLastSaveFilter, last_save_filter);
  s.setValue(PlaylistSettings::kLastSavePath, fileinfo.path());
  s.setValue(PlaylistSettings::kLastSaveExtension, fileinfo.suffix());
  s.endGroup();

  Save(id == -1 ? current_id() : id, playlist_name, filename, path_type);

}

// Shows the file dialog for saving a playlist, and returns the file name, or an empty string if it was cancelled.
QString PlaylistManager::GetSaveFileName(const QString &filename, const QString &filters, QString &selected_filter) const {

  QFileDialog dialog(playlist_container_, tr("Save playlist", "Title of the playlist save dialog."));
#ifdef Q_OS_MACOS
  // The native macOS save dialog ignores the filters, so the playlist format couldn't be selected.
  // The option has to be set before the other properties.
  dialog.setOption(QFileDialog::DontUseNativeDialog);
#endif
  dialog.setAcceptMode(QFileDialog::AcceptSave);
  dialog.setFileMode(QFileDialog::AnyFile);
  dialog.setNameFilters(filters.split(u";;"_s));
  dialog.selectNameFilter(selected_filter);
  const QFileInfo fileinfo(filename);
  dialog.setDirectory(fileinfo.path());
  dialog.selectFile(fileinfo.fileName());

  // The extension decides the format, so change it to the extension of the filter when another filter is selected.
  // Once the dialog is closed, it can't be told whether an extension was entered or kept, so this has to be done while the dialog is shown.
  QObject::connect(&dialog, &QFileDialog::filterSelected, &dialog, [this, &dialog](const QString &filter) {
    const QString extension = parser_->save_extension(filter);
    const QString current_filename = dialog.selectedFiles().value(0);
    if (extension.isEmpty() || current_filename.isEmpty()) return;
    const QFileInfo current_fileinfo(current_filename);
    if (current_fileinfo.suffix().compare(extension, Qt::CaseInsensitive) == 0) return;
    const QString basename = parser_->ParserForExtension(PlaylistParser::Type::Save, current_fileinfo.suffix()) ? current_fileinfo.completeBaseName() : current_fileinfo.fileName();
    dialog.selectFile(basename + QLatin1Char('.') + extension);
  });

  if (dialog.exec() != QDialog::Accepted) return QString();

  selected_filter = dialog.selectedNameFilter();

  return dialog.selectedFiles().value(0);

}

void PlaylistManager::Rename(const int id, const QString &new_name) {

  // Using operator[] below would add an entry without a playlist for an id that is not open.
  if (!playlists_.contains(id)) {
    qLog(Error) << "Can't rename playlist" << id << "since it is not open";
    return;
  }

  playlist_backend_->RenamePlaylist(id, new_name);
  playlists_[id].name = new_name;

  Q_EMIT PlaylistRenamed(id, new_name);

}

void PlaylistManager::Favorite(const int id, const bool favorite) {

  if (playlists_.contains(id)) {
    // If playlists_ contains this playlist, its means it's opened: star or unstar it.
    playlist_backend_->FavoritePlaylist(id, favorite);
    playlists_[id].p->set_favorite(favorite);
  }
  else {
    Q_ASSERT(!favorite);
    // Otherwise it means user wants to remove this playlist from the left panel,
    // while it's not visible in the playlist tabbar either, because it has been closed: delete it.
    // The removal is queued first, deleting the playlist finishes saving the pending changes when exiting.
    playlist_backend_->RemovePlaylistAsync(id);
    DeleteClosedPlaylist(id);
  }
  Q_EMIT PlaylistFavorited(id, favorite);

}

bool PlaylistManager::Close(const int id) {

  return ClosePlaylist(id, false);

}

// Closes the playlist, and removes it when delete_playlist is true or it's not a favorite, otherwise its pending changes are saved.
bool PlaylistManager::ClosePlaylist(const int id, const bool delete_playlist) {

  // Won't allow removing the last playlist
  if (playlists_.count() <= 1 || !playlists_.contains(id)) return false;

  int next_id = -1;
  const QList<int> playlist_ids = playlists_.keys();
  for (const int possible_next_id : playlist_ids) {
    if (possible_next_id != id) {
      next_id = possible_next_id;
      break;
    }
  }
  if (next_id == -1) return false;

  if (id == active_) SetActivePlaylist(next_id);
  if (id == current_) SetCurrentPlaylist(next_id);

  Data data = playlists_.take(id);
  Q_EMIT PlaylistClosed(id);

  if (delete_playlist || !data.p->is_favorite()) {
    // The pending changes are not saved, the playlist is removed.
    playlist_backend_->RemovePlaylistAsync(id);
    Q_EMIT PlaylistDeleted(id);
    PlaylistLoadingFinished(data.p);
    delete data.p;
  }
  else {
    // A favorite playlist is kept, save the changes waiting for the save timer, the timer is deleted with the playlist.
    KeepClosedPlaylistUntilSaved(id, data.p);
  }

  return true;

}

// Disconnects the connections made by RegisterPlaylist(), the other connections, like saving the pending changes when exiting, are kept.
void PlaylistManager::UnregisterPlaylist(Playlist *playlist) {

  QObject::disconnect(playlist, &Playlist::CurrentSongChanged, this, &PlaylistManager::CurrentSongChanged);
  QObject::disconnect(playlist, &Playlist::CurrentSongMetadataChanged, this, &PlaylistManager::CurrentSongMetadataChanged);
  QObject::disconnect(playlist, &Playlist::CurrentItemReplaced, this, &PlaylistManager::CurrentItemReplaced);
  QObject::disconnect(playlist, &Playlist::PlaylistChanged, this, &PlaylistManager::OneOfPlaylistsChanged);
  QObject::disconnect(playlist, &Playlist::QueueChanged, this, &PlaylistManager::OneOfPlaylistsQueueChanged);
  QObject::disconnect(playlist, &Playlist::PlayableItemsChanged, this, &PlaylistManager::OneOfPlaylistsPlayableItemsChanged);
  QObject::disconnect(playlist, &Playlist::DynamicModeChanged, this, &PlaylistManager::OneOfPlaylistsDynamicModeChanged);
  QObject::disconnect(playlist, &Playlist::PlaylistChanged, this, &PlaylistManager::UpdateSummaryText);
  QObject::disconnect(playlist, &Playlist::EditingFinished, this, &PlaylistManager::EditingFinished);
  QObject::disconnect(playlist, &Playlist::Error, this, &PlaylistManager::Error);
  QObject::disconnect(playlist, &Playlist::PlayRequested, this, &PlaylistManager::PlayRequested);
  QObject::disconnect(playlist, &Playlist::Rename, this, &PlaylistManager::Rename);
  QObject::disconnect(playlist, &Playlist::NewDynamicPlaylistRequested, this, &PlaylistManager::NewDynamicPlaylist);
  QObject::disconnect(playlist, &Playlist::PlaylistItemsAdded, this, &PlaylistManager::PlaylistItemsAdded);
  QObject::disconnect(playlist, &Playlist::PlaylistItemsRemoved, this, &PlaylistManager::PlaylistItemsRemoved);
  QObject::disconnect(playlist, &Playlist::PlaylistItemMetadataChanged, this, &PlaylistManager::PlaylistItemMetadataChanged);
  QObject::disconnect(playlist_container_->view(), &PlaylistView::ColumnAlignmentChanged, playlist, &Playlist::SetColumnAlignment);
  QObject::disconnect(&*current_albumcover_loader_, &CurrentAlbumCoverLoader::AlbumCoverLoaded, playlist, &Playlist::AlbumCoverLoaded);

}

// Keeps a closed favorite playlist until its pending changes are saved, after it's restored when it's still restoring.
void PlaylistManager::KeepClosedPlaylistUntilSaved(const int id, Playlist *playlist) {

  // The playlist isn't used until it's opened again, also not when its restore finishes.
  // The connections for saving the pending changes when exiting are kept, the playlist can be closed while waiting for it to be restored.
  UnregisterPlaylist(playlist);
  playlist->set_closed(true);

  // It's deleted with the playlist manager when exiting before it's saved.
  playlist->setParent(this);
  ClosedPlaylist closed_playlist{ playlist, 0, 0, QMetaObject::Connection() };

  if (!playlist->is_restoring()) {
    closed_playlists_.insert(id, closed_playlist);
    SaveClosedPlaylist(id, playlist);
    return;
  }

  // Changes made while restoring are only saved when the playlist is restored.
  closed_playlist.wait_connection = QObject::connect(playlist, &Playlist::RestoreDone, this, [this, id, playlist]() { SaveClosedPlaylist(id, playlist); }, Qt::SingleShotConnection);
  closed_playlists_.insert(id, closed_playlist);

}

void PlaylistManager::SaveClosedPlaylist(const int id, Playlist *playlist) {

  QMap<int, ClosedPlaylist>::iterator it = closed_playlists_.find(id);
  if (it == closed_playlists_.end() || it->playlist != playlist) return;

  playlist->SavePending();

  // It's restored again before saving when that failed before, the changes are saved when that's done.
  if (playlist->is_restoring()) {
    it->wait_connection = QObject::connect(playlist, &Playlist::RestoreDone, this, [this, id, playlist]() { SaveClosedPlaylist(id, playlist); }, Qt::SingleShotConnection);
    return;
  }

  // The songs which are still being loaded are added to the playlist when they are loaded, it's saved again when that's done, it would be lost if it was deleted before.
  if (playlist->has_pending_inserts()) {
    it->wait_connection = QObject::connect(playlist, &Playlist::PendingInsertsFinished, this, [this, id, playlist]() { SaveClosedPlaylist(id, playlist); }, Qt::SingleShotConnection);
    return;
  }

  // The save is queued to the playlist backend, the playlist is kept until it's done, so it's used when it's opened again before that, rather than restoring it from the database without the changes.
  it->save_sequence = ++save_sequence_;
  it->save_generation = playlist->save_generation();
  playlist_backend_->NotifyPlaylistSavedAsync(id, it->save_sequence);

}

void PlaylistManager::ClosedPlaylistSaved(const int id, const quint64 sequence) {

  // The playlist could have been opened, and closed again, since the notification was queued.
  QMap<int, ClosedPlaylist>::iterator it = closed_playlists_.find(id);
  if (it == closed_playlists_.end() || it->save_sequence != sequence) return;

  Playlist *playlist = it->playlist;

  // It can have changed after the save was queued, like when songs which were still loading finished loading.
  // A newer save can already be queued behind this notification, the database doesn't have those changes yet, so a new notification is queued behind it.
  // It can also be restoring again, when that failed before, the changes are saved when that's done.
  if (playlist->is_restoring() || playlist->has_pending_inserts() || playlist->has_pending_save() || playlist->save_generation() != it->save_generation) {
    SaveClosedPlaylist(id, playlist);
    return;
  }

  closed_playlists_.erase(it);
  playlist->deleteLater();

}

// Deletes the kept closed playlist without saving it, when it's removed.
void PlaylistManager::DeleteClosedPlaylist(const int id) {

  if (!closed_playlists_.contains(id)) return;

  // The changes are not saved, the playlist is removed, the save which is already queued runs before the removal.
  // It's deleted now, so a restore which finishes later can't save it, the playlist could have been removed and its ID reused by then.
  // When exiting, the playlist being deleted counts as saved, so the removal has to be queued before.
  const ClosedPlaylist closed_playlist = closed_playlists_.take(id);
  QObject::disconnect(closed_playlist.wait_connection);
  PlaylistLoadingFinished(closed_playlist.playlist);
  delete closed_playlist.playlist;

}

void PlaylistManager::Delete(const int id) {

  ClosePlaylist(id, true);

}

void PlaylistManager::OneOfPlaylistsChanged() {
  Q_EMIT PlaylistChanged(qobject_cast<Playlist*>(sender()));
}

void PlaylistManager::OneOfPlaylistsQueueChanged() {
  Q_EMIT QueueChanged(qobject_cast<Playlist*>(sender()));
}

void PlaylistManager::OneOfPlaylistsPlayableItemsChanged() {
  Q_EMIT PlayableItemsChanged(qobject_cast<Playlist*>(sender()));
}

void PlaylistManager::OneOfPlaylistsDynamicModeChanged() {
  Q_EMIT DynamicModeChanged(qobject_cast<Playlist*>(sender()));
}

void PlaylistManager::SetCurrentPlaylist(const int id) {

  Q_ASSERT(playlists_.contains(id));

  // Save the scroll position and the current index of the view for the current playlist.
  // A playlist which is still restoring is empty, it's scrolled to the last played song when it's shown after it's restored.
  if (playlists_.contains(current_) && !playlists_.value(current_).p->is_restoring()) {
    Data &data = playlists_[current_];
    data.scroll_position = playlist_container_->view()->verticalScrollBar()->value();
    // The view can still show another playlist.
    if (playlist_container_->view()->model() == data.p->filter()) {
      data.view_index = playlist_container_->view()->currentIndex();
      // The selection ranges are kept by their first and last row, which end up at other rows when the rows are sorted, so keep each selected row.
      data.selected_rows.clear();
      if (playlist_container_->view()->selectionModel()) {
        const QItemSelection ranges = playlist_container_->view()->selectionModel()->selection();
        for (const QItemSelectionRange &range : ranges) {
          for (int row = range.top(); row <= range.bottom(); ++row) {
            data.selected_rows << QPersistentModelIndex(range.model()->index(row, 0));
          }
        }
      }
    }
  }

  current_ = id;
  Q_EMIT CurrentChanged(current(), playlists_.value(id).scroll_position);
  UpdateSummaryText();

}

void PlaylistManager::SetActivePlaylist(const int id) {

  Q_ASSERT(playlists_.contains(id));

  // Kinda a hack: unset the current item from the old active playlist before setting the new one
  if (active_ != -1 && active_ != id) {
    const bool scrobbled = active()->scrobbled();
    const qint64 scrobble_point_nanosec = active()->scrobble_point_nanosec();
    const bool stop_after_playing_song = active()->stop_after_playing_song();
    const PlaylistItemPtr playing_item = active()->current_item();
    const Song stream_metadata = playing_item && playing_item->HasStreamMetadata() ? playing_item->EffectiveMetadata() : Song();
    active()->set_current_row(-1);
    // The stream metadata, like the length, is still needed until another song is played, Player clears it then.
    if (stream_metadata.is_valid()) playing_item->SetStreamMetadata(stream_metadata);
    // The playing song keeps playing when its playlist is closed, so keep when to scrobble it, and that it was scrobbled, until another song is played.
    playlists_.value(id).p->SetScrobbleState(scrobbled, scrobble_point_nanosec);
    // Playback also still stops after it.
    playlists_.value(id).p->SetStopAfterPlayingSong(stop_after_playing_song);
  }

  active_ = id;

  Q_EMIT ActiveChanged(active());

}

void PlaylistManager::SetActiveToCurrent() {

  // Check if we need to update the active playlist.
  // By calling SetActiveToCurrent, the playlist manager emits the signal "ActiveChanged".
  // This signal causes the network remote module to send all playlists to the clients, even if no change happen.
  if (current_id() != active_id()) {
    SetActivePlaylist(current_id());
  }

}

// Makes the playlist of the index active, the index is either from the playlist or from its filter.
// Returns the row in the playlist, or -1 when the index is not from an open playlist, then the active playlist is not changed.
int PlaylistManager::SetActiveToPlaylistOfIndex(const QModelIndex &idx) {

  if (!idx.isValid()) return -1;

  for (QMap<int, Data>::const_iterator it = playlists_.constBegin(); it != playlists_.constEnd(); ++it) {
    const Playlist *playlist = it.value().p;
    int row = -1;
    if (idx.model() == playlist) {
      row = idx.row();
    }
    else if (idx.model() == playlist->filter()) {
      row = playlist->filter()->mapToSource(idx).row();
    }
    if (row == -1) continue;

    const int id = it.key();
    if (id != active_id()) SetActivePlaylist(id);
    return row;
  }

  return -1;

}

void PlaylistManager::ClearCurrent() {
  current()->Clear();
}

void PlaylistManager::ShuffleCurrent() {
  current()->Shuffle();
}

void PlaylistManager::RemoveDuplicatesCurrent() {
  current()->RemoveDuplicateSongs();
}

void PlaylistManager::RemoveUnavailableCurrent() {
  current()->RemoveUnavailableSongs();
}

void PlaylistManager::SetActivePlaying() { active()->Playing(); }

void PlaylistManager::SetActivePaused() { active()->Paused(); }

void PlaylistManager::SetActiveStopped() { active()->Stopped(); }

void PlaylistManager::ChangePlaylistOrder(const QList<int> &ids) {

  // Only mark playlists which were open as closed.
  // A playlist which could not be read at startup was never open, it must still be opened the next time.
  QList<int> closed_ids;
  for (const int id : std::as_const(opened_playlist_ids_)) {
    if (!ids.contains(id)) closed_ids << id;
  }

  playlist_backend_->SetPlaylistOrder(ids, closed_ids);

}

void PlaylistManager::UpdateSummaryText() {

  int tracks = current()->rowCount();
  quint64 nanoseconds = 0;
  int selected = 0;

  // Get the length of the selected tracks
  // The selection of the view is up to date, also when rows were moved without a selection change.
  QItemSelection ranges;
  if (playlist_container_ && playlist_container_->view()->model() == current()->filter() && playlist_container_->view()->selectionModel()) {
    ranges = playlist_container_->view()->selectionModel()->selection();
  }
  for (const QItemSelectionRange &range : ranges) {
    if (!range.isValid()) continue;

    selected += range.bottom() - range.top() + 1;
    for (int i = range.top(); i <= range.bottom(); ++i) {
      qint64 length = range.model()->index(i, static_cast<int>(Playlist::Column::Length)).data().toLongLong();
      if (length > 0) {
        nanoseconds += length;
      }
    }
  }

  QString summary;
  if (selected > 1) {
    summary += tr("%1 selected of").arg(selected) + QLatin1Char(' ');
  }
  else {
    nanoseconds = current()->GetTotalLength();
  }

  summary += tr("%n track(s)", "", tracks);

  if (nanoseconds > 0) {
    summary += " - [ "_L1 + Utilities::WordyTimeNanosec(nanoseconds) + " ]"_L1;
  }

  Q_EMIT SummaryTextChanged(summary);

}

void PlaylistManager::SelectionChanged(const QItemSelection &selection) {

  Q_UNUSED(selection)

  // The selection is taken from the view, it's kept when another playlist is shown.
  UpdateSummaryText();

}

void PlaylistManager::UpdateCollectionSongs(const SongList &songs) {

  // Some songs might've changed in the collection, let's update any playlist items we have that match those songs

  // The closed playlists which are kept until they're saved are updated too, they're used again when they're opened before that.
  QList<Playlist*> playlists = GetAllPlaylists();
  playlists.reserve(playlists.count() + closed_playlists_.count());
  for (const ClosedPlaylist &closed_playlist : std::as_const(closed_playlists_)) {
    playlists << closed_playlist.playlist;
  }

  for (const Song &song : songs) {
    for (Playlist *playlist : std::as_const(playlists)) {
      const PlaylistItemPtrList items = playlist->collection_items(song.source(), song.id());
      for (int i = 0; i < items.count(); ++i) {
        PlaylistItemPtr item = items.at(i);
        if (!Playlist::IsSameCollectionSong(item->OriginalMetadata(), song)) continue;
        playlist->UpdateItemMetadata(item, song, false);
      }
    }
  }

  // The removed items are put back when the removal is undone, and the items of a restoring playlist are not inserted yet.
  for (Playlist *playlist : std::as_const(playlists)) {
    playlist->UpdateCollectionSongsInUndoCommands(songs);
    playlist->UpdateCollectionSongsWhileRestoring(songs);
  }

}

// When Player has processed the new song chosen by the user...
void PlaylistManager::SongChangeRequestProcessed(const QUrl &url, const bool valid) {

  const QList<Playlist*> playlists = GetAllPlaylists();
  for (Playlist *playlist : playlists) {
    if (playlist->ApplyValidityOnCurrentSong(url, valid)) {
      return;
    }
  }

}

void PlaylistManager::InsertUrls(const int id, const QList<QUrl> &urls, const int pos, const bool play_now, const bool enqueue, const bool signal) {

  Q_ASSERT(playlists_.contains(id));

  playlists_.constFind(id)->p->InsertUrls(urls, pos, play_now, enqueue, /*enqueue_next=*/false, signal);

}

void PlaylistManager::InsertSongs(const int id, const SongList &songs, const int pos, const bool play_now, const bool enqueue, const bool signal) {

  Q_ASSERT(playlists_.contains(id));

  playlists_.constFind(id)->p->InsertSongs(songs, pos, play_now, enqueue, /*enqueue_next=*/false, signal);

}

// Removes items with given indices from the playlist. This operation is not undoable.
void PlaylistManager::RemoveItemsWithoutUndo(const int id, const QList<int> &indices) {

  Q_ASSERT(playlists_.contains(id));

  playlists_.constFind(id)->p->RemoveItemsWithoutUndo(indices);

}

void PlaylistManager::RemoveCurrentSong() const {
  active()->removeRows(active()->current_index().row(), 1);
}

void PlaylistManager::RemoveDeletedSongs() {

  const QList<Playlist*> playlists = GetAllPlaylists();
  for (Playlist *playlist : playlists) {
    playlist->RemoveDeletedSongs();
  }

}

void PlaylistManager::Open(const int id) {

  if (playlists_.contains(id)) {
    return;
  }

  const PlaylistBackend::Playlist &p = playlist_backend_->GetPlaylist(id);
  if (p.id != id) {
    return;
  }

  // A closed favorite playlist which isn't saved yet is used again, the database doesn't have its pending changes yet.
  if (closed_playlists_.contains(id)) {
    const ClosedPlaylist closed_playlist = closed_playlists_.take(id);
    // It saves its own pending changes now, also when it's restoring.
    QObject::disconnect(closed_playlist.wait_connection);
    closed_playlist.playlist->setParent(nullptr);
    closed_playlist.playlist->set_closed(false);
    // The playlist could have been moved to another folder while it was closed, that's only stored in the database.
    closed_playlist.playlist->set_ui_path(p.ui_path);
    RegisterPlaylist(closed_playlist.playlist, p.id, p.name, p.favorite);
    return;
  }

  AddPlaylist(p.id, p.name, p.special_type, p.ui_path, p.favorite);

}

// Makes a playlist current if it's open already, or opens it and makes it current if it is hidden.
void PlaylistManager::SetCurrentOrOpen(const int id) {

  Open(id);

  // It's not opened when it can't be read from the database, or doesn't exist anymore, then keep the current playlist.
  if (!playlists_.contains(id)) {
    Q_EMIT Error(tr("Couldn't open playlist"));
    return;
  }

  SetCurrentPlaylist(id);

}

bool PlaylistManager::IsPlaylistOpen(const int id) {
  return playlists_.contains(id);
}

void PlaylistManager::PlaySmartPlaylist(PlaylistGeneratorPtr generator, bool as_new, bool clear) {

  // Don't clear or add to the current playlist instead.
  if (as_new && !New(generator->name())) return;

  if (clear) {
    current()->Clear();
  }

  current()->InsertSmartPlaylist(generator);

}

void PlaylistManager::NewDynamicPlaylist(const QString &name, PlaylistGeneratorPtr generator, const bool play_now, const bool enqueue, const bool enqueue_next) {

  // The smart playlist can be dropped on the playlist view, so wait until the drop is finished before the view is set to the new playlist.
  QMetaObject::invokeMethod(this, [this, name, generator, play_now, enqueue, enqueue_next]() {
    if (!New(name)) return;
    current()->InsertSmartPlaylist(generator, -1, play_now, enqueue, enqueue_next);
  }, Qt::QueuedConnection);

}

// Rate current song using 0.0 - 1.0 scale.
void PlaylistManager::RateCurrentSong(const float rating) {
  active()->RateSong(active()->current_index(), rating);
}

// Updates what is known about the playing item from its stream, like the title or the length.
// The item is not in the active playlist anymore when it was removed, or its playlist was closed, but it's still playing, so the change is notified here then.
void PlaylistManager::UpdateCurrentItemMetadata(const PlaylistItemPtr &current_item, const Song &song) {

  if (current_item == active()->current_item()) {
    active()->UpdateItemMetadata(active()->current_row(), current_item, song, true);
    return;
  }

  const Song old_song = current_item->EffectiveMetadata();
  if (song.IsEqual(old_song)) return;

  current_item->SetStreamMetadata(song);

  if (Playlist::MinorMetadataChange(old_song, song)) {
    Q_EMIT CurrentSongMetadataChanged(song);
  }
  else {
    Q_EMIT CurrentSongChanged(song);
  }

}

// Clears the stream metadata of an item which is not playing anymore, and updates its row if it's still in an open playlist.
void PlaylistManager::ClearStreamMetadata(const PlaylistItemPtr &item) {

  if (!item->HasStreamMetadata()) return;

  const Song old_metadata = item->EffectiveMetadata();
  item->ClearStreamMetadata();
  const Playlist::Columns changed_columns = Playlist::ChangedColumns(old_metadata, item->EffectiveMetadata());

  const QList<Playlist*> playlists = GetAllPlaylists();
  for (Playlist *playlist : playlists) {
    if (playlist->ItemByUuId(item->uuid()) == item) {
      playlist->RowDataChanged(playlist->IndexByUuId(item->uuid()), changed_columns);
    }
  }

}

// Rate current song using 0 - 5 scale.
void PlaylistManager::RateCurrentSong2(const int rating) {
  RateCurrentSong(static_cast<float>(rating) / 5.0F);
}

void PlaylistManager::SaveAllPlaylists() {

  SavePlaylistsDialog dialog(parser()->file_extensions(PlaylistParser::Type::Save), parser()->default_extension(), playlist_container_);
  if (dialog.exec() != QDialog::Accepted) {
    return;
  }

  const QString path = dialog.path();
  if (path.isEmpty() || !QFileInfo(path).isDir()) return;

  QString extension = dialog.extension();
  if (extension.isEmpty()) extension = parser()->default_extension();

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  PlaylistSettings::PathType path_type = static_cast<PlaylistSettings::PathType>(s.value(PlaylistSettings::kPathType, static_cast<int>(PlaylistSettings::kDefaultPathType)).toInt());
  s.endGroup();
  if (path_type == PlaylistSettings::PathType::Ask_User) {
    PlaylistSaveOptionsDialog optionsdialog(playlist_container_);
    optionsdialog.setModal(true);
    if (optionsdialog.exec() != QDialog::Accepted) return;
    path_type = optionsdialog.path_type();
  }

  static const QRegularExpression regex_invalid_dir_characters(QString::fromLatin1(kInvalidDirCharactersRegex));
  static const QRegularExpression regex_problematic_characters(QLatin1String(kProblematicCharactersRegex), QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression regex_control_characters(u"[\\x00-\\x1F]"_s);

  // Playlists can have the same name, use a unique filename for each, so they don't overwrite each other.
  // Compared case and normalization insensitive, since the filesystem might be, for example "é" can be one or two characters.
  const auto filename_key = [](const QString &filename) { return filename.normalized(QString::NormalizationForm_C).toCaseFolded(); };
  QSet<QString> filename_keys;

  // Most filesystems limit a filename to 255 bytes, or 255 UTF-16 characters, which a UTF-8 length of 255 bytes is also within.
  // Shorten the name, leaving room for the extension and the number added to make it unique, without splitting a surrogate pair.
  constexpr qsizetype kMaxFilenameBytes = 255;
  const qsizetype extension_bytes = 1 + extension.toUtf8().size();
  const auto shorten_filename = [](const QString &filename, const qsizetype max_bytes) {
    qsizetype bytes = 0;
    qsizetype i = 0;
    while (i < filename.size()) {
      const char16_t c = filename.at(i).unicode();
      const bool surrogate_pair = QChar::isHighSurrogate(c) && i + 1 < filename.size() && filename.at(i + 1).isLowSurrogate();
      const qsizetype char_bytes = surrogate_pair ? 4 : c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
      if (bytes + char_bytes > max_bytes) break;
      bytes += char_bytes;
      i += surrogate_pair ? 2 : 1;
    }
    return filename.left(i).trimmed();
  };

  struct PlaylistFile {
    int id;
    QString name;
    QString filepath;
  };
  QList<PlaylistFile> playlist_files;
  playlist_files.reserve(playlists_.count());
  QStringList existing_filenames;
  for (QMap<int, Data>::const_iterator it = playlists_.constBegin(); it != playlists_.constEnd(); ++it) {
    const Data &data = *it;

    // The playlist name can contain characters that are not valid in a filename, a "/" would point to a directory that doesn't exist.
    QString filename = data.name;
    filename.remove(regex_invalid_dir_characters).remove(regex_problematic_characters).remove(regex_control_characters);
    filename = Utilities::RemoveInvalidFilenamePrefix(filename).trimmed();
    if (filename.isEmpty()) {
      filename = tr("Playlist");
    }
    // Windows doesn't allow device names as filenames, also not with an extension, so "CON.m3u" can't be created, an underscore is added after the device name, like "CON_".
    // Done on all platforms, since the playlists can be copied to Windows.
    if (Utilities::IsWindowsReservedFilename(filename)) {
      const qsizetype dot = filename.indexOf(u'.');
      filename.insert(dot == -1 ? filename.size() : dot, u'_');
    }

    QString unique_filename = shorten_filename(filename, kMaxFilenameBytes - extension_bytes);
    for (int i = 2; filename_keys.contains(filename_key(unique_filename)); ++i) {
      const QString suffix = QStringLiteral(" (%1)").arg(i);
      unique_filename = shorten_filename(filename, kMaxFilenameBytes - extension_bytes - suffix.size()) + suffix;
    }
    filename_keys << filename_key(unique_filename);

    const QString filepath = path + QLatin1Char('/') + unique_filename + QLatin1Char('.') + extension;
    playlist_files << PlaylistFile{ it.key(), data.name, filepath };
    const QFileInfo fileinfo(filepath);
    if (fileinfo.exists()) existing_filenames << fileinfo.fileName();
  }

  if (!existing_filenames.isEmpty()) {
    const int count = static_cast<int>(existing_filenames.count());
    const QString text = count == 1 ? tr("%1 already exists. Do you want to replace it?").arg(existing_filenames.first()) : tr("%n files already exist. Do you want to replace them?", "", count);
    QMessageBox message_box(QMessageBox::Question, tr("Save playlists"), text, QMessageBox::Yes | QMessageBox::No, playlist_container_);
    message_box.setDefaultButton(QMessageBox::No);
    if (count > 1) message_box.setDetailedText(existing_filenames.join(u'\n'));
    if (message_box.exec() != QMessageBox::Yes) return;
  }

  for (const PlaylistFile &playlist_file : std::as_const(playlist_files)) {
    // The playlist can have been closed while the question was shown.
    if (!playlists_.contains(playlist_file.id)) continue;
    Save(playlist_file.id, playlist_file.name, playlist_file.filepath, path_type);
  }

}

// Returns the rows of the playlist for the rows of the filter, which stay valid when the filter changes.
QList<QPersistentModelIndex> PlaylistManager::SourceIndexes(Playlist *playlist, const QModelIndexList &proxy_indexes) {

  QList<QPersistentModelIndex> source_indexes;
  source_indexes.reserve(proxy_indexes.count());
  for (const QModelIndex &proxy_index : proxy_indexes) {
    source_indexes << QPersistentModelIndex(playlist->filter()->mapToSource(proxy_index));
  }
  return source_indexes;

}

// Returns the playlist the index belongs to, which is not necessarily the current playlist when a reply arrives, or nullptr when the row or the playlist was removed.
Playlist *PlaylistManager::PlaylistOfIndex(const QPersistentModelIndex &idx) {

  if (!idx.isValid()) return nullptr;
  return qobject_cast<Playlist*>(const_cast<QAbstractItemModel*>(idx.model()));

}
