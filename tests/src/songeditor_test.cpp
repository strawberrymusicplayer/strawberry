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

#include "config.h"

#include <memory>
#include <functional>

#include "gtest_include.h"
#include "test_utils.h"

#include <QCoreApplication>
#include <QThread>
#include <QThreadPool>
#include <QTabWidget>
#include <QLabel>
#include <QPushButton>
#include <QComboBox>
#include <QListWidget>
#include <QTimer>
#include <QTemporaryDir>
#include <QStandardPaths>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QList>
#include <QByteArray>
#include <QUrl>
#include <QString>
#include <QSignalSpy>
#include <QElapsedTimer>
#include <QAction>
#include <QImage>
#include <QColor>
#include <QMimeData>
#include <QDropEvent>
#include <QCheckBox>
#include <QScopeGuard>
#include <QDir>
#include <QStringList>
#include <QDialogButtonBox>

#include "includes/shared_ptr.h"
#include "constants/coverssettings.h"
#include "core/song.h"
#include "utilities/imageutils.h"
#include "tagger/taggerclient.h"
#include "tagger/savetagcoverdata.h"
#include "lyrics/lyricsprovider.h"
#include "lyrics/lyricsproviders.h"
#include "lyrics/lyricssearchrequest.h"
#include "lyrics/lyricssearchresult.h"
#include "widgets/lineedit.h"
#include "widgets/spinbox.h"
#include "widgets/textedit.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "settings/settings.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "network/networkaccessmanager.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/currentalbumcoverloader.h"
#include "covermanager/coverproviders.h"
#include "streaming/streamingservices.h"
#include "songeditor/tageditor.h"
#include "songeditor/lyricseditor.h"
#include "songeditor/lyricssearchtype.h"
#include "songeditor/lyricstab.h"
#include "covermanager/albumcoverchoicecontroller.h"
#include "utilities/coverutils.h"
#include "utilities/coveroptions.h"

#include "deleteconfirmationanswer.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

// clazy:excludeall=non-pod-global-static

namespace {

// Returns lyrics and synchronized lyrics without using the network.
class FakeLyricsProvider : public LyricsProvider {
 public:
  explicit FakeLyricsProvider(QObject *parent = nullptr) : LyricsProvider(u"Fake"_s, true, false, true, nullptr, parent) {}

 protected:
  void StartSearch(const int id, const LyricsSearchRequest &request) override {
    LyricsSearchResult result(u"Found lyrics"_s);
    result.synced_lyrics = u"[00:01.00]Found synced lyrics"_s;
    result.artist = request.artist;
    result.title = request.title;
    QTimer::singleShot(0, this, [this, id, result]() { Q_EMIT SearchFinished(id, LyricsSearchResults() << result); });
  }
};

class SongEditorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    tagger_client_ = SharedPtr<TaggerClient>(new TaggerClient(), [](TaggerClient *tagger_client) { tagger_client->deleteLater(); });
    tagger_client_thread_ = new QThread();
    tagger_client_->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();
    lyrics_providers_ = make_shared<LyricsProviders>();
    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<MemoryDatabase>(nullptr);
    collection_backend_ = make_shared<CollectionBackend>();
    collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  }

  void TearDown() override {
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_thread_;
  }

  // Copies the test MP3 file to the directory, and reads it.
  Song CreateSong(const QTemporaryDir &temp_dir, const QString &name = u"song.mp3"_s) const {
    const QString filename = temp_dir.filePath(name);
    if (!QFile::copy(u":/audio/strawberry.mp3"_s, filename)) return Song();
    QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser);
    Song song(Song::Source::LocalFile);
    if (!tagger_client_->ReadFileBlocking(filename, song).success()) return Song();
    return song;
  }

  // Drops the image on the cover of the tag editor with only the image, not the image data, like an image dropped from a browser.
  static void DropImageOnCover(TagEditor *editor, const QImage &image) {
    QMimeData mime_data;
    mime_data.setImageData(image);
    DropOnCover(editor, mime_data);
  }

  static void DropOnCover(TagEditor *editor, const QMimeData &mime_data) {
    QWidget *tags_art = editor->findChild<QWidget*>(u"tags_art"_s);
    ASSERT_NE(nullptr, tags_art);
    // The drop goes to the widget which accepted entering the drag.
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    QDragEnterEvent drag_enter_event(QPointF(1, 1), Qt::CopyAction, &mime_data, Qt::LeftButton, Qt::NoModifier);
#else
    QDragEnterEvent drag_enter_event(QPoint(1, 1), Qt::CopyAction, &mime_data, Qt::LeftButton, Qt::NoModifier);
#endif
    QCoreApplication::sendEvent(tags_art, &drag_enter_event);
    ASSERT_TRUE(drag_enter_event.isAccepted());
    QDropEvent drop_event(QPointF(1, 1), Qt::CopyAction, &mime_data, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(tags_art, &drop_event);
  }

  // Processes events until the condition is true, returns false on timeout.
  template <typename Condition>
  static bool WaitFor(Condition condition, const int timeout_msec = 10000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
      if (timer.elapsed() > timeout_msec) return false;
      QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    return true;
  }

  QThread *tagger_client_thread_ = nullptr;
  SharedPtr<TaggerClient> tagger_client_;
  SharedPtr<LyricsProviders> lyrics_providers_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> collection_backend_;
};

// The lyrics editor only has the lyrics tabs, and only saves the lyrics to the tags.
TEST_F(SongEditorTest, SavesOnlyLyricsToTags) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
  ASSERT_TRUE(song.IsEditable());
  const QString title = song.title();
  const QString artist = song.artist();

  LyricsEditor editor(tagger_client_, collection_backend_, lyrics_providers_);

  // The lyrics and synchronized lyrics tabs.
  QTabWidget *tab_widget = editor.findChild<QTabWidget*>(u"tab_widget"_s);
  ASSERT_NE(nullptr, tab_widget);
  EXPECT_EQ(2, tab_widget->count());

  ASSERT_TRUE(editor.SetSongs(SongList() << song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

  TextEdit *lyrics = editor.findChild<TextEdit*>(u"lyrics"_s);
  ASSERT_NE(nullptr, lyrics);
  ASSERT_TRUE(lyrics->isEnabled());
  lyrics->setPlainText(u"New lyrics"_s);
  EXPECT_EQ(u"New lyrics"_s, editor.songs().first().lyrics());

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  QSignalSpy spy_error(&editor, &SongEditor::Error);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_EQ(0, spy_error.count());

  Song saved_song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, saved_song).success());
  EXPECT_EQ(u"New lyrics"_s, saved_song.lyrics());
  EXPECT_EQ(title, saved_song.title());
  EXPECT_EQ(artist, saved_song.artist());

}

// The tag editor has the tags and the lyrics tabs, and saves both the tags and the lyrics.
TEST_F(SongEditorTest, TagEditorSavesTagsAndLyrics) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const Song song = CreateSong(temp_dir);
  ASSERT_TRUE(song.IsEditable());

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());

  // The summary, tags, lyrics and synchronized lyrics tabs.
  QTabWidget *tab_widget = editor.findChild<QTabWidget*>(u"tab_widget"_s);
  ASSERT_NE(nullptr, tab_widget);
  ASSERT_EQ(4, tab_widget->count());
  EXPECT_EQ(u"tab_summary"_s, tab_widget->widget(0)->objectName());
  EXPECT_EQ(u"tab_tags"_s, tab_widget->widget(1)->objectName());

  ASSERT_TRUE(editor.SetSongs(SongList() << song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

  LineEdit *title = editor.findChild<LineEdit*>(u"title"_s);
  TextEdit *lyrics = editor.findChild<TextEdit*>(u"lyrics"_s);
  ASSERT_NE(nullptr, title);
  ASSERT_NE(nullptr, lyrics);
  title->setText(u"New title"_s);
  lyrics->setPlainText(u"New lyrics"_s);

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  QSignalSpy spy_error(&editor, &SongEditor::Error);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_EQ(0, spy_error.count());

  Song saved_song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(song.url().toLocalFile(), saved_song).success());
  EXPECT_EQ(u"New title"_s, saved_song.title());
  EXPECT_EQ(u"New lyrics"_s, saved_song.lyrics());

  // The tag completers load their models from the collection backend in the background, wait for them before the backend is deleted.
  QThreadPool::globalInstance()->waitForDone();

}

// The explicit checkbox is partially checked for songs with different values, which are kept until it's changed, and is saved to the files of all the songs.
TEST_F(SongEditorTest, TagEditorSavesExplicit) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song explicit_song = CreateSong(temp_dir, u"explicit.mp3"_s);
  const Song song = CreateSong(temp_dir, u"song.mp3"_s);
  ASSERT_TRUE(explicit_song.IsEditable());
  ASSERT_TRUE(song.IsEditable());
  explicit_song.set_explicit(true);
  ASSERT_TRUE(tagger_client_->WriteFileBlocking(explicit_song.url().toLocalFile(), explicit_song, SaveTagsOption::Explicit).success());

  const auto is_explicit = [this](const Song &saved_song) {
    Song file_song(Song::Source::LocalFile);
    EXPECT_TRUE(tagger_client_->ReadFileBlocking(saved_song.url().toLocalFile(), file_song).success());
    return file_song.is_explicit();
  };

  const auto edit = [&](const std::function<void(QCheckBox*, TagEditor&)> &change) {
    SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
    TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
    ASSERT_TRUE(editor.SetSongs(SongList() << explicit_song << song));
    ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 2; }));
    QListWidget *song_list = editor.findChild<QListWidget*>(u"song_list"_s);
    QCheckBox *checkbox = editor.findChild<QCheckBox*>(u"explicit_content"_s);
    ASSERT_NE(nullptr, song_list);
    ASSERT_NE(nullptr, checkbox);
    song_list->selectAll();
    EXPECT_TRUE(checkbox->isEnabled());
    change(checkbox, editor);
    QSignalSpy spy_accepted(&editor, &QDialog::accepted);
    QSignalSpy spy_error(&editor, &SongEditor::Error);
    editor.accept();
    ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
    EXPECT_EQ(0, spy_error.count());
    QThreadPool::globalInstance()->waitForDone();
  };

  edit([](QCheckBox *checkbox, TagEditor &editor) {
    EXPECT_EQ(Qt::PartiallyChecked, checkbox->checkState());
    editor.findChild<LineEdit*>(u"album"_s)->setText(u"New album"_s);
  });
  EXPECT_TRUE(is_explicit(explicit_song));
  EXPECT_FALSE(is_explicit(song));

  edit([](QCheckBox *checkbox, TagEditor &editor) {
    Q_UNUSED(editor)
    checkbox->click();
    EXPECT_EQ(Qt::Checked, checkbox->checkState());
    checkbox->click();
    EXPECT_EQ(Qt::Unchecked, checkbox->checkState());
    checkbox->click();
    EXPECT_EQ(Qt::Checked, checkbox->checkState());
  });
  EXPECT_TRUE(is_explicit(explicit_song));
  EXPECT_TRUE(is_explicit(song));

  edit([](QCheckBox *checkbox, TagEditor &editor) {
    Q_UNUSED(editor)
    EXPECT_EQ(Qt::Checked, checkbox->checkState());
    checkbox->click();
  });
  EXPECT_FALSE(is_explicit(explicit_song));
  EXPECT_FALSE(is_explicit(song));

}

