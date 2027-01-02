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

#include "gtest_include.h"

#include <QString>
#include <QStringList>
#include <QFile>
#include <QDir>
#include <QTemporaryDir>
#include <QTest>
#include <QApplication>
#include <QDialogButtonBox>
#include <QWidget>
#include <QAbstractItemModel>
#include <QFileSystemModel>
#include <QLineEdit>
#include <QToolButton>
#include <QListView>

#include "fileview/fileview.h"
#include "fileview/fileviewlist.h"
#include "deleteconfirmationanswer.h"

using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static

namespace {

constexpr int kTimeout = 10000;

TEST(FileViewTest, PathIsInsideRoot) {

  EXPECT_TRUE(FileView::PathIsInsideRoot(u"/home/user/Music"_s, u"/home/user/Music"_s));
  EXPECT_TRUE(FileView::PathIsInsideRoot(u"/home/user/Music/Artist/Album"_s, u"/home/user/Music"_s));
  EXPECT_TRUE(FileView::PathIsInsideRoot(u"/home/user/Music/Artist"_s, u"/home/user/Music/"_s));
  EXPECT_FALSE(FileView::PathIsInsideRoot(u"/home/user/MusicVideos"_s, u"/home/user/Music"_s));
  EXPECT_FALSE(FileView::PathIsInsideRoot(u"/home/user"_s, u"/home/user/Music"_s));
  EXPECT_FALSE(FileView::PathIsInsideRoot(QString(), u"/home/user/Music"_s));

}

TEST(FileViewTest, PathIsInsideRootDirectory) {

  // The root directory ends with a separator already.
  EXPECT_TRUE(FileView::PathIsInsideRoot(u"/"_s, u"/"_s));
  EXPECT_TRUE(FileView::PathIsInsideRoot(u"/home/user"_s, u"/"_s));

}

TEST(FileViewTest, PathIsInsideRootWindowsPaths) {

  // QDir::cleanPath() converts the backslashes to '/' on Windows, so compare the paths as they are after that on all platforms.
  EXPECT_TRUE(FileView::PathIsInsideRoot(u"C:/Users/user/Music/Artist"_s, u"C:/Users/user/Music"_s));
  EXPECT_TRUE(FileView::PathIsInsideRoot(u"C:/Users/user/Music"_s, u"C:/"_s));
  EXPECT_FALSE(FileView::PathIsInsideRoot(u"C:/Users/user/MusicVideos"_s, u"C:/Users/user/Music"_s));
#ifdef Q_OS_WIN32
  EXPECT_TRUE(FileView::PathIsInsideRoot(u"C:\\Users\\user\\Music\\Artist"_s, u"C:\\Users\\user\\Music"_s));
  EXPECT_TRUE(FileView::PathIsInsideRoot(u"c:/users/user/music/Artist"_s, u"C:/Users/user/Music"_s));
#endif

}

// Regression test: going back selected the file selected before with a model index which was kept, the file system model frees its item when the file is deleted, so the index pointed to freed memory.
TEST(FileViewTest, BackAfterSelectedFileWasDeleted) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString dir_parent = QDir::cleanPath(temp_dir.path());
  const QString dir_album = dir_parent + u"/album"_s;
  ASSERT_TRUE(QDir().mkpath(dir_album));
  const QString filename = dir_album + u"/song.mp3"_s;
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  FileView fileview;
  fileview.show();
  QLineEdit *lineedit_path = fileview.findChild<QLineEdit*>(u"path"_s);
  QToolButton *button_back = fileview.findChild<QToolButton*>(u"back"_s);
  QListView *list = fileview.findChild<QListView*>(u"list"_s);
  ASSERT_NE(nullptr, lineedit_path);
  ASSERT_NE(nullptr, button_back);
  ASSERT_NE(nullptr, list);
  QFileSystemModel *model = qobject_cast<QFileSystemModel*>(list->model());
  ASSERT_NE(nullptr, model);

  // The file is selected in the album directory, then the parent directory and the album directory are opened again, the first step back keeps the selected file.
  fileview.SetPath(dir_album);
  ASSERT_TRUE(QTest::qWaitFor([model, &filename]() { return model->index(filename).isValid(); }, kTimeout));
  list->setCurrentIndex(model->index(filename));
  lineedit_path->setText(dir_parent);
  lineedit_path->setText(dir_album);
  ASSERT_EQ(QDir::toNativeSeparators(dir_album), lineedit_path->text());

  bool removed = false;
  QObject::connect(model, &QAbstractItemModel::rowsRemoved, &fileview, [&removed]() { removed = true; });
  ASSERT_TRUE(QFile::remove(filename));
  ASSERT_TRUE(QTest::qWaitFor([&removed]() { return removed; }, kTimeout));

  button_back->click();
  ASSERT_EQ(QDir::toNativeSeparators(dir_parent), lineedit_path->text());
  button_back->click();
  EXPECT_EQ(QDir::toNativeSeparators(dir_album), lineedit_path->text());
  EXPECT_FALSE(list->currentIndex().isValid());

}

TEST(FileViewTest, BackSelectsFileSelectedBefore) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString dir_parent = QDir::cleanPath(temp_dir.path());
  const QString dir_album = dir_parent + u"/album"_s;
  ASSERT_TRUE(QDir().mkpath(dir_album));
  const QString filename = dir_album + u"/song.mp3"_s;
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  FileView fileview;
  fileview.show();
  QLineEdit *lineedit_path = fileview.findChild<QLineEdit*>(u"path"_s);
  QToolButton *button_back = fileview.findChild<QToolButton*>(u"back"_s);
  QListView *list = fileview.findChild<QListView*>(u"list"_s);
  ASSERT_NE(nullptr, lineedit_path);
  ASSERT_NE(nullptr, button_back);
  ASSERT_NE(nullptr, list);
  QFileSystemModel *model = qobject_cast<QFileSystemModel*>(list->model());
  ASSERT_NE(nullptr, model);

  fileview.SetPath(dir_album);
  ASSERT_TRUE(QTest::qWaitFor([model, &filename]() { return model->index(filename).isValid(); }, kTimeout));
  list->setCurrentIndex(model->index(filename));
  lineedit_path->setText(dir_parent);
  ASSERT_EQ(QDir::toNativeSeparators(dir_parent), lineedit_path->text());

  button_back->click();
  EXPECT_EQ(QDir::toNativeSeparators(dir_album), lineedit_path->text());
  EXPECT_EQ(filename, model->filePath(list->currentIndex()));

}

// Regression test: the confirmation had no parent, so it could be shown on another screen, or behind the main window.
TEST(FileViewTest, DeleteConfirmationHasParent) {

  FileView view;
  FileViewList *list = view.findChild<FileViewList*>();
  ASSERT_TRUE(list);

  const QWidget *parent = nullptr;
  DeleteConfirmationAnswer answer(QDialogButtonBox::Cancel, [&parent]() { parent = QApplication::activeModalWidget()->parentWidget(); });
  Q_EMIT list->Delete(QStringList() << u"/music/song.flac"_s);

  EXPECT_EQ(1, answer.shown());
  EXPECT_EQ(&view, parent);

}

}  // namespace
