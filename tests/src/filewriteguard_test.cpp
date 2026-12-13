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

#include <QtGlobal>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "core/filewriteguard.h"

using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static

namespace {

// GVFS mounts are recognized by the path, so a directory named gvfs is used instead of a mount.
class FileWriteGuardTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    // Keeps GIO from starting the GVFS daemon, which isn't needed without a mount.
    qputenv("GIO_USE_VFS", "local");
  }

  void SetUp() override {
    ASSERT_TRUE(temp_dir_.isValid());
    ASSERT_TRUE(QDir(temp_dir_.path()).mkpath(u"gvfs/share/files"_s));
    ASSERT_TRUE(QDir(temp_dir_.path()).mkpath(u"local"_s));
  }

  QString FilePath(const QString &filename) const { return temp_dir_.filePath(filename); }

  static bool WriteFile(const QString &filename, const QByteArray &data) {
    QFile file(filename);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
  }

  static QByteArray ReadFile(const QString &filename) {
    QFile file(filename);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
  }

  // Changes the contents of the file like the tagger does.
  static void EditFile(const QString &filename, const bool active) {
    FileWriteGuard write_guard(filename);
    EXPECT_EQ(active, write_guard.active());
    ASSERT_TRUE(write_guard.Init());
    EXPECT_EQ(active, write_guard.working_filename() != filename);
    EXPECT_EQ(QFileInfo(filename).suffix(), QFileInfo(write_guard.working_filename()).suffix());
    EXPECT_EQ(QByteArray("old"), ReadFile(write_guard.working_filename()));
    ASSERT_TRUE(WriteFile(write_guard.working_filename(), "new"));
    ASSERT_TRUE(write_guard.Commit());
  }

  QTemporaryDir temp_dir_;
};

TEST_F(FileWriteGuardTest, File) {

  const QString gvfs_filename = FilePath(u"gvfs/share/song.flac"_s);
  ASSERT_TRUE(WriteFile(gvfs_filename, "old"));
  EditFile(gvfs_filename, true);
  EXPECT_EQ(QByteArray("new"), ReadFile(gvfs_filename));
  // No temporary file is left.
  EXPECT_EQ(QStringList() << u"song.flac"_s, QDir(FilePath(u"gvfs/share"_s)).entryList(QDir::Files | QDir::Hidden));

  const QString local_filename = FilePath(u"local/song.flac"_s);
  ASSERT_TRUE(WriteFile(local_filename, "old"));
  EditFile(local_filename, false);
  EXPECT_EQ(QByteArray("new"), ReadFile(local_filename));

}

// Regression test: the link was replaced by the edited file, and the file it points to was not changed.
TEST_F(FileWriteGuardTest, LinkOnGVFSIsKept) {

  // The file has no extension, the type of the file is detected from the name of the link.
  const QString filename = FilePath(u"gvfs/share/files/1"_s);
  const QString link = FilePath(u"gvfs/share/song.flac"_s);
  ASSERT_TRUE(WriteFile(filename, "old"));
  ASSERT_TRUE(QFile::link(u"files/1"_s, link));

  EditFile(link, true);

  EXPECT_TRUE(QFileInfo(link).isSymbolicLink());
  EXPECT_EQ(QByteArray("new"), ReadFile(filename));
  EXPECT_EQ(QByteArray("new"), ReadFile(link));

}

// Regression test: a link to a file on a GVFS mount was not recognized, so the file was written in place, which the mounts don't support.
TEST_F(FileWriteGuardTest, LocalLinkToFileOnGVFS) {

  const QString filename = FilePath(u"gvfs/share/song.flac"_s);
  const QString link = FilePath(u"local/song.flac"_s);
  ASSERT_TRUE(WriteFile(filename, "old"));
  ASSERT_TRUE(QFile::link(filename, link));

  EditFile(link, true);

  EXPECT_TRUE(QFileInfo(link).isSymbolicLink());
  EXPECT_EQ(QByteArray("new"), ReadFile(filename));

}

TEST_F(FileWriteGuardTest, MissingFileFails) {

  FileWriteGuard write_guard(FilePath(u"gvfs/share/missing.flac"_s));
  EXPECT_TRUE(write_guard.active());
  EXPECT_FALSE(write_guard.Init());

}

}  // namespace