#ifdef HAVE_TAGFETCHER
// Regression test: a fetched tag result was only applied to the first row with the song, so when the song was in another row too, saving that row wrote the old values back.
TEST_F(SongEditorTest, TagEditorAppliesFetchedTagsToAllRowsWithSong) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const Song song = CreateSong(temp_dir);
  ASSERT_TRUE(song.IsEditable());

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());

  // The same song is in two rows, like a song which is twice in a playlist.
  ASSERT_TRUE(editor.SetSongs(SongList() << song << song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 2; }));
  // The track selection dialog of the tag fetcher has a song list with the same name.
  QListWidget *song_list = nullptr;
  const QList<QListWidget*> song_lists = editor.findChildren<QListWidget*>(u"song_list"_s);
  for (QListWidget *list : song_lists) {
    if (list->window() == &editor) song_list = list;
  }
  LineEdit *title = editor.findChild<LineEdit*>(u"title"_s);
  TextEdit *comment = editor.findChild<TextEdit*>(u"comment"_s);
  ASSERT_NE(nullptr, song_list);
  ASSERT_NE(nullptr, title);
  ASSERT_NE(nullptr, comment);
  ASSERT_EQ(2, song_list->count());
  song_list->setCurrentRow(1);
  ASSERT_EQ(1, song_list->currentRow());

  Song new_metadata = song;
  new_metadata.set_title(u"Fetched title"_s);
  new_metadata.set_artist(u"Fetched artist"_s);
  new_metadata.set_album(u"Fetched album"_s);
  new_metadata.set_track(7);
  new_metadata.set_year(2001);
  ASSERT_TRUE(QMetaObject::invokeMethod(&editor, "FetchTagSongChosen", Qt::DirectConnection, Q_ARG(Song, song), Q_ARG(Song, new_metadata)));

  for (const Song &editor_song : editor.songs()) {
    EXPECT_EQ(u"Fetched title"_s, editor_song.title());
    EXPECT_EQ(u"Fetched artist"_s, editor_song.artist());
    EXPECT_EQ(u"Fetched album"_s, editor_song.album());
    EXPECT_EQ(7, editor_song.track());
    EXPECT_EQ(2001, editor_song.year());
  }
  // The selected row is the second, so the values shown are updated.
  EXPECT_EQ(u"Fetched title"_s, title->text());

  // Another change to both rows, so both rows are saved.
  song_list->selectAll();
  comment->setPlainText(u"New comment"_s);

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  QSignalSpy spy_error(&editor, &SongEditor::Error);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_EQ(0, spy_error.count());

  Song saved_song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(song.url().toLocalFile(), saved_song).success());
  EXPECT_EQ(u"Fetched title"_s, saved_song.title());
  EXPECT_EQ(u"Fetched artist"_s, saved_song.artist());
  EXPECT_EQ(u"Fetched album"_s, saved_song.album());
  EXPECT_EQ(u"New comment"_s, saved_song.comment());

  QThreadPool::globalInstance()->waitForDone();

}
#endif

// Regression test: an image dropped on the cover has no image data, and empty cover data removes the embedded cover, so the embedded cover was removed instead of replaced.
TEST_F(SongEditorTest, TagEditorEmbedsDroppedCover) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song song = CreateSong(temp_dir);
  ASSERT_TRUE(song.IsEditable());
  ASSERT_TRUE(song.save_embedded_cover_supported());

  // The song has an embedded cover, which is replaced by the dropped image.
  QImage original_cover(11, 13, QImage::Format_RGB32);
  original_cover.fill(Qt::blue);
  ASSERT_TRUE(tagger_client_->SaveCoverBlocking(song.url().toLocalFile(), SaveTagCoverData(QString(), ImageUtils::SaveImageToJpegData(original_cover), u"image/jpeg"_s)).success());
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(song.url().toLocalFile(), song).success());
  ASSERT_TRUE(song.art_embedded());

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(SongList() << song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

  QCheckBox *checkbox_embedded_cover = editor.findChild<QCheckBox*>(u"checkbox_embedded_cover"_s);
  ASSERT_NE(nullptr, checkbox_embedded_cover);
  checkbox_embedded_cover->setChecked(true);

  // A dropped image, for example from a browser, only has the image, not the image data.
  QImage dropped_cover(37, 23, QImage::Format_RGB32);
  dropped_cover.fill(Qt::red);
  ASSERT_NE(dropped_cover.size(), original_cover.size());
  ASSERT_NO_FATAL_FAILURE(DropImageOnCover(&editor, dropped_cover));

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  QSignalSpy spy_error(&editor, &SongEditor::Error);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_EQ(0, spy_error.count());

  QImage saved_cover;
  ASSERT_TRUE(tagger_client_->LoadCoverImageBlocking(song.url().toLocalFile(), saved_cover).success());
  ASSERT_FALSE(saved_cover.isNull());
  EXPECT_EQ(dropped_cover.size(), saved_cover.size());

  QThreadPool::globalInstance()->waitForDone();

}

// Regression test: a dragged image file was accepted, but nothing happened when it was dropped, since only a dropped image was handled.
TEST_F(SongEditorTest, TagEditorEmbedsDroppedCoverFile) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song song = CreateSong(temp_dir);
  ASSERT_TRUE(song.IsEditable());

  QImage original_cover(11, 13, QImage::Format_RGB32);
  original_cover.fill(Qt::blue);
  const QByteArray original_cover_data = ImageUtils::SaveImageToJpegData(original_cover);
  ASSERT_TRUE(tagger_client_->SaveCoverBlocking(song.url().toLocalFile(), SaveTagCoverData(QString(), original_cover_data, u"image/jpeg"_s)).success());
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(song.url().toLocalFile(), song).success());
  ASSERT_TRUE(song.art_embedded());

  QImage dropped_cover(37, 23, QImage::Format_RGB32);
  dropped_cover.fill(Qt::red);
  const QByteArray dropped_cover_data = ImageUtils::SaveImageToJpegData(dropped_cover);

  struct DroppedFile {
    QString name;
    QByteArray data;
    QByteArray saved_data;
    int errors;
  };
  // A file which isn't an image is not used, the embedded cover is kept.
  const QList<DroppedFile> dropped_files = QList<DroppedFile>() << DroppedFile{u"invalid.jpg"_s, QByteArray("not an image"), original_cover_data, 1}
                                                                << DroppedFile{u"dropped.jpg"_s, dropped_cover_data, dropped_cover_data, 0};
  for (const DroppedFile &dropped_file : dropped_files) {
    SCOPED_TRACE(dropped_file.name.toStdString());

    const QString cover_filename = temp_dir.filePath(dropped_file.name);
    QFile cover_file(cover_filename);
    ASSERT_TRUE(cover_file.open(QIODevice::WriteOnly));
    ASSERT_EQ(dropped_file.data.size(), cover_file.write(dropped_file.data));
    cover_file.close();

    SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
    TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
    ASSERT_TRUE(editor.SetSongs(SongList() << song));
    ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

    QCheckBox *checkbox_embedded_cover = editor.findChild<QCheckBox*>(u"checkbox_embedded_cover"_s);
    ASSERT_NE(nullptr, checkbox_embedded_cover);
    checkbox_embedded_cover->setChecked(true);

    QSignalSpy spy_accepted(&editor, &QDialog::accepted);
    QSignalSpy spy_error(&editor, &SongEditor::Error);

    QMimeData mime_data;
    mime_data.setUrls(QList<QUrl>() << QUrl::fromLocalFile(cover_filename));
    ASSERT_NO_FATAL_FAILURE(DropOnCover(&editor, mime_data));
    EXPECT_EQ(dropped_file.errors, spy_error.count());

    editor.accept();
    ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
    EXPECT_EQ(dropped_file.errors, spy_error.count());

    QByteArray saved_cover_data;
    ASSERT_TRUE(tagger_client_->LoadCoverDataBlocking(song.url().toLocalFile(), saved_cover_data).success());
    EXPECT_EQ(dropped_file.saved_data, saved_cover_data);

    QThreadPool::globalInstance()->waitForDone();
  }

}

// Regression test: images dropped on the covers of different albums have no image data, so the covers were taken as the same when the songs of both albums were selected, and the image of the first album was set for the other album too.
TEST_F(SongEditorTest, TagEditorKeepsDroppedCoversOfDifferentAlbums) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song song1 = CreateSong(temp_dir, u"song1.mp3"_s);
  Song song2 = CreateSong(temp_dir, u"song2.mp3"_s);
  ASSERT_TRUE(song1.IsEditable());
  ASSERT_TRUE(song2.IsEditable());
  ASSERT_TRUE(song1.save_embedded_cover_supported());
  // A cover is for the album, so it's changed for all songs of the album.
  song1.set_album(u"Album 1"_s);
  song2.set_album(u"Album 2"_s);
  ASSERT_TRUE(tagger_client_->WriteFileBlocking(song1.url().toLocalFile(), song1).success());
  ASSERT_TRUE(tagger_client_->WriteFileBlocking(song2.url().toLocalFile(), song2).success());
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(song1.url().toLocalFile(), song1).success());
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(song2.url().toLocalFile(), song2).success());
  ASSERT_EQ(u"Album 1"_s, song1.album());
  ASSERT_EQ(u"Album 2"_s, song2.album());

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(SongList() << song1 << song2));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 2; }));

  // The track selection dialog of the tag fetcher has a song list with the same name.
  QListWidget *song_list = nullptr;
  const QList<QListWidget*> song_lists = editor.findChildren<QListWidget*>(u"song_list"_s);
  for (QListWidget *list : song_lists) {
    if (list->window() == &editor) song_list = list;
  }
  ASSERT_NE(nullptr, song_list);
  ASSERT_EQ(2, song_list->count());

  QImage red_cover(17, 19, QImage::Format_RGB32);
  red_cover.fill(Qt::red);
  QImage green_cover(17, 19, QImage::Format_RGB32);
  green_cover.fill(Qt::green);

  song_list->setCurrentRow(1);
  ASSERT_NO_FATAL_FAILURE(DropImageOnCover(&editor, green_cover));
  song_list->setCurrentRow(0);
  ASSERT_NO_FATAL_FAILURE(DropImageOnCover(&editor, red_cover));

  // The cover of the first selected song was loaded and set for all selected songs.
  // The covers are loaded in the background, the covers loaded for the drops are loaded before, so the events are processed until all of them are loaded.
  song_list->selectAll();
  QElapsedTimer timer;
  timer.start();
  WaitFor([&timer]() { return timer.elapsed() > 1000; });

  // Changing the cover sets the checkbox from the song, so it's set after dropping the images.
  QCheckBox *checkbox_embedded_cover = editor.findChild<QCheckBox*>(u"checkbox_embedded_cover"_s);
  ASSERT_NE(nullptr, checkbox_embedded_cover);
  checkbox_embedded_cover->setChecked(true);

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  QSignalSpy spy_error(&editor, &SongEditor::Error);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_EQ(0, spy_error.count());

  QImage saved_cover1;
  ASSERT_TRUE(tagger_client_->LoadCoverImageBlocking(song1.url().toLocalFile(), saved_cover1).success());
  ASSERT_FALSE(saved_cover1.isNull());
  const QColor color1 = saved_cover1.pixelColor(saved_cover1.width() / 2, saved_cover1.height() / 2);
  EXPECT_GT(color1.red(), color1.green() + 100) << color1.name().toStdString();

  QImage saved_cover2;
  ASSERT_TRUE(tagger_client_->LoadCoverImageBlocking(song2.url().toLocalFile(), saved_cover2).success());
  ASSERT_FALSE(saved_cover2.isNull());
  const QColor color2 = saved_cover2.pixelColor(saved_cover2.width() / 2, saved_cover2.height() / 2);
  EXPECT_GT(color2.green(), color2.red() + 100) << color2.name().toStdString();

  QThreadPool::globalInstance()->waitForDone();

}

