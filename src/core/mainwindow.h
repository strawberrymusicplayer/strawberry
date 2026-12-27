/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2013-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include "config.h"


#include <QtGlobal>
#include <QObject>
#include <QWidget>
#include <QMainWindow>
#include <QSystemTrayIcon>
#include <QSortFilterProxyModel>
#include <QAbstractItemModel>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QMenu>
#include <QAction>
#include <QPoint>
#include <QMimeData>
#include <QList>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QImage>
#include <QTimer>
#include <QtEvents>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "includes/lazy.h"
#include "core/platforminterface.h"
#include "core/song.h"
#include "core/commandlineoptions.h"
#include "tagreader/tagreaderclient.h"
#include "osd/osdbase.h"
#include "playlist/playlist.h"
#include "playlist/playlistitem.h"
#include "settings/settingsdialog.h"
#include "constants/behavioursettings.h"
#include "covermanager/albumcoverloaderresult.h"
#include "covermanager/albumcoverimageresult.h"

class AboutDialog;
class Appearance;
class Console;
class AlbumCoverManager;
class Application;
class ContextView;
class CollectionViewContainer;
class CollectionFilter;
class AlbumCoverChoiceController;
class CommandlineOptions;
class DeviceViewContainer;
class SongEditor;
class TagEditor;
class LyricsEditor;
class Equalizer;
class ErrorDialog;
class FileView;
class GlobalShortcutsManager;
class MimeData;
class OrganizeDialog;
class PlaylistListContainer;
class QueueView;
class SystemTrayIcon;
#ifdef HAVE_TAGFETCHER
class TagFetcher;
#endif
class TrackSelectionDialog;
class TranscodeDialog;
class Ui_MainWindow;
class StreamingLibraryView;
class StreamingFavoritesView;
class SmartPlaylistsViewContainer;
#ifdef Q_OS_ANDROID
class QStackedWidget;
class QToolButton;
class AlarmClock;
class AlarmPlayer;
class AlarmClockPage;
class ClockPage;
class AndroidOutputPage;
#endif
#ifdef Q_OS_WIN32
class Windows7ThumbBar;
#endif
#ifdef _MSC_VER
class WinSystemMediaTransportControls;
#endif
class AddStreamDialog;
class RadioViewContainer;
#if QT_CONFIG(sessionmanager)
class QSessionManager;
#endif

#ifdef HAVE_DISCORD_RPC
class DiscordRichPresence;
#endif

class MainWindow : public QMainWindow, public PlatformInterface {
  Q_OBJECT

 public:
  explicit MainWindow(Application *app,
                      SharedPtr<SystemTrayIcon> systemtrayicon,
                      OSDBase *osd,
#ifdef HAVE_DISCORD_RPC
                      DiscordRichPresence *discord_rich_presence,
#endif
                      const CommandlineOptions &options,
                      const QString &default_style,
                      QWidget *parent = nullptr);
  ~MainWindow() override;

  void SetHiddenInTray(const bool hidden);
  void CommandlineOptionsReceived(const CommandlineOptions &options);

 protected:
  void hideEvent(QHideEvent *e) override;
  void closeEvent(QCloseEvent *e) override;
  void changeEvent(QEvent *e) override;
  void keyPressEvent(QKeyEvent *e) override;
#ifdef Q_OS_WIN32
  bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;
#endif

  // PlatformInterface
  void Activate() override;
  bool LoadUrl(const QString &url) override;

 Q_SIGNALS:
  void AlbumCoverReady(const Song &song, const QImage &image);
  void SearchCoverInProgress();
  // Signals that stop playing after track was toggled.
  void StopAfterToggled(const bool stop);

  void AuthorizationUrlReceived(const QUrl &url);

 private Q_SLOTS:
  void PlaylistsLoaded();

  void FilePathChanged(const QString &path);

  void MediaStopped();
  void MediaPaused();
  void MediaPlaying();
  void TrackSkipped(PlaylistItemPtr item);
  void ForceShowOSD(const Song &song, const bool toggle);

