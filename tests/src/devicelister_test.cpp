/*
 * Strawberry Music Player
 * Copyright 2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>
#include <QVariant>

#include "core/iconloader.h"
#include "device/devicelister.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class TestDeviceLister : public DeviceLister {
 public:
  using DeviceLister::GuessIconForPath;

  QStringList DeviceUniqueIDs() override { return QStringList(); }
  QVariantList DeviceIcons(const QString &id) override { Q_UNUSED(id) return QVariantList(); }
  QString DeviceManufacturer(const QString &id) override { Q_UNUSED(id) return QString(); }
  QString DeviceModel(const QString &id) override { Q_UNUSED(id) return QString(); }
  quint64 DeviceCapacity(const QString &id) override { Q_UNUSED(id) return 0; }
  quint64 DeviceFreeSpace(const QString &id) override { Q_UNUSED(id) return 0; }
  QVariantMap DeviceHardwareInfo(const QString &id) override { Q_UNUSED(id) return QVariantMap(); }
  QString MakeFriendlyName(const QString &id) override { Q_UNUSED(id) return QString(); }
  QList<QUrl> MakeDeviceUrls(const QString &id) override { Q_UNUSED(id) return QList<QUrl>(); }
  void UpdateDeviceFreeSpace(const QString &id) override { Q_UNUSED(id) }

 protected:
  bool Init() override { return true; }
};

class DeviceListerIconTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(mount_dir_.isValid());
  }

  // The model number is how libgpod finds the model and the colour.
  void CreateIpod(const QByteArray &model_number) const {

    ASSERT_TRUE(QDir(mount_dir_.path()).mkpath(u"iPod_Control/Device"_s));
    QFile file(mount_dir_.filePath(u"iPod_Control/Device/SysInfo"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data = "ModelNumStr: " + model_number + "\n";
    ASSERT_EQ(data.size(), file.write(data));

  }

  QStringList Icons() {

    QStringList icon_names;
    const QVariantList icons = lister_.GuessIconForPath(mount_dir_.path());
    for (const QVariant &icon : icons) {
      icon_names << icon.toString();
      EXPECT_FALSE(IconLoader::Load(icon.toString()).isNull()) << icon.toString().toStdString();
    }

    return icon_names;

  }

  QTemporaryDir mount_dir_;
  TestDeviceLister lister_;
};

// Regression test: the icons for the models were never used, since they were looked for as files in the current directory.
TEST_F(DeviceListerIconTest, BlackIpodHasBlackIcon) {

  // Classic
  CreateIpod("MB147");
  EXPECT_EQ(QStringList() << u"multimedia-player-ipod-standard-black"_s << u"device-ipod"_s, Icons());

  // Video
  CreateIpod("MA446");
  EXPECT_EQ(QStringList() << u"multimedia-player-ipod-standard-black"_s << u"device-ipod"_s, Icons());

}

TEST_F(DeviceListerIconTest, NanoHasNanoIcon) {

  CreateIpod("MA428");
  EXPECT_EQ(QStringList() << u"device-ipod-nano"_s << u"device-ipod"_s, Icons());

}

TEST_F(DeviceListerIconTest, IpodWithoutOwnIconHasGeneralIcon) {

  // White video
  CreateIpod("MA444");
  EXPECT_EQ(QStringList() << u"device-ipod"_s, Icons());

  // Blue mini
  CreateIpod("M9436");
  EXPECT_EQ(QStringList() << u"device-ipod"_s, Icons());

  // Unknown model
  CreateIpod("MXXXX");
  EXPECT_EQ(QStringList() << u"device-ipod"_s, Icons());

}

TEST_F(DeviceListerIconTest, OtherDeviceHasNoIpodIcon) {
  EXPECT_EQ(QStringList(), Icons());
}

}  // namespace