// A dropped image which can't be saved keeps the existing cover, the cover chosen in the editor was cleared when the image was dropped, and was saved like that.
// The image is embedded, or saved to a file when the cover isn't embedded.
// The cover is cleared first, which also clears the embedded and automatic cover in the editor.
TEST_F(SongEditorTest, TagEditorKeepsCoverWhenDroppedCoverCantBeSaved) {

  // The cover file is saved in the image cache, which is only redirected for the tests on Linux and BSD, keep it out of the users own cache on Windows and macOS.
  QStandardPaths::setTestModeEnabled(true);

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song song = CreateSong(temp_dir);
  ASSERT_TRUE(song.IsEditable());
  ASSERT_TRUE(song.save_embedded_cover_supported());
  ASSERT_FALSE(song.effective_albumartist().isEmpty());
  ASSERT_FALSE(song.album().isEmpty());

  QImage original_cover(11, 13, QImage::Format_RGB32);
  original_cover.fill(Qt::blue);
  ASSERT_TRUE(tagger_client_->SaveCoverBlocking(song.url().toLocalFile(), SaveTagCoverData(QString(), ImageUtils::SaveImageToJpegData(original_cover), u"image/jpeg"_s)).success());
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(song.url().toLocalFile(), song).success());
  ASSERT_TRUE(song.art_embedded());
  const QUrl art_automatic = QUrl::fromLocalFile(temp_dir.filePath(u"automatic.jpg"_s));
  const QUrl art_manual = QUrl::fromLocalFile(temp_dir.filePath(u"manual.jpg"_s));
  song.set_art_automatic(art_automatic);
  constexpr qint64 art_automatic_mtime = 1234567890000;
  song.set_art_automatic_mtime(art_automatic_mtime);
  song.set_art_manual(art_manual);
  song.set_art_unset(true);

  // A collection song, the collection is updated with the cover when saving.
  collection_backend_->AddDirectory(temp_dir.path());
  song.set_source(Song::Source::Collection);
  song.set_directory_id(1);
  collection_backend_->AddOrUpdateSongs(SongList() << song);
  const SongList collection_songs = collection_backend_->GetAllSongs();
  ASSERT_EQ(1, collection_songs.count());
  song = collection_songs.first();
  ASSERT_TRUE(song.art_embedded());
  ASSERT_EQ(art_automatic, song.art_automatic());
  ASSERT_EQ(art_automatic_mtime, song.art_automatic_mtime());
  ASSERT_EQ(art_manual, song.art_manual());
  ASSERT_TRUE(song.art_unset());

  // JPEG images can't be wider than 65535 pixels.
  QImage dropped_cover(70000, 1, QImage::Format_RGB32);
  dropped_cover.fill(Qt::red);
  ASSERT_TRUE(ImageUtils::SaveImageToJpegData(dropped_cover).isEmpty());

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);

  for (const bool embedded : {true, false}) {
    SCOPED_TRACE(embedded ? "Embedded cover" : "Cover file");

    TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
    ASSERT_TRUE(editor.SetSongs(SongList() << song));
    ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

    AlbumCoverChoiceController *album_cover_choice_controller = editor.findChild<AlbumCoverChoiceController*>();
    ASSERT_NE(nullptr, album_cover_choice_controller);
    QAction *clear_cover_action = album_cover_choice_controller->clear_cover_action();
    ASSERT_TRUE(clear_cover_action->isEnabled());
    clear_cover_action->trigger();
    ASSERT_FALSE(editor.songs().first().art_embedded());
    ASSERT_TRUE(editor.songs().first().art_automatic().isEmpty());

    ASSERT_NO_FATAL_FAILURE(DropImageOnCover(&editor, dropped_cover));

    // Changing the cover sets the checkbox from the song, so it's set after dropping the image.
    QCheckBox *checkbox_embedded_cover = editor.findChild<QCheckBox*>(u"checkbox_embedded_cover"_s);
    ASSERT_NE(nullptr, checkbox_embedded_cover);
    checkbox_embedded_cover->setChecked(embedded);

    QSignalSpy spy_accepted(&editor, &QDialog::accepted);
    editor.accept();
    ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));

    // The songs of the editor update the playlist.
    const Song editor_song = editor.songs().first();
    EXPECT_TRUE(editor_song.art_embedded());
    EXPECT_EQ(art_automatic, editor_song.art_automatic());
    EXPECT_EQ(art_automatic_mtime, editor_song.art_automatic_mtime());
    EXPECT_EQ(art_manual, editor_song.art_manual());
    EXPECT_TRUE(editor_song.art_unset());
    const Song collection_song = collection_backend_->GetSongById(song.id());
    EXPECT_TRUE(collection_song.art_embedded());
    EXPECT_EQ(art_automatic, collection_song.art_automatic());
    EXPECT_EQ(art_automatic_mtime, collection_song.art_automatic_mtime());
    EXPECT_EQ(art_manual, collection_song.art_manual());
    EXPECT_TRUE(collection_song.art_unset());

    QImage saved_cover;
    ASSERT_TRUE(tagger_client_->LoadCoverImageBlocking(song.url().toLocalFile(), saved_cover).success());
    EXPECT_EQ(original_cover.size(), saved_cover.size());

    QThreadPool::globalInstance()->waitForDone();
  }

  QStandardPaths::setTestModeEnabled(false);

}

// Regression test: a new cover which wasn't embedded, since embedding was off, was handled as embedded when other tags were saved too, so the collection lost the saved cover file and had an embedded cover the file didn't have.
TEST_F(SongEditorTest, TagEditorKeepsNewCoverFileWhenSavingTags) {

  // The cover file is saved in the image cache, which is only redirected for the tests on Linux and BSD, keep it out of the users own cache on Windows and macOS.
  QStandardPaths::setTestModeEnabled(true);
  const auto test_mode_guard = qScopeGuard([]() { QStandardPaths::setTestModeEnabled(false); });

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song song = CreateSong(temp_dir);
  ASSERT_TRUE(song.IsEditable());
  ASSERT_TRUE(song.save_embedded_cover_supported());
  ASSERT_FALSE(song.effective_albumartist().isEmpty());
  ASSERT_FALSE(song.album().isEmpty());
  ASSERT_FALSE(song.art_embedded());

  // A collection song, the collection is updated with the cover when saving.
  collection_backend_->AddDirectory(temp_dir.path());
  song.set_source(Song::Source::Collection);
  song.set_directory_id(1);
  collection_backend_->AddOrUpdateSongs(SongList() << song);
  SongList collection_songs = collection_backend_->GetAllSongs();
  ASSERT_EQ(1, collection_songs.count());
  // Another test can leave a cover file of the album in the album cover cache of the test mode, which the collection song gets when it's read.
  if (collection_songs.first().art_manual().isLocalFile()) {
    ASSERT_TRUE(QFile::remove(collection_songs.first().art_manual().toLocalFile()));
    collection_songs = collection_backend_->GetAllSongs();
    ASSERT_EQ(1, collection_songs.count());
  }
  song = collection_songs.first();
  ASSERT_TRUE(song.art_manual().isEmpty());

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(SongList() << song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

  QImage dropped_cover(17, 19, QImage::Format_RGB32);
  dropped_cover.fill(Qt::red);
  ASSERT_NO_FATAL_FAILURE(DropImageOnCover(&editor, dropped_cover));

  // Changing the cover sets the checkbox from the song, so it's set after dropping the image.
  QCheckBox *checkbox_embedded_cover = editor.findChild<QCheckBox*>(u"checkbox_embedded_cover"_s);
  ASSERT_NE(nullptr, checkbox_embedded_cover);
  checkbox_embedded_cover->setChecked(false);

  // Another tag is changed too, so the tags are written.
  LineEdit *title = editor.findChild<LineEdit*>(u"title"_s);
  ASSERT_NE(nullptr, title);
  title->setText(u"New title"_s);

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  QSignalSpy spy_error(&editor, &SongEditor::Error);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_EQ(0, spy_error.count());

  // The songs of the editor update the playlist.
  const Song editor_song = editor.songs().first();
  EXPECT_FALSE(editor_song.art_embedded());
  ASSERT_TRUE(editor_song.art_manual().isLocalFile());
  const QString cover_filename = editor_song.art_manual().toLocalFile();
  const auto cover_file_guard = qScopeGuard([cover_filename]() { QFile::remove(cover_filename); });
  EXPECT_TRUE(QFile::exists(cover_filename));
  EXPECT_EQ(dropped_cover.size(), QImage(cover_filename).size());

  const Song collection_song = collection_backend_->GetSongById(song.id());
  EXPECT_EQ(u"New title"_s, collection_song.title());
  EXPECT_FALSE(collection_song.art_embedded());
  EXPECT_EQ(editor_song.art_manual(), collection_song.art_manual());

  // The cover was not embedded, only the title was written.
  Song saved_song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(song.url().toLocalFile(), saved_song).success());
  EXPECT_EQ(u"New title"_s, saved_song.title());
  EXPECT_FALSE(saved_song.art_embedded());

  // The tag completers load their models from the collection backend in the background, wait for them before the backend is deleted.
  QThreadPool::globalInstance()->waitForDone();

}

