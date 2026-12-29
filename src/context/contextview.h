/*
 * Strawberry Music Player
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

#ifndef CONTEXTVIEW_H
#define CONTEXTVIEW_H

#include "config.h"

#include <optional>

#include <QtGlobal>
#include <QObject>
#include <QWidget>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTextCharFormat>
#include <QImage>
#include <QPointer>
#include <QColor>
#include <QPoint>
#include <QElapsedTimer>
#include <QAction>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "lyrics/lyricssearchresult.h"
#include "lyrics/lyricstranslationstorage.h"
#include "utilities/lrcutils.h"
#include "contextalbum.h"

class QMenu;
class QLabel;
class QStackedWidget;
class QVBoxLayout;
class QGridLayout;
class QScrollArea;
class QSpacerItem;
class QContextMenuEvent;
class QShowEvent;
class QHideEvent;
class QTimer;
class QPropertyAnimation;
class QDragEnterEvent;
class QDropEvent;
class QPoint;

class ResizableTextEdit;
class CollectionView;
class AlbumCoverChoiceController;
class LyricsProviders;
class LyricsFetcher;
class LyricsTranslationClient;
class NetworkAccessManager;
class TaggerClient;
class Settings;
class Player;

class ContextView : public QWidget {
  Q_OBJECT

 public:
  explicit ContextView(QWidget *parent = nullptr);

  void Init(CollectionView *collectionview, AlbumCoverChoiceController *album_cover_choice_controller, SharedPtr<Player> player, SharedPtr<LyricsProviders> lyrics_providers, SharedPtr<NetworkAccessManager> network, SharedPtr<TaggerClient> tagger_client);

  ContextAlbum *album_widget() const { return widget_album_; }
  bool album_enabled() const { return action_show_album_->isChecked(); }

 protected:
  bool eventFilter(QObject *watched, QEvent *event) override;
  void showEvent(QShowEvent *e) override;
  void changeEvent(QEvent *e) override;
  void hideEvent(QHideEvent *e) override;
  void dragEnterEvent(QDragEnterEvent *e) override;
  void dropEvent(QDropEvent *e) override;
  void contextMenuEvent(QContextMenuEvent *e) override;

 private:
  void AddActions();
  static QString LyricsProviderText(const QString &provider);
  static QString DataLabelText(const int value, const QString &suffix);
  static void SetDataLabel(QLabel *title_label, QLabel *label, const QString &text);
  void NoSong();
  void SetSong();
  void UpdateSong(const Song &song);
  void ResetSong();
  void SearchLyrics();
  void SetLyricsText();
  // Parsed synchronized lyrics, cached so they are only parsed again when they change.
  struct ParsedSyncedLyrics {
    QString synced_lyrics;
    std::optional<Utilities::LRCLines> lrc_lines = Utilities::LRCLines();
  };
  static const std::optional<Utilities::LRCLines> &ParseSyncedLyrics(ParsedSyncedLyrics &parsed_synced_lyrics, const QString &synced_lyrics);
  void SetSyncedLyricsText(const QString &provider);
  void SetSyncedLyricsLineFormat(const qsizetype line, const bool active);
  qint64 SyncedLyricsPositionMsec() const;
  qsizetype SyncedLyricsLine(const qint64 position_msec) const;
  void UpdateSyncedLyricsLine(const qint64 position_msec);
  void UpdateFonts();
  // Sets the lines which are shown and can be translated, and shows or starts the translation.
  void SetLyricsLines(const QStringList &lines);
  LyricsTranslationStorage::Lyrics LyricsToTranslate() const;
  void TranslateLyrics();
  void ClearTranslation();
  void ShowTranslation();
  // The settings for the style of a kind of lyrics line.
  struct LyricsStyleSettings {
    const char *custom_font;
    const char *font;
    const char *font_size;
    const char *bold;
    const char *italic;
    const char *underline;
    const char *system_color;
    const char *color;
    const char *album_cover_color;
    bool default_bold;
    bool default_italic;
  };
  QTextCharFormat LyricsStyleFormat(const Settings &s, const LyricsStyleSettings &style, const QFont &default_font) const;
  // Loads the formats of the lyrics lines, the settings need to be in the context group.
  void LoadLyricsFormats(const Settings &s);
  // Updates the shown lyrics when the color of the album cover or the background it needs to be readable on was changed.
  void UpdateLyricsFormats();
  // Scrolls after the layout is updated for the changed lines.
  void ScheduleScrollToSyncedLyricsLine();
  void ScheduleScrollToSyncedLyricsLine(const int delay_msec);
  void ScrollToSyncedLyricsLine();
  struct LyricsClick {
    QPoint position;
    qsizetype line;
  };
  std::optional<qsizetype> SyncedLyricsLineAt(const QPoint position) const;
  void CancelLyricsClick();
  std::optional<quint64> SyncedLyricsSeekPosition(const qsizetype line) const;
  void UpdateLyricsCursor(const QPoint position);
  void SeekToSyncedLyricsLine(const qsizetype line);
  // Disables seeking to a line from the lyrics menu which is open, the line was for the song or the lyrics which were shown when the menu was opened.
  void DisableSeekToLine();

 Q_SIGNALS:
  void AlbumEnabledChanged();
  void SaveLyrics(const Song &song, const QString &lyrics, const QString &synced_lyrics);
  // Opens the lyrics editor for the song.
  void EditLyrics(const Song &song);

 private Q_SLOTS:
  void ActionShowAlbum();
  void ActionShowData();
  void ActionShowLyrics();
  void ActionSearchLyrics();
  void ActionEditLyrics();
  void LyricsContextMenu(const QPoint pos);
  void UpdateNoSong();
  void FadeStopFinished();
  void UpdateLyrics(const quint64 id, const LyricsSearchResult &result);
  void UpdateSyncedLyricsPosition();
  void TranslationFinished(const quint64 id, const QStringList &translated_lines, const QString &error);

 public Q_SLOTS:
  void ReloadSettings();
  void Playing();
  void Paused();
  void Stopped();
  void Seeked(const qint64 microseconds);
  void SongChanged(const Song &song);
  void AlbumCoverLoaded(const Song &song, const QImage &image);
  // The color of the album cover of the playing song, invalid when there is none.
  void SetAlbumCoverColor(const QColor &color);

 private:
  CollectionView *collectionview_;
  AlbumCoverChoiceController *album_cover_choice_controller_;
  SharedPtr<Player> player_;
  LyricsFetcher *lyrics_fetcher_;
  LyricsTranslationClient *lyrics_translation_client_;
  QTimer *timer_synced_lyrics_;
  QTimer *timer_scroll_;
  QPropertyAnimation *animation_scroll_;
  // Started when the user scrolls, so the view does not scroll away from what the user is looking at.
  QElapsedTimer elapsed_manual_scroll_;
  bool synced_lyrics_scroll_;
  std::optional<LyricsClick> lyrics_click_;
  Qt::CursorShape lyrics_cursor_shape_ = Qt::IBeamCursor;

  QMenu *menu_options_;
  QAction *action_show_album_;
  QAction *action_show_data_;
  QAction *action_show_lyrics_;
  QAction *action_search_lyrics_;
  // The menu while a song is playing.
  QMenu *menu_playing_;
  QAction *action_edit_lyrics_;
  // The action of the lyrics menu which is open, it's deleted with the menu.
  QPointer<QAction> action_seek_to_line_;

  QVBoxLayout *layout_container_;
  QWidget *widget_scrollarea_;
  QVBoxLayout *layout_scrollarea_;
  QScrollArea *scrollarea_;
  ResizableTextEdit *textedit_top_;
  ContextAlbum *widget_album_;
  QStackedWidget *widget_stacked_;
  QWidget *widget_stop_;
  QWidget *widget_play_;
  QVBoxLayout *layout_stop_;
  QVBoxLayout *layout_play_;
  QLabel *label_stop_summary_;
  QWidget *widget_play_data_;
  QGridLayout *layout_play_data_;
  ResizableTextEdit *textedit_play_lyrics_;

  QSpacerItem *spacer_play_data_;

  QLabel *label_filetype_title_;
  QLabel *label_length_title_;
  QLabel *label_samplerate_title_;
  QLabel *label_bitdepth_title_;
  QLabel *label_bitrate_title_;

  QLabel *label_filetype_;
  QLabel *label_length_;
  QLabel *label_samplerate_;
  QLabel *label_bitdepth_;
  QLabel *label_bitrate_;

  Song song_playing_;
  Song song_prev_;
  QImage image_original_;
  bool lyrics_tried_;
  qint64 lyrics_id_;
  QString lyrics_;
  QString synced_lyrics_;
  QString fetched_lyrics_;
  QString fetched_synced_lyrics_;
  QString fetched_lyrics_provider_;
  QString synced_lyrics_shown_;
  bool synced_lyrics_enabled_;
  bool synced_lyrics_click_to_seek_;
  // The format of the currently playing synchronized lyrics line.
  QTextCharFormat synced_lyrics_format_;
  Utilities::LRCLines synced_lyrics_lines_;
  qsizetype synced_lyrics_line_;
  qint64 synced_lyrics_offset_msec_;
  // The lines in the lyrics text, one for each block from the first block.
  QStringList lyrics_lines_;
  // The lyrics the translation below is for.
  LyricsTranslationStorage::Lyrics translation_source_;
  QStringList translated_lines_;
  QString translation_error_;
  std::optional<quint64> translation_id_;
  // Whether the translation or the error is already in the lyrics text.
  bool translation_shown_ = false;
  QTextCharFormat translated_lyrics_format_;
  // The format of the translation of the currently playing synchronized lyrics line.
  QTextCharFormat current_translated_lyrics_format_;
  QColor album_cover_color_;
  ParsedSyncedLyrics parsed_tag_synced_lyrics_;
  ParsedSyncedLyrics parsed_fetched_synced_lyrics_;
  QString title_fmt_;
  QString summary_fmt_;
  QFont font_headline_;
  QFont font_normal_;
  QFont font_nosong_;

  QList<QLabel*> labels_play_;
  QList<ResizableTextEdit*> textedit_play_;
  QList<QLabel*> labels_play_data_;
  QList<QLabel*> labels_play_all_;
};

#endif  // CONTEXTVIEW_H
