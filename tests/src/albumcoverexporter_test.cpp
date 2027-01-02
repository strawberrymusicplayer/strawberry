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
#include "test_utils.h"

#include <memory>

#include <QList>
#include <QVariant>
#include <QByteArray>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QString>
#include <QStringList>
#include <QSize>
#include <QUrl>
#include <QImage>
#include <QImageReader>
#include <QColor>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "tagger/taggerclient.h"
#include "tagger/savetagcoverdata.h"
#include "covermanager/albumcoverexport.h"
#include "covermanager/albumcoverexporter.h"
#include "covermanager/albumcoverloaderoptions.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Songs without a cover are skipped without reading the file, the tag reader is not used.
void AddExportRequests(AlbumCoverExporter *exporter, const int count) {

  for (int i = 0; i < count; ++i) {
    exporter->AddExportRequest(Song());
  }

}

QString Updates(const QSignalSpy &spy) {

  QStringList updates;
  for (const QList<QVariant> &arguments : spy) {
    updates << QStringLiteral("%1/%2/%3").arg(arguments.value(0).toInt()).arg(arguments.value(1).toInt()).arg(arguments.value(2).toInt());
  }
  return updates.join(QLatin1String(", "));

}

// Regression test: the covers being exported when aborting were still counted when they finished, for the next export, then it was reported as finished too early, and again for each cover after that.
TEST(AlbumCoverExporterTest, AbortedCoversAreNotCounted) {

  AlbumCoverExporter exporter{SharedPtr<TaggerClient>()};
  QSignalSpy spy(&exporter, &AlbumCoverExporter::AlbumCoversExportUpdate);

  // The covers are received in the event loop, so the covers being exported when aborting are received after the next export starts.
  AddExportRequests(&exporter, 5);
  exporter.StartExporting();
  exporter.Cancel();

  AddExportRequests(&exporter, 2);
  exporter.StartExporting();

  ASSERT_TRUE(QTest::qWaitFor([&spy]() { return spy.count() >= 2; }, 5000)) << Updates(spy).toStdString();
  QTest::qWait(300);

  // Exported/skipped/all for each update.
  EXPECT_EQ("0/1/2, 0/2/2", Updates(spy).toStdString());

}

// An export without aborting reports each cover.
TEST(AlbumCoverExporterTest, ExportReportsEachCover) {

  AlbumCoverExporter exporter{SharedPtr<TaggerClient>()};
  QSignalSpy spy(&exporter, &AlbumCoverExporter::AlbumCoversExportUpdate);

  AddExportRequests(&exporter, 7);
  exporter.StartExporting();

  ASSERT_TRUE(QTest::qWaitFor([&spy]() { return spy.count() >= 7; }, 5000)) << Updates(spy).toStdString();
  QTest::qWait(300);

  EXPECT_EQ("0/1/7, 0/2/7, 0/3/7, 0/4/7, 0/5/7, 0/6/7, 0/7/7", Updates(spy).toStdString());

}

// Regression test: resized covers were scaled without smoothing, which skips pixels, and gives jagged text and edges.
TEST(AlbumCoverExporterTest, ResizedCoverIsScaledSmoothly) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // Black and white lines of one pixel, without smoothing the resized cover only has black and white pixels.
  QImage image(300, 300, QImage::Format_RGB32);
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      image.setPixelColor(x, y, x % 2 == 0 ? Qt::black : Qt::white);
    }
  }
  const QString cover_filename = temp_dir.filePath(u"original.png"_s);
  ASSERT_TRUE(image.save(cover_filename, "PNG"));

  Song song(Song::Source::Collection);
  song.set_valid(true);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"song.flac"_s)));
  song.set_art_manual(QUrl::fromLocalFile(cover_filename));

  AlbumCoverExport::DialogResult dialog_result;
  dialog_result.export_downloaded_ = true;
  dialog_result.filename_ = u"exported"_s;
  dialog_result.forcesize_ = true;
  dialog_result.width_ = 100;
  dialog_result.height_ = 100;

  AlbumCoverExporter exporter{SharedPtr<TaggerClient>()};
  QSignalSpy spy(&exporter, &AlbumCoverExporter::AlbumCoversExportUpdate);
  exporter.SetDialogResult(dialog_result);
  exporter.SetCoverTypes(AlbumCoverLoaderOptions::Types() << AlbumCoverLoaderOptions::Type::Manual);
  exporter.AddExportRequest(song);
  exporter.StartExporting();
  ASSERT_TRUE(QTest::qWaitFor([&spy]() { return spy.count() >= 1; }, 5000));
  EXPECT_EQ("1/0/1", Updates(spy).toStdString());

  const QImage exported_image(temp_dir.filePath(u"exported.png"_s));
  ASSERT_EQ(QSize(100, 100), exported_image.size());
  int gray_pixels = 0;
  for (int x = 0; x < exported_image.width(); ++x) {
    const int gray = qGray(exported_image.pixel(x, 50));
    if (gray > 40 && gray < 215) ++gray_pixels;
  }
  EXPECT_GT(gray_pixels, 90);

}