// Completing the lyrics automatically only searches for the lyrics the songs are missing, and doesn't replace the lyrics they have.
TEST_F(SongEditorTest, CompleteLyricsOnlyForMissingLyrics) {

  qRegisterMetaType<LyricsSearchRequest>("LyricsSearchRequest");
  qRegisterMetaType<LyricsSearchResult>("LyricsSearchResult");
  qRegisterMetaType<LyricsSearchResults>("LyricsSearchResults");
  lyrics_providers_->AddProvider(new FakeLyricsProvider(&*lyrics_providers_));

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const Song song_a = CreateSong(temp_dir, u"a.mp3"_s);
  const Song song_b = CreateSong(temp_dir, u"b.mp3"_s);
  ASSERT_TRUE(song_a.IsEditable());
  ASSERT_TRUE(song_b.IsEditable());

  LyricsEditor editor(tagger_client_, collection_backend_, lyrics_providers_);
  ASSERT_TRUE(editor.SetSongs(SongList() << song_a << song_b));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 2; }));

  QListWidget *song_list = editor.findChild<QListWidget*>(u"song_list"_s);
  TextEdit *lyrics = editor.findChild<TextEdit*>(u"lyrics"_s);
  ASSERT_NE(nullptr, song_list);
  ASSERT_NE(nullptr, lyrics);

  // Song A has lyrics, song B has none, the test file has lyrics in its tags.
  song_list->setCurrentRow(0);
  lyrics->setPlainText(u"Existing lyrics"_s);
  song_list->setCurrentRow(1);
  lyrics->setPlainText(QString());
  ASSERT_TRUE(editor.songs().at(1).lyrics().isEmpty());
  song_list->selectAll();

  // Search for both, the search type is the same in both lyrics tabs.
  const QList<LyricsTab*> lyrics_tabs = editor.findChildren<LyricsTab*>();
  ASSERT_EQ(2, lyrics_tabs.count());
  const QList<QComboBox*> search_types = QList<QComboBox*>() << lyrics_tabs.at(0)->search_type() << lyrics_tabs.at(1)->search_type();
  search_types.at(0)->setCurrentIndex(search_types.at(0)->findData(static_cast<int>(LyricsSearchType::Lyrics)));
  EXPECT_EQ(static_cast<int>(LyricsSearchType::Lyrics), search_types.at(1)->currentData().toInt());
  search_types.at(1)->setCurrentIndex(search_types.at(1)->findData(static_cast<int>(LyricsSearchType::Both)));
  EXPECT_EQ(static_cast<int>(LyricsSearchType::Both), search_types.at(0)->currentData().toInt());

  const QList<QPushButton*> fetch_buttons = QList<QPushButton*>() << lyrics_tabs.at(0)->fetch_button() << lyrics_tabs.at(1)->fetch_button();
  ASSERT_TRUE(fetch_buttons.at(0)->isEnabled());
  fetch_buttons.at(0)->click();

  const QList<QLabel*> statuses = QList<QLabel*>() << lyrics_tabs.at(0)->status() << lyrics_tabs.at(1)->status();
  ASSERT_TRUE(WaitFor([&statuses]() { return statuses.at(0)->text().startsWith(u"Found lyrics for"_s); }));
  EXPECT_EQ(statuses.at(0)->text(), statuses.at(1)->text());
  EXPECT_EQ(u"Found lyrics for 2 of 2 songs."_s, statuses.at(0)->text());

  const SongList songs = editor.songs();
  ASSERT_EQ(2, songs.count());
  EXPECT_EQ(u"Existing lyrics"_s, songs.at(0).lyrics());
  EXPECT_EQ(u"[00:01.00]Found synced lyrics"_s, songs.at(0).synced_lyrics());
  EXPECT_EQ(u"Found lyrics"_s, songs.at(1).lyrics());
  EXPECT_EQ(u"[00:01.00]Found synced lyrics"_s, songs.at(1).synced_lyrics());

  // Nothing is missing anymore, so nothing is searched for.
  fetch_buttons.at(1)->click();
  EXPECT_EQ(u"The selected songs already have lyrics."_s, statuses.at(0)->text());

}

// Regression test: the dates of a stream, which has none, were shown as 1970.
TEST_F(SongEditorTest, TagEditorShowsUnknownDates) {

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, -1);
  song.set_url(QUrl(u"http://radio.example.com/stream"_s));
  song.set_mtime(0);
  song.set_ctime(0);
  ASSERT_TRUE(song.IsEditable());

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(SongList() << song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

  const QLabel *mtime = editor.findChild<QLabel*>(u"mtime"_s);
  const QLabel *ctime = editor.findChild<QLabel*>(u"ctime"_s);
  ASSERT_NE(nullptr, mtime);
  ASSERT_NE(nullptr, ctime);
  EXPECT_EQ(u"Unknown"_s, mtime->text());
  EXPECT_EQ(u"Unknown"_s, ctime->text());

  // The tag completers load their models from the collection backend in the background, wait for them before the backend is deleted.
  QThreadPool::globalInstance()->waitForDone();

}

// Regression test: making the tag editor wider made the change art button wider and moved the summary to the right of the cover.
TEST_F(SongEditorTest, TagEditorCoverAreaKeepsSizeWhenWider) {

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  editor.show();

  QTabWidget *tab_widget = editor.findChild<QTabWidget*>(u"tab_widget"_s);
  QWidget *tab_tags = editor.findChild<QWidget*>(u"tab_tags"_s);
  QWidget *tags_art_button = editor.findChild<QWidget*>(u"tags_art_button"_s);
  QWidget *tags_summary = editor.findChild<QWidget*>(u"tags_summary"_s);
  ASSERT_NE(nullptr, tab_widget);
  ASSERT_NE(nullptr, tab_tags);
  ASSERT_NE(nullptr, tags_art_button);
  ASSERT_NE(nullptr, tags_summary);
  tab_widget->setCurrentWidget(tab_tags);

  editor.resize(800, editor.height());
  QCoreApplication::processEvents();
  const int button_width = tags_art_button->width();
  const int summary_x = tags_summary->x();
  const int summary_width = tags_summary->width();

  editor.resize(1600, editor.height());
  QCoreApplication::processEvents();
  EXPECT_EQ(button_width, tags_art_button->width());
  EXPECT_EQ(summary_x, tags_summary->x());
  EXPECT_GT(tags_summary->width(), summary_width);

  // The tag completers load their models from the collection backend in the background, wait for them before the backend is deleted.
  QThreadPool::globalInstance()->waitForDone();

}

// Regression test: saving lyrics in the lyrics editor saved the whole song as it was loaded to the collection, so changes to the song since it was loaded, like the playcount or the other lyrics, were lost.
TEST_F(SongEditorTest, LyricsEditorKeepsCollectionChangesWhenSavingLyrics) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song song = CreateSong(temp_dir);
  ASSERT_TRUE(song.is_valid());

  // Add the song to the collection.
  collection_backend_->AddDirectory(temp_dir.path());
  song.set_source(Song::Source::Collection);
  song.set_directory_id(1);
  collection_backend_->AddOrUpdateSongs(SongList() << song);
  SongList collection_songs = collection_backend_->GetAllSongs();
  ASSERT_EQ(1, collection_songs.count());
  const Song collection_song = collection_songs.first();
  ASSERT_TRUE(collection_song.is_local_collection_song());
  ASSERT_EQ(0, collection_song.playcount());

  LyricsEditor editor(tagger_client_, collection_backend_, lyrics_providers_);
  ASSERT_TRUE(editor.SetSongs(SongList() << collection_song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

  // The song is played, and gets synchronized lyrics from elsewhere, while the editor is open.
  collection_backend_->IncrementPlayCount(collection_song.id());
  collection_backend_->UpdateSongLyrics(collection_song.id(), true, u"[00:01.00]Other synced lyrics"_s, static_cast<int>(Song::StorageType::Database), false, false);

  // Save the lyrics to the database.
  const QList<LyricsTab*> lyrics_tabs = editor.findChildren<LyricsTab*>();
  ASSERT_EQ(2, lyrics_tabs.count());
  LyricsTab *lyrics_tab = lyrics_tabs.at(0)->synced() ? lyrics_tabs.at(1) : lyrics_tabs.at(0);
  QComboBox *storage = lyrics_tab->storage();
  storage->setCurrentIndex(storage->findData(static_cast<int>(Song::StorageType::Database)));
  ASSERT_EQ(Song::StorageType::Database, editor.songs().first().lyrics_storage_type());
  lyrics_tab->lyrics()->setPlainText(u"New lyrics"_s);

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  QSignalSpy spy_songs_changed(&*collection_backend_, &CollectionBackend::SongsChanged);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  ASSERT_TRUE(WaitFor([&spy_songs_changed]() { return spy_songs_changed.count() > 0; }));

  collection_songs = collection_backend_->GetAllSongs();
  ASSERT_EQ(1, collection_songs.count());
  EXPECT_EQ(u"New lyrics"_s, collection_songs.first().lyrics());
  EXPECT_EQ(Song::StorageType::Database, collection_songs.first().lyrics_storage_type());
  EXPECT_EQ(1, collection_songs.first().playcount());
  // Only the lyrics were saved, not the synchronized lyrics.
  EXPECT_EQ(u"[00:01.00]Other synced lyrics"_s, collection_songs.first().synced_lyrics());

}

// Regression test: saving in the tag editor saved the whole song as it was when the dialog was opened to the collection, so the playcount and rating from when the dialog was open were lost.
TEST_F(SongEditorTest, TagEditorKeepsCollectionChangesWhenSavingTags) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song song = CreateSong(temp_dir);
  ASSERT_TRUE(song.IsEditable());

  // Add the song to the collection.
  collection_backend_->AddDirectory(temp_dir.path());
  song.set_source(Song::Source::Collection);
  song.set_directory_id(1);
  collection_backend_->AddOrUpdateSongs(SongList() << song);
  const SongList collection_songs = collection_backend_->GetAllSongs();
  ASSERT_EQ(1, collection_songs.count());
  song = collection_songs.first();
  ASSERT_EQ(0U, song.playcount());

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(SongList() << song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

  // The song is played and rated while the editor is open.
  collection_backend_->IncrementPlayCount(song.id());
  collection_backend_->UpdateSongRating(song.id(), 0.8F);

  LineEdit *title = editor.findChild<LineEdit*>(u"title"_s);
  ASSERT_NE(nullptr, title);
  title->setText(u"New title"_s);

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  QSignalSpy spy_error(&editor, &SongEditor::Error);
  QSignalSpy spy_songs_changed(&*collection_backend_, &CollectionBackend::SongsChanged);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  ASSERT_TRUE(WaitFor([&spy_songs_changed]() { return spy_songs_changed.count() > 0; }));
  EXPECT_EQ(0, spy_error.count());

  const Song saved_song = collection_backend_->GetSongById(song.id());
  EXPECT_EQ(u"New title"_s, saved_song.title());
  EXPECT_EQ(1U, saved_song.playcount());
  EXPECT_GT(saved_song.lastplayed(), 0);
  EXPECT_FLOAT_EQ(0.8F, saved_song.rating());

  // The tag completers load their models from the collection backend in the background, wait for them before the backend is deleted.
  QThreadPool::globalInstance()->waitForDone();

}

// Regression test: lyrics which could not be written to the tags were kept in the edited songs, so the playlist got lyrics which were not saved anywhere.
TEST_F(SongEditorTest, LyricsEditorRevertsLyricsNotWrittenToTags) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  Song song(Song::Source::LocalFile);
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
  ASSERT_EQ(Song::StorageType::Tag, song.lyrics_storage_type());
  const QString lyrics = song.lyrics();

  LyricsEditor editor(tagger_client_, collection_backend_, lyrics_providers_);
  ASSERT_TRUE(editor.SetSongs(SongList() << song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

  // Writing the tags fails.
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::ReadUser));
  if (QFileInfo(filename).isWritable()) {
    GTEST_SKIP() << "The file is still writable, the test is running as root.";
  }

  TextEdit *lyrics_edit = editor.findChild<TextEdit*>(u"lyrics"_s);
  ASSERT_NE(nullptr, lyrics_edit);
  lyrics_edit->setPlainText(u"New lyrics"_s);

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  QSignalSpy spy_error(&editor, &SongEditor::Error);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_EQ(1, spy_error.count());

  // The songs only have the lyrics which were saved.
  EXPECT_EQ(lyrics, editor.songs().first().lyrics());
  EXPECT_EQ(Song::StorageType::Tag, editor.songs().first().lyrics_storage_type());

}

