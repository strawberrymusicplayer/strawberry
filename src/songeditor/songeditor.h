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

#ifndef SONGEDITOR_H
#define SONGEDITOR_H

#include "config.h"

#include <atomic>

#include <QtGlobal>
#include <QObject>
#include <QAbstractItemModel>
#include <QDialog>
#include <QFuture>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QList>
#include <QMap>
#include <QHash>
#include <QSet>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "covermanager/confirmedcoverfiles.h"
#include "tagger/taggerclient.h"
#include "playlist/playlistitem.h"
#include "covermanager/albumcoverimageresult.h"
#include "lyrics/lyricssearchresult.h"
#include "lyricssearchtype.h"

class QWidget;
class QLabel;
class QAbstractButton;
class QPushButton;
class QComboBox;
class QListWidget;
class QTabWidget;
class QDialogButtonBox;
class QShowEvent;
class QHideEvent;

class CollectionBackend;
class LyricsProviders;
class LyricsFetcher;
class LyricsSearchDialog;
class BusyIndicator;
class LyricsTab;

class SongEditor : public QDialog {
  Q_OBJECT

 public:
  explicit SongEditor(const SharedPtr<TaggerClient> tagger_client,
                      const SharedPtr<CollectionBackend> collection_backend,
                      const SharedPtr<LyricsProviders> lyrics_providers,
                      QWidget *parent = nullptr);
  ~SongEditor() override;

  bool SetSongs(const SongList &songs, const PlaylistItemPtrList &items = PlaylistItemPtrList());

  PlaylistItemPtrList playlist_items() const;
  SongList songs() const;
  SongList original_songs() const;
  void accept() override;

 Q_SIGNALS:
  void Error(const QString &message);
  void PendingSongsSet();

 protected:
  quint64 songs_generation() const { return songs_generation_; }

  enum class UpdateCoverAction {
    None = 0,
    Clear,
    Unset,
    Delete,
    New
  };
  struct Data {
    explicit Data(const Song &song = Song(), const qsizetype index = -1) : original_(song), current_(song), cover_action_(UpdateCoverAction::None), stored_lyrics_storage_type_(song.lyrics_storage_type()), stored_synced_lyrics_storage_type_(song.synced_lyrics_storage_type()), index_(index) {}

    static QVariant value(const Song &song, const QString &id);
    QVariant original_value(const QString &id) const { return value(original_, id); }
    QVariant current_value(const QString &id) const { return value(current_, id); }

    void set_value(const QString &id, const QVariant &value);

    Song original_;
    Song current_;
    UpdateCoverAction cover_action_;
    ConfirmedCoverFiles cover_delete_confirmed_files_;
    AlbumCoverImageResult cover_result_;
    Song::StorageType stored_lyrics_storage_type_;
    Song::StorageType stored_synced_lyrics_storage_type_;
    qsizetype index_;
  };

  void InitSongEditor(QListWidget *song_list, QTabWidget *tab_widget, QDialogButtonBox *button_box, BusyIndicator *loading_indicator);

  virtual QString SettingsGroup() const = 0;
  virtual void Save() = 0;
  virtual void UpdateSelection(const QModelIndexList &indexes) { Q_UNUSED(indexes) }
  virtual void LoadingChanged(const bool loading) { Q_UNUSED(loading) }
  virtual void NoSongs() {}

  void showEvent(QShowEvent *e) override;
  void hideEvent(QHideEvent *e) override;

  QModelIndexList SelectedIndexes() const;
  void SelectionChanged();
  void UpdateUI(const QModelIndexList &indexes);

  void PrepareLyricsForSave(Data &tag_data, bool &lyrics_changed, bool &synced_lyrics_changed);
  void SaveLyricsData(const int row, const bool lyrics_changed, const bool synced_lyrics_changed);
  void RevertLyrics(const int row, const bool lyrics, const bool synced_lyrics);
  void SongSaveFinished(const bool success, const QString &error, const QString &filename, const Song &song, const Song &song_lyrics_not_in_tags);
  void SaveDataFinished();

  static bool StorageTypeAvailable(const Song &song, const Song::StorageType storage_type, const bool synced);
  static bool LyricsStorageAvailable(const Song &song, const bool synced);

  static const char kTagsDifferentHintText[];

  const SharedPtr<TaggerClient> tagger_client_;
  const SharedPtr<CollectionBackend> collection_backend_;

