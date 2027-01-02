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

#include "gtest_include.h"

#include <QString>
#include <QStringList>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QComboBox>
#include <QPushButton>
#include <QDialogButtonBox>
#include <QScopeGuard>

#include "core/song.h"
#include "settings/settings.h"
#include "constants/transcodersettings.h"
#include "transcoder/transcoder.h"
#include "transcoder/transcodedialog.h"

using namespace Qt::Literals::StringLiterals;

namespace {

QStringList ListedFilenames(const TranscodeDialog &dialog) {

  QStringList filenames;
  const QTreeWidget *files = dialog.findChild<QTreeWidget*>();
  if (!files) return filenames;
  for (int i = 0; i < files->topLevelItemCount(); ++i) {
    filenames << files->topLevelItem(i)->data(0, Qt::UserRole).toString();
  }
  return filenames;

}

Song::FileType CurrentFiletype(const TranscodeDialog &dialog) {

  const QComboBox *format = dialog.findChild<QComboBox*>(u"format"_s);
  if (!format) return Song::FileType::Unknown;
  return format->currentData().value<TranscoderPreset>().filetype_;

}

}  // namespace

// Regression test: the tracks of a CUE sheet are in one audio file, and the file was added once for each track, so the whole file was transcoded once for each track.
TEST(TranscodeDialogTest, FileAddedOnce) {

  TranscodeDialog dialog(nullptr);
  dialog.SetFilenames(QStringList() << u"/music/album.flac"_s << u"/music/album.flac"_s << u"/music/song.flac"_s);
  EXPECT_EQ(QStringList() << u"/music/album.flac"_s << u"/music/song.flac"_s, ListedFilenames(dialog));

  // Files which are already listed aren't added again.
  dialog.SetFilenames(QStringList() << u"/music/song.flac"_s << u"/music/other.flac"_s);
  EXPECT_EQ(QStringList() << u"/music/album.flac"_s << u"/music/song.flac"_s << u"/music/other.flac"_s, ListedFilenames(dialog));

}

// Regression test: importing a directory added the files which were already listed again, like when the directory was imported again, so they were transcoded again, to another output file.
TEST(TranscodeDialogTest, ImportedFileAddedOnce) {

  TranscodeDialog dialog(nullptr);
  dialog.SetFilenames(QStringList() << u"/music/album/song.flac"_s);
  dialog.SetImportFilenames(QStringList() << u"/music/album/song.flac"_s << u"/music/album/other.flac"_s, u"/music"_s);
  EXPECT_EQ(QStringList() << u"/music/album/song.flac"_s << u"/music/album/other.flac"_s, ListedFilenames(dialog));

  dialog.SetImportFilenames(QStringList() << u"/music/album/song.flac"_s << u"/music/album/other.flac"_s, u"/music"_s);
  EXPECT_EQ(QStringList() << u"/music/album/song.flac"_s << u"/music/album/other.flac"_s, ListedFilenames(dialog));

}

// A file which is listed without an output directory gets the output directory when a directory with it is imported, so the directory structure is kept, a file which was imported keeps its output directory.
TEST(TranscodeDialogTest, ImportedFileAlreadyListedGetsOutputDirectory) {

  TranscodeDialog dialog(nullptr);
  dialog.SetFilenames(QStringList() << u"/music/album/song.flac"_s);
  dialog.SetImportFilenames(QStringList() << u"/music/album/song.flac"_s, u"/music"_s);
  dialog.SetImportFilenames(QStringList() << u"/music/album/song.flac"_s, u"/music/album"_s);

  const QTreeWidget *files = dialog.findChild<QTreeWidget*>();
  ASSERT_TRUE(files);
  ASSERT_EQ(1, files->topLevelItemCount());
  EXPECT_EQ(u"music/album"_s, files->topLevelItem(0)->data(2, Qt::UserRole).toString());
  EXPECT_EQ(u"music/album"_s, files->topLevelItem(0)->text(2));

}

// Regression test: importing a directory also added the playlists, like CUE sheets, which can't be transcoded, so each of them was reported as failed.
TEST(TranscodeDialogTest, ImportAddsOnlyAudioFiles) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"album"_s));
  const QStringList filenames = QStringList() << u"song.flac"_s << u"album/song.mp3"_s << u"album/album.cue"_s << u"list.m3u"_s << u"list.pls"_s << u"list.xspf"_s << u"list.asx"_s;
  for (const QString &filename : filenames) {
    QFile file(temp_dir.filePath(filename));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  QStringList imported_filenames = TranscodeDialog::AudioFilesInDirectory(temp_dir.path());
  imported_filenames.sort();
  EXPECT_EQ(QStringList() << temp_dir.filePath(u"album/song.mp3"_s) << temp_dir.filePath(u"song.flac"_s), imported_filenames);

}