// Deleting the dialog while the songs are loaded in the background, for example when quitting, stops loading them, and waits for it to stop.
TEST_F(SongEditorTest, DeletingWhileLoadingStopsLoading) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // Reading all the songs takes as long as loading them.
  SongList songs;
  for (int i = 0; i < 2000; ++i) {
    const QString filename = temp_dir.filePath(QStringLiteral("%1.mp3").arg(i));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  }
  QElapsedTimer timer_read;
  timer_read.start();
  for (int i = 0; i < 2000; ++i) {
    Song song(Song::Source::LocalFile);
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(temp_dir.filePath(QStringLiteral("%1.mp3").arg(i)), song).success());
    ASSERT_TRUE(song.IsEditable());
    songs << song;
  }
  const qint64 read_msec = timer_read.elapsed();

  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  LyricsEditor *editor = new LyricsEditor(tagger_client_, collection_backend_, lyrics_providers_);
  ASSERT_TRUE(editor->SetSongs(songs));
  QElapsedTimer timer_delete;
  timer_delete.start();
  delete editor;
  const qint64 delete_msec = timer_delete.elapsed();

  // Only the file being read when it was deleted is read.
  EXPECT_LT(delete_msec, read_msec / 4) << "Reading the songs took " << read_msec << " ms.";
  // The pool thread can still finish its own bookkeeping after the loading finished.
  EXPECT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));

}

// Regression test: deleting the cover deleted the user's own image in the album directory without asking.
// The cover is deleted for the other songs of the album too, so their cover files are asked about as well.
TEST_F(SongEditorTest, TagEditorAsksBeforeDeletingCoverOutsideCache) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  SongList songs;
  QStringList cover_filenames;
  for (const QString &name : {u"a"_s, u"b"_s}) {
    Song song = CreateSong(temp_dir, name + u".mp3"_s);
    ASSERT_TRUE(song.IsEditable());
    ASSERT_FALSE(song.album().isEmpty());
    song.set_source(Song::Source::Collection);
    const QString cover_filename = temp_dir.filePath(name + u".jpg"_s);
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::red);
    ASSERT_TRUE(image.save(cover_filename, "JPG"));
    song.set_art_manual(QUrl::fromLocalFile(cover_filename));
    songs << song;
    cover_filenames << cover_filename;
  }

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);

  // The cover files are kept when canceling, and deleted when saving after confirming.
  for (const QDialogButtonBox::StandardButton button : {QDialogButtonBox::Cancel, QDialogButtonBox::Yes}) {
    TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
    ASSERT_TRUE(editor.SetSongs(songs));
    ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 2; }));

    // Only the first song is selected.
    // The track selection dialog of the tag fetcher has a song list with the same name.
    QListWidget *song_list = nullptr;
    const QList<QListWidget*> song_lists = editor.findChildren<QListWidget*>(u"song_list"_s);
    for (QListWidget *list : song_lists) {
      if (list->window() == &editor) song_list = list;
    }
    ASSERT_NE(nullptr, song_list);
    ASSERT_EQ(2, song_list->count());
    song_list->clearSelection();
    song_list->item(0)->setSelected(true);
    ASSERT_EQ(1, song_list->selectedItems().count());

    AlbumCoverChoiceController *album_cover_choice_controller = editor.findChild<AlbumCoverChoiceController*>();
    ASSERT_NE(nullptr, album_cover_choice_controller);
    // The cover is cleared first, the files deleted when saving are the files of the songs when the editor was opened.
    QAction *clear_cover_action = album_cover_choice_controller->clear_cover_action();
    ASSERT_TRUE(clear_cover_action->isEnabled());
    clear_cover_action->trigger();
    QAction *delete_cover_action = album_cover_choice_controller->delete_cover_action();
    ASSERT_TRUE(delete_cover_action->isEnabled());
    {
      DeleteConfirmationAnswer answer(button);
      delete_cover_action->trigger();
      EXPECT_EQ(1, answer.shown());
      EXPECT_EQ(cover_filenames, answer.files());
    }

    QSignalSpy spy_accepted(&editor, &QDialog::accepted);
    editor.accept();
    ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
    for (const QString &cover_filename : std::as_const(cover_filenames)) {
      EXPECT_EQ(button != QDialogButtonBox::Yes, QFile::exists(cover_filename)) << cover_filename.toStdString();
    }

    // The tag completers load their models from the collection backend in the background, wait for them before the backend is deleted.
    QThreadPool::globalInstance()->waitForDone();
  }

}

// Regression test: a cover file which didn't exist when the user was asked, or which changed after the user was asked, was deleted when saving without asking.
TEST_F(SongEditorTest, TagEditorKeepsCoverFileCreatedOrChangedAfterAsking) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song song = CreateSong(temp_dir);
  ASSERT_TRUE(song.IsEditable());
  // The embedded cover is kept too.
  ASSERT_TRUE(song.save_embedded_cover_supported());
  QImage embedded_cover(11, 13, QImage::Format_RGB32);
  embedded_cover.fill(Qt::green);
  ASSERT_TRUE(tagger_client_->SaveCoverBlocking(song.url().toLocalFile(), SaveTagCoverData(QString(), ImageUtils::SaveImageToJpegData(embedded_cover), u"image/jpeg"_s)).success());
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(song.url().toLocalFile(), song).success());
  ASSERT_TRUE(song.art_embedded());
  song.set_source(Song::Source::Collection);
  // The automatic cover exists when the user is asked, and changes after, the manual cover is created after.
  const QString changed_cover_filename = temp_dir.filePath(u"automatic.jpg"_s);
  const QString created_cover_filename = temp_dir.filePath(u"manual.jpg"_s);
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(image.save(changed_cover_filename, "JPG"));
  song.set_art_automatic(QUrl::fromLocalFile(changed_cover_filename));
  song.set_art_manual(QUrl::fromLocalFile(created_cover_filename));

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(SongList() << song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

  AlbumCoverChoiceController *album_cover_choice_controller = editor.findChild<AlbumCoverChoiceController*>();
  ASSERT_NE(nullptr, album_cover_choice_controller);
  QAction *delete_cover_action = album_cover_choice_controller->delete_cover_action();
  ASSERT_TRUE(delete_cover_action->isEnabled());
  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
    delete_cover_action->trigger();
    EXPECT_EQ(1, answer.shown());
    EXPECT_EQ(QStringList() << changed_cover_filename, answer.files());
  }

  QImage new_image(16, 16, QImage::Format_RGB32);
  new_image.fill(Qt::blue);
  ASSERT_TRUE(new_image.save(changed_cover_filename, "JPG"));
  ASSERT_TRUE(new_image.save(created_cover_filename, "JPG"));

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_TRUE(QFile::exists(changed_cover_filename));
  EXPECT_TRUE(QFile::exists(created_cover_filename));
  // The song keeps the cover.
  EXPECT_TRUE(editor.songs().first().art_embedded());
  QImage saved_embedded_cover;
  ASSERT_TRUE(tagger_client_->LoadCoverImageBlocking(song.url().toLocalFile(), saved_embedded_cover).success());
  EXPECT_EQ(embedded_cover.size(), saved_embedded_cover.size());
  EXPECT_EQ(QUrl::fromLocalFile(changed_cover_filename), editor.songs().first().art_automatic());
  EXPECT_EQ(QUrl::fromLocalFile(created_cover_filename), editor.songs().first().art_manual());

  QThreadPool::globalInstance()->waitForDone();

}

// Regression test: the songs could be replaced while the user was asked, and then the cover of the songs in the same rows was deleted.
TEST_F(SongEditorTest, TagEditorDoesNotDeleteCoverWhenSongsReplacedWhileAsking) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  SongList songs;
  QStringList cover_filenames;
  for (const QString &name : {u"a"_s, u"b"_s}) {
    Song song = CreateSong(temp_dir, name + u".mp3"_s);
    ASSERT_TRUE(song.IsEditable());
    song.set_source(Song::Source::Collection);
    const QString cover_filename = temp_dir.filePath(name + u".jpg"_s);
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::red);
    ASSERT_TRUE(image.save(cover_filename, "JPG"));
    song.set_art_manual(QUrl::fromLocalFile(cover_filename));
    songs << song;
    cover_filenames << cover_filename;
  }

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(SongList() << songs.value(0)));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

  AlbumCoverChoiceController *album_cover_choice_controller = editor.findChild<AlbumCoverChoiceController*>();
  ASSERT_NE(nullptr, album_cover_choice_controller);
  QAction *delete_cover_action = album_cover_choice_controller->delete_cover_action();
  ASSERT_TRUE(delete_cover_action->isEnabled());
  {
    // The other song is set while the user is asked about the cover of the first song.
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes, [&editor, &songs]() { editor.SetSongs(SongList() << songs.value(1)); });
    delete_cover_action->trigger();
    EXPECT_EQ(1, answer.shown());
    EXPECT_EQ(QStringList() << cover_filenames.value(0), answer.files());
  }
  ASSERT_TRUE(WaitFor([&editor, &songs]() { return editor.songs().count() == 1 && editor.songs().first().url() == songs.value(1).url(); }));

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  for (const QString &cover_filename : std::as_const(cover_filenames)) {
    EXPECT_TRUE(QFile::exists(cover_filename)) << cover_filename.toStdString();
  }

  QThreadPool::globalInstance()->waitForDone();

}