  void PlaylistMenuHidden();
  void ShowPlaylistContextMenu(const QPoint global_pos, const QModelIndex &index);
  void PlaylistCurrentChanged(const QModelIndex &current);
  void PlaylistViewSelectionModelChanged();
  void PlaylistPlay();
  void PlaylistStopAfter();
  void PlaylistQueue();
  void PlaylistQueuePlayNext();
  void PlaylistSkip();
  void PlaylistRemoveCurrent();
  void PlaylistEditFinished(const int playlist_id, const QModelIndex &idx);
  void PlaylistClearCurrent();
  void RescanSongs();
  void EditTracks();
  void TagEditorAccepted();
  void EditLyrics();
  void EditSongLyrics(const Song &song);
  void LyricsEditorAccepted();
  void RenumberTracks();
  void SelectionSetValue();
  void EditValue();
  void AutoCompleteTags();
  void AutoCompleteTagsAccepted();
  void PlaylistUndoRedoChanged(QAction *undo, QAction *redo);
  void AddFilesToTranscoder();

  void PlaylistCopyToCollection();
  void PlaylistMoveToCollection();
  void PlaylistCopyToDevice();
  void PlaylistOrganizeSelected(const bool copy);
  void PlaylistOpenInBrowser();
  void PlaylistCopyUrl();
  void ShowInCollection();

  void ChangeCollectionFilterMode(QAction *action);

  void PlayIndex(const QModelIndex &idx, Playlist::AutoScroll autoscroll);
  void PlaylistDoubleClick(const QModelIndex &idx);
  void StopAfterCurrent();

  void SongChanged(const Song &song);
  void MuteChanged(const bool mute);

  void CopyFilesToCollection(const QList<QUrl> &urls);
  void MoveFilesToCollection(const QList<QUrl> &urls);
  void CopyFilesToDevice(const QList<QUrl> &urls);
  void EditFileTags(const QList<QUrl> &urls);

  void AddToPlaylist(QMimeData *q_mimedata);
  void AddToPlaylistFromAction(QAction *action);

  void VolumeWheelEvent(const int delta);
  void ToggleShowHide();
  void ToggleHide();

  void Seeked(const qint64 microseconds);
  void UpdateTrackPosition();
  void UpdateTrackSliderPosition();

  void TaskCountChanged(const int count);

  void OpenCollectionSettingsDialog();
  void OpenServiceSettingsDialog(const Song::Source source);

  void ReloadSettings();
  void ReloadAllSettings();
  void RefreshStyleSheet();
  void SetHiddenInTray() { SetHiddenInTray(true); }

  void AddFile();
  void AddFolder();
  void AddCDTracks();
  void AddStream();
  void AddStreamAccepted();

  void PlayingWidgetPositionChanged(const bool above_status_bar);


  void ShowCoverManager();
  void ShowEqualizer();

  void ShowAboutDialog();
  void ShowErrorDialog(const QString &message);
  void CheckShowErrorDialog();
  void ShowTranscodeDialog();
  SettingsDialog *CreateSettingsDialog();
  TagEditor *CreateTagEditor();
  LyricsEditor *CreateLyricsEditor();
  // Gets the selected songs in the current playlist which can be edited, returns false when there are none.
  bool GetSelectedPlaylistSongs(SongList *songs, PlaylistItemPtrList *items) const;
  // Updates the playlist items of the songs saved by the tag editor or the lyrics editor.
  void UpdateEditedPlaylistItems(SongEditor *song_editor, Playlist *playlist);
  void OpenSettingsDialog();
  void OpenSettingsDialogAtPage(const SettingsDialog::Page page);

  void TabSwitched();
  void ToggleSidebar(const bool checked);
  void ToggleSearchCoverAuto(const bool checked);
  void SaveGeometry();

  void DoExit();

  void HandleNotificationPreview(const OSDSettings::Type type, const QString &line1, const QString &line2);

  void ShowConsole();

  void LoadCoverFromFile();
  void SaveCoverToFile();
  void LoadCoverFromURL();
  void SearchForCover();
  void UnsetCover();
  void ClearCover();
  void DeleteCover();
  void ShowCover();
  void SearchCoverAutomatically();
  void AlbumCoverLoaded(const Song &song, const AlbumCoverLoaderResult &result);

  void ScrobblingEnabledChanged(const bool value);
  void ScrobbleButtonVisibilityChanged(const bool value);
  void LoveButtonVisibilityChanged(const bool value);
  void SendNowPlaying();
  void Love();

  void ExitFinished();

  void PlaylistDelete();

