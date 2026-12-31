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

#include <QList>
#include <QVariant>
#include <QString>
#include <QUrl>
#include <QImage>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "tagger/taggerclient.h"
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

}  // namespace