// The cover is deleted for the songs the user was asked about, also when the selected songs changed while the user was asked.
TEST_F(SongEditorTest, TagEditorDeletesCoverOfAskedSongs) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  SongList songs;
  QStringList cover_filenames;
  for (const QString &name : {u"a"_s, u"b"_s}) {
    Song song = CreateSong(temp_dir, name + u".mp3"_s);
    ASSERT_TRUE(song.IsEditable());
    song.set_source(Song::Source::Collection);
    const QString cover_filename = temp_dir.filePath(name + u".jpg"_s);
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::red);
    ASSERT_TRUE(image.save(cover_filename, "JPG"));
    song.set_art_manual(QUrl::fromLocalFile(cover_filename));
    songs << song;
    cover_filenames << cover_filename;
  }

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(songs));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 2; }));

  // The track selection dialog of the tag fetcher has a song list with the same name.
  QListWidget *song_list = nullptr;
  const QList<QListWidget*> song_lists = editor.findChildren<QListWidget*>(u"song_list"_s);
  for (QListWidget *list : song_lists) {
    if (list->window() == &editor) song_list = list;
  }
  ASSERT_NE(nullptr, song_list);

  // Songs from different albums, so the cover is only deleted for the selected song.
  song_list->clearSelection();
  song_list->item(1)->setSelected(true);
  LineEdit *album = editor.findChild<LineEdit*>(u"album"_s);
  ASSERT_NE(nullptr, album);
  album->setText(u"Other album"_s);
  ASSERT_NE(editor.songs().value(0).album(), editor.songs().value(1).album());

  song_list->clearSelection();
  song_list->item(0)->setSelected(true);

  AlbumCoverChoiceController *album_cover_choice_controller = editor.findChild<AlbumCoverChoiceController*>();
  ASSERT_NE(nullptr, album_cover_choice_controller);
  QAction *delete_cover_action = album_cover_choice_controller->delete_cover_action();
  ASSERT_TRUE(delete_cover_action->isEnabled());
  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes, [song_list]() {
      song_list->clearSelection();
      song_list->item(1)->setSelected(true);
    });
    delete_cover_action->trigger();
    EXPECT_EQ(1, answer.shown());
    EXPECT_EQ(QStringList() << cover_filenames.value(0), answer.files());
  }

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_FALSE(QFile::exists(cover_filenames.value(0)));
  EXPECT_TRUE(QFile::exists(cover_filenames.value(1)));

  QThreadPool::globalInstance()->waitForDone();

}

// Regression test: songs can share a cover file, when another cover file of one of the songs changed after the user was asked, that song kept the cover, but the shared file was deleted with the other song.
TEST_F(SongEditorTest, TagEditorKeepsSharedCoverFileWhenCoverFileChangedAfterAsking) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);
  const QString shared_cover_filename = temp_dir.filePath(u"shared.jpg"_s);
  const QString changed_cover_filename = temp_dir.filePath(u"changed.jpg"_s);
  ASSERT_TRUE(image.save(shared_cover_filename, "JPG"));
  ASSERT_TRUE(image.save(changed_cover_filename, "JPG"));

  Song changed_song = CreateSong(temp_dir, u"a.mp3"_s);
  Song unchanged_song = CreateSong(temp_dir, u"b.mp3"_s);
  ASSERT_TRUE(changed_song.IsEditable());
  ASSERT_TRUE(unchanged_song.IsEditable());
  changed_song.set_source(Song::Source::Collection);
  unchanged_song.set_source(Song::Source::Collection);
  changed_song.set_art_automatic(QUrl::fromLocalFile(changed_cover_filename));
  changed_song.set_art_manual(QUrl::fromLocalFile(shared_cover_filename));
  unchanged_song.set_art_manual(QUrl::fromLocalFile(shared_cover_filename));

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(SongList() << changed_song << unchanged_song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 2; }));

  AlbumCoverChoiceController *album_cover_choice_controller = editor.findChild<AlbumCoverChoiceController*>();
  ASSERT_NE(nullptr, album_cover_choice_controller);
  QAction *delete_cover_action = album_cover_choice_controller->delete_cover_action();
  ASSERT_TRUE(delete_cover_action->isEnabled());
  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
    delete_cover_action->trigger();
    EXPECT_EQ(1, answer.shown());
  }

  {
    QFile file(changed_cover_filename);
    ASSERT_TRUE(file.open(QIODevice::Append));
    ASSERT_EQ(3, file.write("new"));
  }

  // A kept cover is not embedded either, like a cover which is not embedded yet when the embedded cover checkbox is checked.
  // Changing the cover sets the checkbox from the song, so it's set after deleting the cover.
  QCheckBox *checkbox_embedded_cover = editor.findChild<QCheckBox*>(u"checkbox_embedded_cover"_s);
  ASSERT_NE(nullptr, checkbox_embedded_cover);
  checkbox_embedded_cover->setChecked(true);

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_TRUE(QFile::exists(shared_cover_filename));
  EXPECT_TRUE(QFile::exists(changed_cover_filename));
  EXPECT_EQ(QUrl::fromLocalFile(shared_cover_filename), editor.songs().value(0).art_manual());
  EXPECT_EQ(QUrl::fromLocalFile(shared_cover_filename), editor.songs().value(1).art_manual());
  for (const Song &editor_song : editor.songs()) {
    EXPECT_FALSE(editor_song.art_embedded());
    Song saved_song;
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(editor_song.url().toLocalFile(), saved_song).success());
    EXPECT_FALSE(saved_song.art_embedded());
  }

  QThreadPool::globalInstance()->waitForDone();

}

// Regression test: the embedded cover checkbox is from the selected song, so deleting the cover of a selected song without an embedded cover kept the embedded cover of another song of the album, which was handled as deleted.
TEST_F(SongEditorTest, TagEditorDeletesEmbeddedCoverOfOtherSongsOfAlbum) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song selected_song = CreateSong(temp_dir, u"a.mp3"_s);
  Song embedded_song = CreateSong(temp_dir, u"b.mp3"_s);
  ASSERT_TRUE(selected_song.IsEditable());
  ASSERT_TRUE(embedded_song.save_embedded_cover_supported());
  ASSERT_EQ(selected_song.album(), embedded_song.album());
  QImage embedded_cover(11, 13, QImage::Format_RGB32);
  embedded_cover.fill(Qt::green);
  ASSERT_TRUE(tagger_client_->SaveCoverBlocking(embedded_song.url().toLocalFile(), SaveTagCoverData(QString(), ImageUtils::SaveImageToJpegData(embedded_cover), u"image/jpeg"_s)).success());
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(embedded_song.url().toLocalFile(), embedded_song).success());
  ASSERT_TRUE(embedded_song.art_embedded());
  selected_song.set_source(Song::Source::Collection);
  embedded_song.set_source(Song::Source::Collection);
  const QString cover_filename = temp_dir.filePath(u"cover.jpg"_s);
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(image.save(cover_filename, "JPG"));
  selected_song.set_art_manual(QUrl::fromLocalFile(cover_filename));

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(SongList() << selected_song << embedded_song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 2; }));

  // The track selection dialog of the tag fetcher has a song list with the same name.
  QListWidget *song_list = nullptr;
  const QList<QListWidget*> song_lists = editor.findChildren<QListWidget*>(u"song_list"_s);
  for (QListWidget *list : song_lists) {
    if (list->window() == &editor) song_list = list;
  }
  ASSERT_NE(nullptr, song_list);
  song_list->clearSelection();
  song_list->item(0)->setSelected(true);

  AlbumCoverChoiceController *album_cover_choice_controller = editor.findChild<AlbumCoverChoiceController*>();
  ASSERT_NE(nullptr, album_cover_choice_controller);
  QAction *delete_cover_action = album_cover_choice_controller->delete_cover_action();
  ASSERT_TRUE(delete_cover_action->isEnabled());
  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
    delete_cover_action->trigger();
    EXPECT_EQ(1, answer.shown());
  }
  QCheckBox *checkbox_embedded_cover = editor.findChild<QCheckBox*>(u"checkbox_embedded_cover"_s);
  ASSERT_NE(nullptr, checkbox_embedded_cover);
  checkbox_embedded_cover->setChecked(false);

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_FALSE(QFile::exists(cover_filename));
  EXPECT_FALSE(editor.songs().value(1).art_embedded());
  Song saved_song;
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(embedded_song.url().toLocalFile(), saved_song).success());
  EXPECT_FALSE(saved_song.art_embedded());

  QThreadPool::globalInstance()->waitForDone();

}

// Regression test: a cover in the cache which was replaced by an embedded cover was not deleted with the embedded cover, so the replaced cover was used again.
// The cover in the cache is kept when it's still used by another song of the album, which is not in the editor.
TEST_F(SongEditorTest, TagEditorDeletesReplacedCoverInCache) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());
  const QString image_cache_dir = Song::ImageCacheDir(Song::Source::Collection);
  ASSERT_TRUE(QDir().mkpath(image_cache_dir));
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);

  for (const bool used_by_other_song : {false, true}) {
    SCOPED_TRACE(used_by_other_song);
    const QString album = u"Replaced Cover %1"_s.arg(static_cast<int>(used_by_other_song));
    const QString cover_filename = image_cache_dir + u'/' + QString::fromLatin1(CoverUtils::Sha1CoverHash(u"Replaced Artist"_s, album, -1).toHex()) + u".jpg"_s;
    ASSERT_TRUE(image.save(cover_filename, "JPG"));
    const QScopeGuard remove_cover([&cover_filename]() { QFile::remove(cover_filename); });

    SongList songs;
    for (int i = 0; i < 2; ++i) {
      Song song = CreateSong(temp_dir, u"%1-%2.mp3"_s.arg(static_cast<int>(used_by_other_song)).arg(i));
      const bool embedded = i == 0 || !used_by_other_song;
      // The editor reads the tags from the file again.
      song.set_artist(u"Replaced Artist"_s);
      song.set_albumartist(QString());
      song.set_album(album);
      song.set_disc(-1);
      ASSERT_TRUE(tagger_client_->WriteFileBlocking(song.url().toLocalFile(), song, TaggerClient::SaveOption::Tags).success());
      if (embedded) {
        ASSERT_TRUE(tagger_client_->SaveCoverBlocking(song.url().toLocalFile(), SaveTagCoverData(QString(), ImageUtils::SaveImageToJpegData(image), u"image/jpeg"_s)).success());
      }
      song.set_source(Song::Source::Collection);
      song.set_directory_id(1);
      song.set_art_embedded(embedded);
      songs << song;
    }
    collection_backend_->AddOrUpdateSongs(songs);
    const Song song = collection_backend_->GetSongsByUrl(songs.at(0).url()).value(0);
    ASSERT_TRUE(song.is_valid());
    ASSERT_TRUE(song.art_manual().isEmpty());

    SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
    TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
    ASSERT_TRUE(editor.SetSongs(SongList() << song));
    ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));
    AlbumCoverChoiceController *album_cover_choice_controller = editor.findChild<AlbumCoverChoiceController*>();
    ASSERT_NE(nullptr, album_cover_choice_controller);
    ASSERT_TRUE(album_cover_choice_controller->delete_cover_action()->isEnabled());
    album_cover_choice_controller->delete_cover_action()->trigger();

    QSignalSpy spy_accepted(&editor, &QDialog::accepted);
    editor.accept();
    ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));

    EXPECT_FALSE(editor.songs().value(0).art_embedded());
    EXPECT_EQ(used_by_other_song, QFile::exists(cover_filename));

    QThreadPool::globalInstance()->waitForDone();
  }

}