  QList<Data> data_;
  bool ignore_edits_;
  int save_tag_pending_;
  QMap<int, Song> collection_songs_;
  QMap<int, Song> previous_collection_songs_;
  QMap<int, Song> collection_lyrics_songs_;
  QMap<int, Song> collection_synced_lyrics_songs_;

 private Q_SLOTS:
  void SetSongsFinished();
  void SetPendingSongs(const QMap<int, Song> &saved_collection_songs = QMap<int, Song>());
  void ClearPendingSongs();
  void FieldValueEdited();
  void ResetField();
  void ButtonClicked(QAbstractButton *button);
  void PreviousSong();
  void NextSong();
  void FetchLyrics();
  void UpdateLyrics(const quint64 id, const LyricsSearchResult &result);
  void SearchLyrics();
  void SetLyricsSearchType(const int index);
  void LyricsStorageChanged(const int index);
  void SyncedLyricsStorageChanged(const int index);
  void CancelFetchLyrics();

 private:
  struct FieldData {
    explicit FieldData(QLabel *label = nullptr, QWidget *editor = nullptr, const QString &id = QString())
        : label_(label), editor_(editor), id_(id) {}

    QLabel *label_;
    QWidget *editor_;
    QString id_;
  };

  bool DoesValueVary(const QModelIndexList &sel, const QString &id) const;
  bool IsValueModified(const QModelIndexList &sel, const QString &id) const;

  void InitFieldValue(const FieldData &field, const QModelIndexList &sel);
  void UpdateFieldValue(const FieldData &field, const QModelIndexList &sel);
  void UpdateModifiedField(const FieldData &field, const QModelIndexList &sel);
  void ResetFieldValue(const FieldData &field, const QModelIndexList &sel);

  bool SetLoading(const QString &message);
  void SetSongListVisibility(bool visible);

  QList<Data> LoadData(const SongList &songs) const;

  void SetFieldValue(const int row, const QString &id, const QString &value);
  void UpdateLyricsFetchStatus();
  void SetLyricsFetchStatus(const QString &text);
  void UpdateLyricsSearchControls(const QModelIndexList &indexes);
  void CancelFetchLyricsForSong(const int row, const bool synced);

  static void SetAvailableStorageTypes(Song &song, const bool save_lyrics_to_tags);
  void UpdateStorageComboBox(QComboBox *combobox, const Data &tag_data, const bool synced);
  void StorageComboBoxChanged(QComboBox *combobox, const int index, const bool synced);
  static bool SaveSyncedLyricsToLrcFile(Song &song);
  void SaveLyricsTags(const int row, const QString &filename, const Song &song, const bool lyrics_changed, const bool synced_lyrics_changed, const bool write_lyrics_tag, const bool write_synced_lyrics_tag, const bool lyrics_tag_written = false);
  void SaveLyricsTagsFinished(const int row, const bool success, const QString &error, const QString &filename, const Song &song, const bool lyrics_changed, const bool synced_lyrics_changed, const bool lyrics_tag_written);
  void AddCollectionLyricsSong(const Song &song, const bool lyrics_changed, const bool synced_lyrics_changed);

 private:
  QListWidget *song_list_;
  QTabWidget *tab_widget_;
  QDialogButtonBox *button_box_;
  BusyIndicator *loading_indicator_;
  LyricsTab *lyrics_tab_;
  LyricsTab *synced_lyrics_tab_;
  QPushButton *previous_button_;
  QPushButton *next_button_;

  LyricsFetcher *lyrics_fetcher_;
  LyricsSearchDialog *lyrics_search_dialog_;

  bool loading_;

  PlaylistItemPtrList playlist_items_;
  bool songs_pending_;
  SongList pending_songs_;
  PlaylistItemPtrList pending_playlist_items_;
  QList<FieldData> fields_;

  struct LyricsRequest {
    int row;
    bool synced;
  };
  QHash<quint64, LyricsRequest> lyrics_requests_;
  int lyrics_requests_count_;
  QSet<int> lyrics_rows_searched_;
  QSet<int> lyrics_rows_found_;
  LyricsSearchType lyrics_search_type_;
  quint64 songs_generation_;

  bool save_lyrics_to_tags_;

  QFuture<QList<Data>> load_future_;
  std::atomic<bool> stop_loading_;
};

#endif  // SONGEDITOR_H