// Regression test: embedded covers are exported as JPEG, and the transparent parts were black.
TEST(AlbumCoverExporterTest, TransparentEmbeddedCoverIsExportedWithWhiteBackground) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString song_filename = temp_dir.filePath(u"song.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, song_filename));
  ASSERT_TRUE(QFile::setPermissions(song_filename, QFile::ReadOwner | QFile::WriteOwner));

  QImage image(32, 32, QImage::Format_ARGB32);
  image.fill(Qt::transparent);
  QByteArray image_data;
  QBuffer buffer(&image_data);
  ASSERT_TRUE(buffer.open(QIODevice::WriteOnly));
  ASSERT_TRUE(image.save(&buffer, "PNG"));
  buffer.close();
  const SharedPtr<TaggerClient> tagger_client = std::make_shared<TaggerClient>();
  ASSERT_TRUE(tagger_client->SaveCoverBlocking(song_filename, SaveTagCoverData(image_data, u"image/png"_s)).success());

  Song song(Song::Source::Collection);
  song.set_valid(true);
  song.set_url(QUrl::fromLocalFile(song_filename));
  song.set_art_embedded(true);

  AlbumCoverExport::DialogResult dialog_result;
  dialog_result.export_embedded_ = true;
  dialog_result.filename_ = u"exported"_s;

  AlbumCoverExporter exporter(tagger_client);
  QSignalSpy spy(&exporter, &AlbumCoverExporter::AlbumCoversExportUpdate);
  exporter.SetDialogResult(dialog_result);
  exporter.SetCoverTypes(AlbumCoverLoaderOptions::Types() << AlbumCoverLoaderOptions::Type::Embedded);
  exporter.AddExportRequest(song);
  exporter.StartExporting();
  ASSERT_TRUE(QTest::qWaitFor([&spy]() { return spy.count() >= 1; }, 5000));

  const QImage exported_image(temp_dir.filePath(u"exported.jpg"_s));
  ASSERT_EQ(image.size(), exported_image.size());
  EXPECT_GT(qGray(exported_image.pixel(16, 16)), 250);

}