  void FocusSearchField();

  void DeleteFilesFinished(const SongList &songs_with_errors, const QStringList &log);

  void FetchStreamingMetadata();
  void ProcessMetadataQueue();

 public Q_SLOTS:
  void CommandlineOptionsReceived(const QByteArray &string_options);
  void Raise();
  void Exit() override;
#if QT_CONFIG(sessionmanager)
  void CommitData(QSessionManager &manager);
#endif

 private:
  void SaveSettings();
#ifdef Q_OS_ANDROID
  // Implemented in mainwindow_android.cpp.
  void SetupAndroidLayout();
  QWidget *CreateAndroidToolsPage();
  // Opens the tool as a subpage of the Tools tab; tools without their own breadcrumb header get one.
  void ShowAndroidTool(QWidget *tool, const bool add_header);
  void ShowAndroidAlarmClock();
  void ShowAndroidClock();
  void ShowAndroidAlarmClockFromClock();
  void ShowAndroidOutput();
  QWidget *CreateAndroidSettingsTab();
  void SetupAndroidSettingsTab();
  void EmbedAndroidSettingsDialog(SettingsDialog *settings_dialog);
  void ShowAndroidSettingsDialog();
  void UpdateAndroidMuteButton(const bool mute);
  void ShowAndroidCurrentPlaylist();
  bool AndroidOpenedPlaylistIsDifferent() const;
  void UpdateAndroidPlayPause();
  void AndroidPlayPause();
  // Handles Back that no page consumed by returning one level within the current tab; returns false at the tab's root.
  bool AndroidBack();
#endif

  static void ApplyAddBehaviour(const BehaviourSettings::AddBehaviour b, MimeData *mimedata);
  void ApplyPlayBehaviour(const BehaviourSettings::PlayBehaviour b, MimeData *mimedata) const;

  void CheckFullRescanRevisions();

  void GetCoverAutomatically();

  void SetToggleScrobblingIcon(const bool value);

  bool IsActivePlaylistCurrentRow(const int row) const;
  QModelIndex PlaylistMenuIndex() const;

#ifdef HAVE_DBUS
  void UpdateTaskbarProgress(const bool visible, const double progress = 0);
#endif

 private:
  Ui_MainWindow *ui_;
#ifdef Q_OS_ANDROID
  QStackedWidget *android_playlist_pages_ = nullptr;
  QToolButton *android_mute_button_ = nullptr;
  QToolButton *android_output_button_ = nullptr;
  QWidget *android_settings_tab_ = nullptr;
  QStackedWidget *android_tools_pages_ = nullptr;
  QWidget *android_tools_list_ = nullptr;
  QPointer<QWidget> android_current_tool_;
  bool android_alarm_clock_from_clock_ = false;
  AlarmClock *android_alarm_clock_ = nullptr;
  AlarmPlayer *android_alarm_player_ = nullptr;
  QPointer<AlarmClockPage> android_alarm_clock_page_;
  QPointer<ClockPage> android_clock_page_;
  QPointer<AndroidOutputPage> android_output_page_;
  QPointer<QWidget> android_output_previous_tab_;
  QPointer<QWidget> android_previous_tab_;
  bool android_settings_overview_on_open_ = true;
#endif
#ifdef Q_OS_WIN32
  Windows7ThumbBar *thumbbar_;
#endif
#ifdef _MSC_VER
  WinSystemMediaTransportControls *smtc_;
#endif

  Application *app_;
  SharedPtr<Appearance> appearance_;
  SharedPtr<SystemTrayIcon> systemtrayicon_;
  OSDBase *osd_;
#ifdef HAVE_DISCORD_RPC
  DiscordRichPresence *discord_rich_presence_;
#endif
  Lazy<ErrorDialog> error_dialog_;
  Lazy<AboutDialog> about_dialog_;
  Lazy<Console> console_;
  Lazy<TagEditor> tag_editor_;
  QPointer<Playlist> tag_editor_playlist_;
  // The playlist of the songs set while the dialog was loading or saving the previous songs.
  QPointer<Playlist> tag_editor_pending_playlist_;
  Lazy<LyricsEditor> lyrics_editor_;
  QPointer<Playlist> lyrics_editor_playlist_;
  // The playlist of the songs set while the lyrics editor was loading or saving the previous songs.
  QPointer<Playlist> lyrics_editor_pending_playlist_;
  AlbumCoverChoiceController *album_cover_choice_controller_;