TEST(TranscodeDialogTest, ReplaceExtension) {

  EXPECT_EQ(u"/music/song.mp3"_s, TranscodeDialog::ReplaceExtension(u"/music/song.flac"_s, u"mp3"_s));
  EXPECT_EQ(u"/music/song.live.mp3"_s, TranscodeDialog::ReplaceExtension(u"/music/song.live.flac"_s, u"mp3"_s));
  EXPECT_EQ(u"song.mp3"_s, TranscodeDialog::ReplaceExtension(u"song.flac"_s, u"mp3"_s));

}

// Regression test: the part of the path after the last dot was removed, so the output path of a file without an extension was the name of a hidden file, or a path in another directory when a directory name had a dot.
TEST(TranscodeDialogTest, ReplaceExtensionAddsExtensionToFileWithoutExtension) {

  EXPECT_EQ(u"/music/song.mp3"_s, TranscodeDialog::ReplaceExtension(u"/music/song"_s, u"mp3"_s));
  EXPECT_EQ(u"song.mp3"_s, TranscodeDialog::ReplaceExtension(u"song"_s, u"mp3"_s));
  EXPECT_EQ(u"/music/Album Vol. 1/song.mp3"_s, TranscodeDialog::ReplaceExtension(u"/music/Album Vol. 1/song"_s, u"mp3"_s));
  EXPECT_EQ(u"/music/Album Vol. 1/song.mp3"_s, TranscodeDialog::ReplaceExtension(u"/music/Album Vol. 1/song.flac"_s, u"mp3"_s));

}

// A file name starting with a dot, like a hidden file, keeps its name.
TEST(TranscodeDialogTest, ReplaceExtensionKeepsHiddenFileName) {

  EXPECT_EQ(u"/music/.song.mp3"_s, TranscodeDialog::ReplaceExtension(u"/music/.song"_s, u"mp3"_s));
  EXPECT_EQ(u".song.mp3"_s, TranscodeDialog::ReplaceExtension(u".song"_s, u"mp3"_s));
  EXPECT_EQ(u"/music/.song.mp3"_s, TranscodeDialog::ReplaceExtension(u"/music/.song.flac"_s, u"mp3"_s));

}

// Regression test: the codec of the last output format was saved, and FLAC has the same codec as Ogg FLAC, so FLAC was selected the next time when Ogg FLAC was used.
TEST(TranscodeDialogTest, LastOutputFormatIsRestored) {

  const auto remove_settings = qScopeGuard([]() {
    Settings s;
    s.remove(QLatin1String(TranscoderSettings::kSettingsGroup));
  });

  for (const Song::FileType filetype : {Song::FileType::OggFlac, Song::FileType::FLAC}) {
    {
      TranscodeDialog dialog(nullptr);
      QComboBox *format = dialog.findChild<QComboBox*>(u"format"_s);
      ASSERT_TRUE(format);
      int filetype_index = -1;
      for (int i = 0; i < format->count(); ++i) {
        if (format->itemData(i).value<TranscoderPreset>().filetype_ == filetype) filetype_index = i;
      }
      ASSERT_NE(-1, filetype_index);
      format->setCurrentIndex(filetype_index);
      // No files are listed, so nothing is transcoded.
      QDialogButtonBox *button_box = dialog.findChild<QDialogButtonBox*>();
      ASSERT_TRUE(button_box);
      QPushButton *start_button = nullptr;
      const QList<QAbstractButton*> buttons = button_box->buttons();
      for (QAbstractButton *button : buttons) {
        if (button_box->buttonRole(button) == QDialogButtonBox::ActionRole) start_button = qobject_cast<QPushButton*>(button);
      }
      ASSERT_TRUE(start_button);
      start_button->click();
    }
    TranscodeDialog dialog(nullptr);
    EXPECT_EQ(filetype, CurrentFiletype(dialog));
  }

}

// The codec saved by older versions is still used.
TEST(TranscodeDialogTest, LastOutputFormatFromCodecIsRestored) {

  const auto remove_settings = qScopeGuard([]() {
    Settings s;
    s.remove(QLatin1String(TranscoderSettings::kSettingsGroup));
  });

  {
    Settings s;
    s.beginGroup(TranscoderSettings::kSettingsGroup);
    s.setValue(u"last_output_format"_s, u"audio/x-opus"_s);
    s.endGroup();
  }

  TranscodeDialog dialog(nullptr);
  EXPECT_EQ(Song::FileType::OggOpus, CurrentFiletype(dialog));

}