// Regression test: embedded JPEG covers were encoded again with the default quality when exporting, also when they were not resized, so they lost quality.
TEST(AlbumCoverExporterTest, EmbeddedJpegCoverIsExportedUnchanged) {

  QImage image(64, 64, QImage::Format_RGB32);
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      image.setPixelColor(x, y, QColor((x * 37) % 256, (y * 53) % 256, (x * y) % 256));
    }
  }

  const SharedPtr<TaggerClient> tagger_client = std::make_shared<TaggerClient>();

  for (const bool jpeg : {true, false}) {
    QByteArray image_data;
    {
      QBuffer buffer(&image_data);
      ASSERT_TRUE(buffer.open(QIODevice::WriteOnly));
      ASSERT_TRUE(image.save(&buffer, jpeg ? "JPG" : "PNG", jpeg ? 98 : -1));
    }

    for (const AlbumCoverExport::OverwriteMode overwrite_mode : {AlbumCoverExport::OverwriteMode::None, AlbumCoverExport::OverwriteMode::Smaller}) {
      for (const bool resize : {false, true}) {
        SCOPED_TRACE(QStringLiteral("jpeg %1 overwrite mode %2 resize %3").arg(jpeg).arg(static_cast<int>(overwrite_mode)).arg(resize).toStdString());

        QTemporaryDir temp_dir;
        ASSERT_TRUE(temp_dir.isValid());
        const QString song_filename = temp_dir.filePath(u"song.flac"_s);
        ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, song_filename));
        ASSERT_TRUE(QFile::setPermissions(song_filename, QFile::ReadOwner | QFile::WriteOwner));
        ASSERT_TRUE(tagger_client->SaveCoverBlocking(song_filename, SaveTagCoverData(image_data, jpeg ? u"image/jpeg"_s : u"image/png"_s)).success());

        Song song(Song::Source::Collection);
        song.set_valid(true);
        song.set_url(QUrl::fromLocalFile(song_filename));
        song.set_art_embedded(true);

        AlbumCoverExport::DialogResult dialog_result;
        dialog_result.export_embedded_ = true;
        dialog_result.filename_ = u"exported"_s;
        dialog_result.overwrite_ = overwrite_mode;
        dialog_result.forcesize_ = resize;
        dialog_result.width_ = 32;
        dialog_result.height_ = 32;

        AlbumCoverExporter exporter(tagger_client);
        QSignalSpy spy(&exporter, &AlbumCoverExporter::AlbumCoversExportUpdate);
        exporter.SetDialogResult(dialog_result);
        exporter.SetCoverTypes(AlbumCoverLoaderOptions::Types() << AlbumCoverLoaderOptions::Type::Embedded);
        exporter.AddExportRequest(song);
        exporter.StartExporting();
        ASSERT_TRUE(QTest::qWaitFor([&spy]() { return spy.count() >= 1; }, 5000));
        EXPECT_EQ("1/0/1", Updates(spy).toStdString());

        QFile file(temp_dir.filePath(u"exported.jpg"_s));
        ASSERT_TRUE(file.open(QIODevice::ReadOnly));
        const QByteArray exported_data = file.readAll();
        EXPECT_EQ(jpeg && !resize, exported_data == image_data);

        // The exported cover is always JPEG.
        QImage exported_image;
        ASSERT_TRUE(exported_image.loadFromData(exported_data, "JPG"));
        EXPECT_EQ(resize ? QSize(32, 32) : image.size(), exported_image.size());
      }
    }
  }

}

// Regression test: cover files were always encoded again when resizing or only overwriting smaller covers, so GIF covers were skipped, since GIF can't be written, and JPEG covers lost quality.
// Resized GIF covers are exported as JPEG, covers which are not resized are exported unchanged.
TEST(AlbumCoverExporterTest, CoverFileIsExportedInProcessingModes) {

  QImage image(64, 64, QImage::Format_RGB32);
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      image.setPixelColor(x, y, QColor((x * 37) % 256, (y * 53) % 256, (x * y) % 256));
    }
  }

  // A GIF image of 1x1 pixels.
  const QByteArray gif_data = QByteArray::fromBase64("R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7");

  for (const QString &format : {u"gif"_s, u"jpg"_s, u"png"_s}) {
    if (!QImageReader::supportedImageFormats().contains(format.toLatin1())) continue;

    for (const bool resize : {false, true}) {
      SCOPED_TRACE(QStringLiteral("%1 resize %2").arg(format).arg(resize).toStdString());

      QTemporaryDir temp_dir;
      ASSERT_TRUE(temp_dir.isValid());
      const QString cover_filename = temp_dir.filePath(u"original."_s + format);
      if (format == "gif"_L1) {
        QFile file(cover_filename);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(gif_data.size(), file.write(gif_data));
      }
      else {
        ASSERT_TRUE(image.save(cover_filename, nullptr, format == "jpg"_L1 ? 98 : -1));
      }

      // The song also has an embedded cover, which is not exported, so it must not change the format of the exported cover.
      Song song(Song::Source::Collection);
      song.set_valid(true);
      song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"song.flac"_s)));
      song.set_art_embedded(true);
      song.set_art_manual(QUrl::fromLocalFile(cover_filename));

      AlbumCoverExport::DialogResult dialog_result;
      dialog_result.export_downloaded_ = true;
      dialog_result.filename_ = u"exported"_s;
      dialog_result.overwrite_ = AlbumCoverExport::OverwriteMode::Smaller;
      dialog_result.forcesize_ = resize;
      dialog_result.width_ = 32;
      dialog_result.height_ = 32;

      AlbumCoverExporter exporter{SharedPtr<TaggerClient>()};
      QSignalSpy spy(&exporter, &AlbumCoverExporter::AlbumCoversExportUpdate);
      exporter.SetDialogResult(dialog_result);
      exporter.SetCoverTypes(AlbumCoverLoaderOptions::Types() << AlbumCoverLoaderOptions::Type::Embedded << AlbumCoverLoaderOptions::Type::Manual);
      exporter.AddExportRequest(song);
      exporter.StartExporting();
      ASSERT_TRUE(QTest::qWaitFor([&spy]() { return spy.count() >= 1; }, 5000));
      EXPECT_EQ("1/0/1", Updates(spy).toStdString());

      const QString exported_format = resize && format == "gif"_L1 ? u"jpg"_s : format;
      QFile exported_file(temp_dir.filePath(u"exported."_s + exported_format));
      QFile cover_file(cover_filename);
      EXPECT_TRUE(exported_file.open(QIODevice::ReadOnly));
      ASSERT_TRUE(cover_file.open(QIODevice::ReadOnly));
      const QByteArray exported_data = exported_file.readAll();
      EXPECT_EQ(!resize, exported_data == cover_file.readAll());

      QImage exported_image;
      EXPECT_TRUE(exported_image.loadFromData(exported_data, exported_format.toLatin1().constData()));
      if (resize) {
        EXPECT_EQ(QSize(32, 32), exported_image.size());
      }
    }
  }

}

