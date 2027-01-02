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

#include <QApplication>
#include <QString>
#include <QStringList>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>
#include <QLineEdit>
#include <QPushButton>
#include <QDialogButtonBox>
#include <QMessageBox>
#include <QWidget>

#include "settings/settings.h"
#include "constants/playlistsettings.h"
#include "dialogs/saveplaylistsdialog.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class SavePlaylistsDialogTest : public ::testing::Test {
 protected:
  void SetUp() override {

    ASSERT_TRUE(temp_dir_.isValid());

    // The path saved by an earlier test would otherwise be shown in the dialog.
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.remove(PlaylistSettings::kLastSaveAllPath);
    s.endGroup();

  }

  // Enters the path in the dialog and clicks OK, a warning shown for the path is closed.
  void ClickOk(SavePlaylistsDialog &dialog, const QString &path) {

    QLineEdit *lineedit_path = dialog.findChild<QLineEdit*>(u"lineedit_path"_s);
    ASSERT_TRUE(lineedit_path);
    QDialogButtonBox *buttonbox = dialog.findChild<QDialogButtonBox*>(u"buttonBox"_s);
    ASSERT_TRUE(buttonbox);

    QTimer *timer = new QTimer(&dialog);
    QObject::connect(timer, &QTimer::timeout, timer, [this, timer]() {
      QMessageBox *messagebox = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
      if (!messagebox) return;
      timer->stop();
      warned_ = true;
      warning_parent_ = messagebox->parentWidget();
      warning_title_ = messagebox->windowTitle();
      messagebox->button(QMessageBox::Ok)->click();
    });
    timer->start(10);

    lineedit_path->setText(path);
    buttonbox->button(QDialogButtonBox::Ok)->click();
    timer->stop();

  }

  static QString SavedPath() {

    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    const QString path = s.value(PlaylistSettings::kLastSaveAllPath).toString();
    s.endGroup();
    return path;

  }

  QTemporaryDir temp_dir_;
  bool warned_ = false;
  QWidget *warning_parent_ = nullptr;
  QString warning_title_;
};

TEST_F(SavePlaylistsDialogTest, DirectoryIsAccepted) {

  SavePlaylistsDialog dialog(QStringList() << u"m3u"_s, u"m3u"_s);
  ClickOk(dialog, temp_dir_.path());

  EXPECT_FALSE(warned_);
  EXPECT_EQ(QDialog::Accepted, dialog.result());
  EXPECT_EQ(temp_dir_.path(), dialog.path());
  EXPECT_EQ(temp_dir_.path(), SavedPath());

}

// Regression test: a file was accepted as the directory for the playlists, and saved as the directory to show the next time, so saving every playlist in it failed.
TEST_F(SavePlaylistsDialogTest, FileIsNotAccepted) {

  const QString filename = temp_dir_.filePath(u"file"_s);
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.close();

  SavePlaylistsDialog dialog(QStringList() << u"m3u"_s, u"m3u"_s);
  ClickOk(dialog, filename);

  EXPECT_TRUE(warned_);
  EXPECT_NE(QDialog::Accepted, dialog.result());
  EXPECT_TRUE(SavedPath().isEmpty());

  // The warning is shown over the dialog, with the title of the dialog.
  // On macOS, QMessageBox ignores the title.
  EXPECT_EQ(&dialog, warning_parent_);
#ifndef Q_OS_MACOS
  EXPECT_EQ(dialog.windowTitle(), warning_title_);
#endif

}

// Regression test: OK could be clicked without a directory, which did nothing.
TEST_F(SavePlaylistsDialogTest, OkIsDisabledWithoutDirectory) {

  SavePlaylistsDialog dialog(QStringList() << u"m3u"_s, u"m3u"_s);
  QLineEdit *lineedit_path = dialog.findChild<QLineEdit*>(u"lineedit_path"_s);
  ASSERT_TRUE(lineedit_path);
  QDialogButtonBox *buttonbox = dialog.findChild<QDialogButtonBox*>(u"buttonBox"_s);
  ASSERT_TRUE(buttonbox);
  QPushButton *ok = buttonbox->button(QDialogButtonBox::Ok);
  ASSERT_TRUE(ok);

  // The home directory is shown when no directory was saved.
  EXPECT_TRUE(ok->isEnabled());

  lineedit_path->clear();
  EXPECT_FALSE(ok->isEnabled());

  lineedit_path->setText(temp_dir_.path());
  EXPECT_TRUE(ok->isEnabled());

}

}  // namespace
