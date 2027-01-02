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

#ifndef PRIVATESESSIONBUS_H
#define PRIVATESESSIONBUS_H

#include "config.h"

#include "gtest_include.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

using namespace Qt::Literals::StringLiterals;

// Set in the process which runs the test on the private session bus.
inline constexpr char kPrivateSessionBusVariable[] = "STRAWBERRY_TEST_PRIVATE_SESSION_BUS";
// The session bus of the process which started the process on the private session bus.
inline constexpr char kParentSessionBusAddressVariable[] = "STRAWBERRY_TEST_PARENT_SESSION_BUS_ADDRESS";

// The variables can also be inherited from the environment, so the session bus also has to be another session bus than the one of the process which runs the test on the private session bus.
inline bool OnPrivateSessionBus() {

  if (qEnvironmentVariable(kPrivateSessionBusVariable) != "1"_L1 || !qEnvironmentVariableIsSet(kParentSessionBusAddressVariable)) return false;
  const QString session_bus_address = qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS");
  return !session_bus_address.isEmpty() && session_bus_address != qEnvironmentVariable(kParentSessionBusAddressVariable);

}

// For tests which register services, like a fake notification server, so they are never run on the session bus of the desktop.
// The test is run again in a new process with a private session bus instead, which has no services which can be started by D-Bus activation, so no notification server of the desktop is started on it.
// Only the service in the service file is added, when it's not empty.
inline void RunOnPrivateSessionBus(const QByteArray &service_file = QByteArray()) {

  const QString dbus_run_session = QStandardPaths::findExecutable(u"dbus-run-session"_s);
  if (dbus_run_session.isEmpty()) {
    GTEST_SKIP() << "dbus-run-session is needed to run the test on a private session bus.";
  }

  QTemporaryDir temporary_dir;
  ASSERT_TRUE(temporary_dir.isValid());
  if (!service_file.isEmpty()) {
    QFile file(temporary_dir.filePath(u"test.service"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write(service_file);
    file.close();
  }
  QFile config_file(temporary_dir.filePath(u"session.conf"_s));
  ASSERT_TRUE(config_file.open(QIODevice::WriteOnly));
  // The socket is created in /tmp, like with the default configuration, since the path of a socket can't be long.
  config_file.write(QStringLiteral(
    "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN\" \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
    "<busconfig>\n"
    "  <type>session</type>\n"
    "  <listen>unix:tmpdir=/tmp</listen>\n"
    "  <auth>EXTERNAL</auth>\n"
    "  <servicedir>%1</servicedir>\n"
    "  <policy context=\"default\">\n"
    "    <allow send_destination=\"*\" eavesdrop=\"true\"/>\n"
    "    <allow eavesdrop=\"true\"/>\n"
    "    <allow own=\"*\"/>\n"
    "  </policy>\n"
    "</busconfig>\n").arg(temporary_dir.path()).toUtf8());
  config_file.close();

  const ::testing::TestInfo *test_info = ::testing::UnitTest::GetInstance()->current_test_info();
  QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
  environment.insert(QLatin1String(kPrivateSessionBusVariable), u"1"_s);
  environment.insert(QLatin1String(kParentSessionBusAddressVariable), qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS"));
  // The test is already selected for this shard, in the child process it's the only test, which would not run in another shard than the first.
  environment.remove(u"GTEST_TOTAL_SHARDS"_s);
  environment.remove(u"GTEST_SHARD_INDEX"_s);
  environment.remove(u"GTEST_REPEAT"_s);
  // The platform is also used in the child process, like when it was given with -platform.
  if (!QGuiApplication::platformName().isEmpty()) {
    environment.insert(u"QT_QPA_PLATFORM"_s, QGuiApplication::platformName());
  }
  QProcess process;
  process.setProcessEnvironment(environment);
  process.setProcessChannelMode(QProcess::MergedChannels);
  process.start(dbus_run_session, QStringList() << u"--config-file=%1"_s.arg(config_file.fileName()) << u"--"_s << QCoreApplication::applicationFilePath() << u"--gtest_filter=%1.%2"_s.arg(QString::fromUtf8(test_info->test_suite_name()), QString::fromUtf8(test_info->name())));
  ASSERT_TRUE(process.waitForFinished(60000));
  const QByteArray output = process.readAll();
  EXPECT_EQ(QProcess::NormalExit, process.exitStatus()) << output.toStdString();
  EXPECT_EQ(0, process.exitCode()) << output.toStdString();

}

#endif  // PRIVATESESSIONBUS_H