  GlobalShortcutsManager *globalshortcuts_manager_;

  ContextView *context_view_;
  CollectionViewContainer *collection_view_;
  FileView *file_view_;
  DeviceViewContainer *device_view_;
  PlaylistListContainer *playlist_list_;
  QueueView *queue_view_;

  Lazy<SettingsDialog> settings_dialog_;
  Lazy<AlbumCoverManager> cover_manager_;
  SharedPtr<Equalizer> equalizer_;
  Lazy<OrganizeDialog> organize_dialog_;
  Lazy<TranscodeDialog> transcode_dialog_;
  Lazy<AddStreamDialog> add_stream_dialog_;

#ifdef HAVE_TAGFETCHER
  ScopedPtr<TagFetcher> tag_fetcher_;
#endif
  ScopedPtr<TrackSelectionDialog> track_selection_dialog_;
  PlaylistItemPtrList autocomplete_tag_items_;

  SmartPlaylistsViewContainer *smartplaylists_view_;

#ifdef HAVE_SUBSONIC
  StreamingLibraryView *subsonic_view_;
#endif
#ifdef HAVE_TIDAL
  StreamingFavoritesView *tidal_view_;
#endif
#ifdef HAVE_SPOTIFY
  StreamingFavoritesView *spotify_view_;
#endif
#ifdef HAVE_QOBUZ
  StreamingFavoritesView *qobuz_view_;
#endif
#ifdef HAVE_PLEX
  StreamingLibraryView *plex_view_;
#endif
#ifdef HAVE_JELLYFIN
  StreamingFavoritesView *jellyfin_view_;
#endif

  RadioViewContainer *radio_view_;

  QAction *collection_show_all_;
  QAction *collection_show_duplicates_;
  QAction *collection_show_untagged_;

  QMenu *playlist_menu_;
  QAction *playlist_play_pause_;
  QAction *playlist_stop_after_;
  QAction *playlist_undoredo_;
  QAction *playlist_copy_url_;
  QAction *playlist_show_in_collection_;
  QAction *playlist_copy_to_collection_;
  QAction *playlist_move_to_collection_;
  QAction *playlist_open_in_browser_;
  QAction *playlist_organize_;
  QAction *playlist_copy_to_device_;
  QAction *playlist_delete_;
  QAction *playlist_queue_;
  QAction *playlist_queue_play_next_;
  QAction *playlist_skip_;
  QAction *playlist_edit_lyrics_;
  QMenu *playlist_add_to_another_menu_;
  QList<QAction*> playlistitem_actions_;
  QAction *playlistitem_actions_separator_;
  QAction *playlist_rescan_songs_;
  QAction *playlist_fetch_metadata_;

  // Persistent, so it follows the row when rows change while the menu is open, like when a dynamic playlist removes the history.
  QPersistentModelIndex playlist_menu_index_;
  // Kept apart from the index, since the column of the index is lost when the row is removed while the menu is open, and it's set every time the menu is opened.
  int playlist_menu_column_;

  QTimer *track_position_timer_;
  QTimer *track_slider_timer_;
  QTimer *metadata_queue_timer_;

  bool keep_running_;
  bool playing_widget_;
#ifdef HAVE_DBUS
  bool taskbar_progress_;
#endif
  BehaviourSettings::AddBehaviour doubleclick_addmode_;
  BehaviourSettings::PlayBehaviour doubleclick_playmode_;
  BehaviourSettings::PlaylistAddBehaviour doubleclick_playlist_addmode_;
  BehaviourSettings::PlayBehaviour menu_playmode_;

  bool initialized_;
  bool was_maximized_;
  bool was_minimized_;

  Song song_;
  Song song_playing_;
  AlbumCoverImageResult album_cover_;
  bool exit_;
  int exit_count_;
  bool exit_started_;
  bool playlists_loaded_;
  bool delete_files_;
  QList<CommandlineOptions> pending_options_;

  class MetadataQueueEntry {
   public:
    Song::Source source;
    QString track_id;
    QPersistentModelIndex persistent_index;
  };
  QList<MetadataQueueEntry> metadata_queue_;
};

#endif  // MAINWINDOW_H