// A new cover is only set for the disc of the selected song, discs with different covers get their own cover files, in the album directory with a filename from the pattern the same cover is only saved once.
TEST_F(SongEditorTest, TagEditorSavesCoverForDiscs) {

  // The cover files are saved in the image cache, which is only redirected for the tests on Linux and BSD, keep them out of the users own cache on Windows and macOS.
  QStandardPaths::setTestModeEnabled(true);
  const auto restore_settings = qScopeGuard([]() {
    QStandardPaths::setTestModeEnabled(false);
    Settings().remove(QLatin1String(CoversSettings::kSettingsGroup));
  });

  struct TestCase {
    CoverOptions::CoverType cover_type;
    bool different_covers;
  };
  const QList<TestCase> test_cases = { { CoverOptions::CoverType::Cache, true }, { CoverOptions::CoverType::Album, true }, { CoverOptions::CoverType::Album, false } };
  for (const TestCase &test_case : test_cases) {
    const CoverOptions::CoverType cover_type = test_case.cover_type;
    {
      Settings s;
      s.beginGroup(CoversSettings::kSettingsGroup);
      s.setValue(CoversSettings::kSaveType, static_cast<int>(cover_type));
      s.setValue(CoversSettings::kSaveFilename, static_cast<int>(CoverOptions::CoverFilename::Pattern));
      s.setValue(CoversSettings::kSaveOverwrite, false);
      s.endGroup();
    }

    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());
    // Two songs of the first disc, and one song of the second disc.
    const QList<int> discs = QList<int>() << 1 << 1 << 2;
    SongList songs;
    for (int i = 0; i < discs.count(); ++i) {
      Song song = CreateSong(temp_dir, u"%1.mp3"_s.arg(i));
      ASSERT_TRUE(song.IsEditable());
      song.set_source(Song::Source::Collection);
      songs << song;
    }

    SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
    TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
    ASSERT_TRUE(editor.SetSongs(songs));
    ASSERT_TRUE(WaitFor([&editor, &songs]() { return editor.songs().count() == songs.count(); }));
    QListWidget *song_list = nullptr;
    const QList<QListWidget*> song_lists = editor.findChildren<QListWidget*>(u"song_list"_s);
    for (QListWidget *list : song_lists) {
      if (list->window() == &editor) song_list = list;
    }
    ASSERT_NE(nullptr, song_list);
    SpinBox *disc = editor.findChild<SpinBox*>(u"disc"_s);
    ASSERT_NE(nullptr, disc);
    QCheckBox *checkbox_embedded_cover = editor.findChild<QCheckBox*>(u"checkbox_embedded_cover"_s);
    ASSERT_NE(nullptr, checkbox_embedded_cover);

    for (int i = 0; i < discs.count(); ++i) {
      song_list->clearSelection();
      song_list->item(i)->setSelected(true);
      disc->setValue(discs.at(i));
      ASSERT_EQ(discs.at(i), editor.songs().value(i).disc());
    }
    const auto cover_size = [&discs, &test_case](const int i) { return QSize(test_case.different_covers ? 30 + discs.at(i) : 30, 20); };
    // Setting the cover for the first song also sets it for the other song of the first disc.
    for (const int i : {0, 2}) {
      song_list->clearSelection();
      song_list->item(i)->setSelected(true);
      QImage cover(cover_size(i), QImage::Format_RGB32);
      cover.fill(Qt::blue);
      ASSERT_NO_FATAL_FAILURE(DropImageOnCover(&editor, cover));
    }
    checkbox_embedded_cover->setChecked(false);

    QSignalSpy spy_accepted(&editor, &QDialog::accepted);
    editor.accept();
    ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));

    const SongList saved_songs = editor.songs();
    ASSERT_EQ(discs.count(), saved_songs.count());
    EXPECT_EQ(saved_songs.at(0).art_manual(), saved_songs.at(1).art_manual());
    for (int i = 0; i < discs.count(); ++i) {
      QImage saved_cover;
      EXPECT_TRUE(saved_cover.load(saved_songs.at(i).art_manual().toLocalFile())) << i;
      EXPECT_EQ(cover_size(i), saved_cover.size()) << i;
    }

    const QStringList album_covers = QDir(temp_dir.path()).entryList(QStringList() << u"*.jpg"_s, QDir::Files);
    if (cover_type == CoverOptions::CoverType::Cache) {
      EXPECT_NE(saved_songs.at(0).art_manual(), saved_songs.at(2).art_manual());
      EXPECT_TRUE(album_covers.isEmpty()) << album_covers.join(u", "_s).toStdString();
      for (const Song &song : saved_songs) {
        QFile::remove(song.art_manual().toLocalFile());
      }
    }
    else {
      EXPECT_EQ(test_case.different_covers, saved_songs.at(0).art_manual() != saved_songs.at(2).art_manual());
      EXPECT_EQ(test_case.different_covers ? 2 : 1, album_covers.count()) << album_covers.join(u", "_s).toStdString();
    }
    QThreadPool::globalInstance()->waitForDone();
  }

}

// Regression test: a new cover saved for one album could be saved to the cover file which was deleted for another album, and then the new cover was deleted.
TEST_F(SongEditorTest, TagEditorKeepsNewCoverSavedToDeletedCoverFile) {

  // The cover file is saved in the image cache, which is only redirected for the tests on Linux and BSD, keep it out of the users own cache on Windows and macOS.
  QStandardPaths::setTestModeEnabled(true);

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song new_cover_song = CreateSong(temp_dir, u"a.mp3"_s);
  Song deleted_cover_song = CreateSong(temp_dir, u"b.mp3"_s);
  ASSERT_TRUE(new_cover_song.IsEditable());
  ASSERT_TRUE(deleted_cover_song.IsEditable());
  ASSERT_FALSE(new_cover_song.effective_albumartist().isEmpty());
  ASSERT_FALSE(new_cover_song.album().isEmpty());
  new_cover_song.set_source(Song::Source::Collection);
  deleted_cover_song.set_source(Song::Source::Collection);

  // The new cover of the first song is saved to the same file as the cover of the second song, the covers are saved in the album cover cache by default.
  CoverOptions cover_options;
  cover_options.cover_type = CoverOptions::CoverType::Cache;
  const QString cover_filename = CoverUtils::CoverFilePath(cover_options, new_cover_song.source(), new_cover_song.effective_albumartist(), new_cover_song.album(), new_cover_song.disc(), QString(), QString(), QUrl(), u"jpg"_s);
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(image.save(cover_filename, "JPG"));
  deleted_cover_song.set_art_manual(QUrl::fromLocalFile(cover_filename));

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(SongList() << new_cover_song << deleted_cover_song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 2; }));

  // The track selection dialog of the tag fetcher has a song list with the same name.
  QListWidget *song_list = nullptr;
  const QList<QListWidget*> song_lists = editor.findChildren<QListWidget*>(u"song_list"_s);
  for (QListWidget *list : song_lists) {
    if (list->window() == &editor) song_list = list;
  }
  ASSERT_NE(nullptr, song_list);

  // Songs from different albums, the cover of the second song is deleted, and the first song gets a new cover.
  song_list->clearSelection();
  song_list->item(1)->setSelected(true);
  LineEdit *album = editor.findChild<LineEdit*>(u"album"_s);
  ASSERT_NE(nullptr, album);
  album->setText(u"Other album"_s);
  ASSERT_NE(editor.songs().value(0).album(), editor.songs().value(1).album());

  AlbumCoverChoiceController *album_cover_choice_controller = editor.findChild<AlbumCoverChoiceController*>();
  ASSERT_NE(nullptr, album_cover_choice_controller);
  QAction *delete_cover_action = album_cover_choice_controller->delete_cover_action();
  ASSERT_TRUE(delete_cover_action->isEnabled());
  {
    // The cover file is in the cache, so the user is not asked.
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
    delete_cover_action->trigger();
    EXPECT_EQ(0, answer.shown());
  }

  song_list->clearSelection();
  song_list->item(0)->setSelected(true);
  QImage new_cover(37, 23, QImage::Format_RGB32);
  new_cover.fill(Qt::blue);
  ASSERT_NO_FATAL_FAILURE(DropImageOnCover(&editor, new_cover));
  // Changing the cover sets the checkbox from the song, so it's set after dropping the image.
  QCheckBox *checkbox_embedded_cover = editor.findChild<QCheckBox*>(u"checkbox_embedded_cover"_s);
  ASSERT_NE(nullptr, checkbox_embedded_cover);
  checkbox_embedded_cover->setChecked(false);

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_EQ(QUrl::fromLocalFile(cover_filename), editor.songs().value(0).art_manual());
  EXPECT_TRUE(editor.songs().value(1).art_manual().isEmpty());
  QImage saved_cover;
  ASSERT_TRUE(saved_cover.load(cover_filename));
  EXPECT_EQ(new_cover.size(), saved_cover.size());

  QFile::remove(cover_filename);
  QThreadPool::globalInstance()->waitForDone();

  QStandardPaths::setTestModeEnabled(false);

}

#ifndef Q_OS_WIN
// The cover files which could not be deleted are kept as cover of the song, and the errors are shown.
TEST_F(SongEditorTest, TagEditorKeepsCoverFileWhichCantBeDeleted) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song song = CreateSong(temp_dir);
  ASSERT_TRUE(song.IsEditable());
  song.set_source(Song::Source::Collection);
  // A file in a read-only directory can't be deleted.
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"covers"_s));
  const QString covers_path = temp_dir.filePath(u"covers"_s);
  const QString cover_filename = temp_dir.filePath(u"covers/cover.jpg"_s);
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(image.save(cover_filename, "JPG"));
  song.set_art_manual(QUrl::fromLocalFile(cover_filename));
  const QString automatic_cover_filename = temp_dir.filePath(u"covers/automatic.jpg"_s);
  ASSERT_TRUE(image.save(automatic_cover_filename, "JPG"));
  song.set_art_automatic(QUrl::fromLocalFile(automatic_cover_filename));
  ASSERT_TRUE(QFile::setPermissions(covers_path, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
  const auto restore_permissions = qScopeGuard([&covers_path]() { QFile::setPermissions(covers_path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner); });
  {
    QFile file(temp_dir.filePath(u"covers/test"_s));
    if (file.open(QIODevice::WriteOnly)) {
      GTEST_SKIP() << "The directory can be written without permissions, like when running as root.";
    }
  }

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(SongList() << song));
  ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 1; }));

  AlbumCoverChoiceController *album_cover_choice_controller = editor.findChild<AlbumCoverChoiceController*>();
  ASSERT_NE(nullptr, album_cover_choice_controller);
  QAction *delete_cover_action = album_cover_choice_controller->delete_cover_action();
  ASSERT_TRUE(delete_cover_action->isEnabled());
  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
    delete_cover_action->trigger();
    EXPECT_EQ(1, answer.shown());
  }

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  QSignalSpy spy_error(&editor, &SongEditor::Error);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
  EXPECT_TRUE(QFile::exists(cover_filename));
  EXPECT_TRUE(QFile::exists(automatic_cover_filename));
  EXPECT_EQ(QUrl::fromLocalFile(cover_filename), editor.songs().first().art_manual());
  EXPECT_EQ(QUrl::fromLocalFile(automatic_cover_filename), editor.songs().first().art_automatic());
  EXPECT_EQ(2, spy_error.count());

  QThreadPool::globalInstance()->waitForDone();

}
#endif