// Regression test: the extension was taken from the whole path, so a cover file without a file extension was exported to a path which doesn't exist, and skipped.
TEST(AlbumCoverExporterTest, CoverFileWithoutExtensionIsExported) {

  const QList<QByteArray> formats = QList<QByteArray>() << "jpg" << "png";
  // The directory can have a dot too.
  const QStringList cover_dirs = QStringList() << u"covers"_s << u"my.covers"_s;
  for (const QByteArray &format : formats) {
    for (const QString &cover_dir : cover_dirs) {
      for (const bool resize : {false, true}) {
        SCOPED_TRACE(format.toStdString() + " " + cover_dir.toStdString() + (resize ? " resized" : ""));

        QTemporaryDir temp_dir;
        ASSERT_TRUE(temp_dir.isValid());
        ASSERT_TRUE(QDir(temp_dir.path()).mkdir(cover_dir));
        const QString cover_filename = temp_dir.filePath(cover_dir + u"/front"_s);
        QImage image(64, 64, QImage::Format_RGB32);
        image.fill(Qt::red);
        ASSERT_TRUE(image.save(cover_filename, format.constData()));

        Song song(Song::Source::Collection);
        song.set_valid(true);
        song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"song.flac"_s)));
        song.set_art_manual(QUrl::fromLocalFile(cover_filename));

        AlbumCoverExport::DialogResult dialog_result;
        dialog_result.export_downloaded_ = true;
        dialog_result.filename_ = u"exported"_s;
        dialog_result.forcesize_ = resize;
        dialog_result.width_ = 32;
        dialog_result.height_ = 32;

        AlbumCoverExporter exporter{SharedPtr<TaggerClient>()};
        QSignalSpy spy(&exporter, &AlbumCoverExporter::AlbumCoversExportUpdate);
        exporter.SetDialogResult(dialog_result);
        exporter.SetCoverTypes(AlbumCoverLoaderOptions::Types() << AlbumCoverLoaderOptions::Type::Manual);
        exporter.AddExportRequest(song);
        exporter.StartExporting();
        ASSERT_TRUE(QTest::qWaitFor([&spy]() { return spy.count() >= 1; }, 5000));
        EXPECT_EQ("1/0/1", Updates(spy).toStdString());

        const QImage exported_image(temp_dir.filePath(u"exported."_s + QString::fromLatin1(format)), format.constData());
        EXPECT_EQ(resize ? QSize(32, 32) : QSize(64, 64), exported_image.size());
      }
    }
  }

}

}  // namespace