// Regression test: the cover file of a song was embedded when saving, after the cover file was deleted for another album which shares it, then the cover was not embedded.
// The shared cover file was only read before deleting it when the paths were the same.
TEST_F(SongEditorTest, TagEditorEmbedsCoverFileDeletedForAnotherAlbum) {

  // The cover file can also be shared through another path, like through a directory with a symbolic link.
  struct SharedPath {
    const char *description;
    QString path;
  };
  QList<SharedPath> shared_paths = {{"The same path", QString()}, {"A path with ..", u"covers/../covers"_s}};
#ifndef Q_OS_WIN
  shared_paths << SharedPath{"A symbolic link to the directory", u"link"_s};
#endif
  for (const SharedPath &shared_path : std::as_const(shared_paths)) {
    SCOPED_TRACE(shared_path.description);

    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());
    ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"covers"_s));
#ifndef Q_OS_WIN
    ASSERT_TRUE(QFile::link(temp_dir.filePath(u"covers"_s), temp_dir.filePath(u"link"_s)));
#endif
    Song embedded_cover_song = CreateSong(temp_dir, u"a.mp3"_s);
    Song deleted_cover_song = CreateSong(temp_dir, u"b.mp3"_s);
    ASSERT_TRUE(embedded_cover_song.save_embedded_cover_supported());
    ASSERT_FALSE(embedded_cover_song.art_embedded());
    const QString shared_cover_filename = temp_dir.filePath(u"covers/shared.jpg"_s);
    const QString embedded_cover_filename = shared_path.path.isEmpty() ? shared_cover_filename : temp_dir.filePath(shared_path.path + u"/shared.jpg"_s);
    QImage image(17, 19, QImage::Format_RGB32);
    image.fill(Qt::red);
    ASSERT_TRUE(image.save(shared_cover_filename, "JPG"));
    embedded_cover_song.set_source(Song::Source::Collection);
    embedded_cover_song.set_art_manual(QUrl::fromLocalFile(embedded_cover_filename));
    deleted_cover_song.set_source(Song::Source::Collection);
    deleted_cover_song.set_art_manual(QUrl::fromLocalFile(shared_cover_filename));

    SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
    TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
    ASSERT_TRUE(editor.SetSongs(SongList() << embedded_cover_song << deleted_cover_song));
    ASSERT_TRUE(WaitFor([&editor]() { return editor.songs().count() == 2; }));

    // The track selection dialog of the tag fetcher has a song list with the same name.
    QListWidget *song_list = nullptr;
    const QList<QListWidget*> song_lists = editor.findChildren<QListWidget*>(u"song_list"_s);
    for (QListWidget *list : song_lists) {
      if (list->window() == &editor) song_list = list;
    }
    ASSERT_NE(nullptr, song_list);

    // Songs from different albums, the cover of the second song is deleted.
    song_list->clearSelection();
    song_list->item(1)->setSelected(true);
    LineEdit *album = editor.findChild<LineEdit*>(u"album"_s);
    ASSERT_NE(nullptr, album);
    album->setText(u"Other album"_s);
    ASSERT_NE(editor.songs().value(0).album(), editor.songs().value(1).album());

    AlbumCoverChoiceController *album_cover_choice_controller = editor.findChild<AlbumCoverChoiceController*>();
    ASSERT_NE(nullptr, album_cover_choice_controller);
    QAction *delete_cover_action = album_cover_choice_controller->delete_cover_action();
    ASSERT_TRUE(delete_cover_action->isEnabled());
    {
      DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
      delete_cover_action->trigger();
      EXPECT_EQ(1, answer.shown());
    }

    // The cover of the first song is embedded when saving.
    song_list->clearSelection();
    song_list->item(0)->setSelected(true);
    QCheckBox *checkbox_embedded_cover = editor.findChild<QCheckBox*>(u"checkbox_embedded_cover"_s);
    ASSERT_NE(nullptr, checkbox_embedded_cover);
    checkbox_embedded_cover->setChecked(true);

    QSignalSpy spy_accepted(&editor, &QDialog::accepted);
    editor.accept();
    ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));
    EXPECT_FALSE(QFile::exists(shared_cover_filename));
    EXPECT_TRUE(editor.songs().value(1).art_manual().isEmpty());
    QImage embedded_cover;
    ASSERT_TRUE(tagger_client_->LoadCoverImageBlocking(embedded_cover_song.url().toLocalFile(), embedded_cover).success());
    EXPECT_EQ(image.size(), embedded_cover.size());

    QThreadPool::globalInstance()->waitForDone();
  }

}

// Regression test: a new cover for a song of a compilation was only set for the other songs of the compilation with the same artist, and also for another album by that artist with the same name.
TEST_F(SongEditorTest, TagEditorSetsCoverForCompilation) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  // Two songs of a compilation, and an album by the artist of the first song.
  const QStringList artists = QStringList() << u"First"_s << u"Second"_s << u"First"_s;
  SongList songs;
  for (int i = 0; i < artists.count(); ++i) {
    Song song = CreateSong(temp_dir, u"%1.mp3"_s.arg(i));
    ASSERT_TRUE(song.IsEditable());
    song.set_source(Song::Source::Collection);
    song.set_artist(artists.at(i));
    song.set_albumartist(QString());
    song.set_album(u"Hits"_s);
    song.set_compilation(i < 2);
    song.set_id(i + 1);
    song.set_directory_id(1);
    songs << song;
    // The tags are read from the file again.
    ASSERT_TRUE(tagger_client_->WriteFileBlocking(song.url().toLocalFile(), song, TaggerClient::SaveOption::Tags, SaveTagCoverData()).success());
  }

  SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
  TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
  ASSERT_TRUE(editor.SetSongs(songs));
  ASSERT_TRUE(WaitFor([&editor, &songs]() { return editor.songs().count() == songs.count(); }));
  QListWidget *song_list = nullptr;
  const QList<QListWidget*> song_lists = editor.findChildren<QListWidget*>(u"song_list"_s);
  for (QListWidget *list : song_lists) {
    if (list->window() == &editor) song_list = list;
  }
  ASSERT_NE(nullptr, song_list);
  QCheckBox *checkbox_embedded_cover = editor.findChild<QCheckBox*>(u"checkbox_embedded_cover"_s);
  ASSERT_NE(nullptr, checkbox_embedded_cover);
  ASSERT_TRUE(editor.songs().value(0).is_compilation());
  ASSERT_FALSE(editor.songs().value(2).is_compilation());

  song_list->clearSelection();
  song_list->item(0)->setSelected(true);
  QImage cover(30, 20, QImage::Format_RGB32);
  cover.fill(Qt::blue);
  ASSERT_NO_FATAL_FAILURE(DropImageOnCover(&editor, cover));
  checkbox_embedded_cover->setChecked(true);

  QSignalSpy spy_accepted(&editor, &QDialog::accepted);
  editor.accept();
  ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));

  for (int i = 0; i < songs.count(); ++i) {
    QImage embedded_cover;
    const bool has_cover = tagger_client_->LoadCoverImageBlocking(songs.at(i).url().toLocalFile(), embedded_cover).success() && !embedded_cover.isNull();
    EXPECT_EQ(i < 2, has_cover) << i;
  }
  QThreadPool::globalInstance()->waitForDone();

}

// Regression test: when embedding the cover was selected, the songs which don't support embedded covers still got a cover file in the album directory, but an existing file was overwritten, also when overwriting was turned off.
TEST_F(SongEditorTest, TagEditorKeepsExistingCoverFileWhenEmbeddingCover) {

  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });
  {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(CoverOptions::CoverType::Album));
    s.setValue(CoversSettings::kSaveFilename, static_cast<int>(CoverOptions::CoverFilename::Pattern));
    s.setValue(CoversSettings::kSavePattern, u"cover"_s);
    s.setValue(CoversSettings::kSaveOverwrite, false);
    s.endGroup();
  }

  for (const bool embedded_cover : {true, false}) {
    SCOPED_TRACE(embedded_cover);

    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());
    const Song song_mp3 = CreateSong(temp_dir);
    ASSERT_TRUE(song_mp3.IsEditable());
    ASSERT_TRUE(song_mp3.save_embedded_cover_supported());

    // A copy of the song in a file type which doesn't support saving embedded covers, with the same tags.
    const QString filename_wavpack = temp_dir.filePath(u"song.wv"_s);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.wv"_s, filename_wavpack));
    ASSERT_TRUE(QFile::setPermissions(filename_wavpack, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
    ASSERT_TRUE(tagger_client_->WriteFileBlocking(filename_wavpack, song_mp3, TaggerClient::SaveOption::Tags).success());
    Song song_wavpack(Song::Source::LocalFile);
    ASSERT_TRUE(tagger_client_->ReadFileBlocking(filename_wavpack, song_wavpack).success());
    ASSERT_FALSE(song_wavpack.save_embedded_cover_supported());
    ASSERT_EQ(song_mp3.album(), song_wavpack.album());

    const QString existing_cover_filename = temp_dir.filePath(u"cover.jpg"_s);
    QImage existing_cover(50, 40, QImage::Format_RGB32);
    existing_cover.fill(Qt::green);
    ASSERT_TRUE(existing_cover.save(existing_cover_filename));

    SongList songs = SongList() << song_mp3 << song_wavpack;
    for (Song &song : songs) {
      song.set_source(Song::Source::Collection);
    }

    SharedPtr<AlbumCoverLoader> albumcover_loader = make_shared<AlbumCoverLoader>(tagger_client_);
    TagEditor editor(make_shared<NetworkAccessManager>(), tagger_client_, collection_backend_, albumcover_loader, make_shared<CurrentAlbumCoverLoader>(albumcover_loader), make_shared<CoverProviders>(), lyrics_providers_, make_shared<StreamingServices>());
    ASSERT_TRUE(editor.SetSongs(songs));
    ASSERT_TRUE(WaitFor([&editor, &songs]() { return editor.songs().count() == songs.count(); }));
    QCheckBox *checkbox_embedded_cover = editor.findChild<QCheckBox*>(u"checkbox_embedded_cover"_s);
    ASSERT_NE(nullptr, checkbox_embedded_cover);

    // The cover is set for both songs, they are on the same disc.
    QImage new_cover(37, 23, QImage::Format_RGB32);
    new_cover.fill(Qt::red);
    ASSERT_NO_FATAL_FAILURE(DropImageOnCover(&editor, new_cover));
    checkbox_embedded_cover->setChecked(embedded_cover);

    QSignalSpy spy_accepted(&editor, &QDialog::accepted);
    editor.accept();
    ASSERT_TRUE(WaitFor([&spy_accepted]() { return spy_accepted.count() > 0; }));

    EXPECT_EQ(existing_cover.size(), QImage(existing_cover_filename).size());
    const SongList saved_songs = editor.songs();
    ASSERT_EQ(songs.count(), saved_songs.count());
    EXPECT_EQ(new_cover.size(), QImage(saved_songs.at(1).art_manual().toLocalFile()).size());

    // The cover is still embedded in the song which supports it.
    QImage saved_embedded_cover;
    EXPECT_EQ(embedded_cover, tagger_client_->LoadCoverImageBlocking(song_mp3.url().toLocalFile(), saved_embedded_cover).success() && saved_embedded_cover.size() == new_cover.size());

    QThreadPool::globalInstance()->waitForDone();
  }

}

}  // namespace
