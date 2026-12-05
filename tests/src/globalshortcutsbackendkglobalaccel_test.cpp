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

#include <QCoreApplication>
#include <QByteArray>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QKeySequence>
#include <QAction>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusArgument>
#include <QDBusVirtualObject>

#include "core/settings.h"
#include "constants/globalshortcutssettings.h"
#include "globalshortcuts/globalshortcutsmanager.h"
#include "settings/globalshortcutssettingspage.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kPrivateSessionBusVariable[] = "STRAWBERRY_TEST_PRIVATE_SESSION_BUS";
constexpr char kKGlobalAccelService[] = "org.kde.kglobalaccel";
constexpr char kKGlobalAccelPath[] = "/kglobalaccel";

// Handles the calls of the KGlobalAccel backend like kglobalacceld.
// Unregistering an action removes its stored shortcut, making it inactive keeps it, and setting a shortcut returns the stored shortcut instead, unless autoloading is disabled.
// A key which another action has, also an inactive action, is not set.
class FakeKGlobalAccel : public QDBusVirtualObject {
 public:
  struct Action {
    QList<int> keys;
    bool fresh = true;
  };

  QString introspect(const QString &path) const override {

    Q_UNUSED(path)
    return QString();

  }

  bool handleMessage(const QDBusMessage &message, const QDBusConnection &connection) override {

    const QList<QVariant> arguments = message.arguments();
    const QString id = arguments.isEmpty() ? QString() : qdbus_cast<QStringList>(arguments.value(0)).value(1);

    if (message.member() == "doRegister"_L1) {
      if (!actions.contains(id)) actions.insert(id, Action());
      connection.send(message.createReply());
    }
    else if (message.member() == "setShortcut"_L1) {
      const QList<int> keys = qdbus_cast<QList<int>>(arguments.value(1));
      const uint flags = arguments.value(2).toUInt();
      Action &action = actions[id];
      if ((flags & 0x4) != 0 || action.fresh) {
        action.keys.clear();
        for (const int key : keys) {
          if (!KeyTaken(id, key)) action.keys << key;
        }
        action.fresh = false;
      }
      connection.send(message.createReply(QVariant::fromValue(action.keys)));
    }
    else if (message.member() == "unRegister"_L1) {
      actions.remove(id);
      connection.send(message.createReply());
    }
    else if (message.member() == "setInactive"_L1) {
      connection.send(message.createReply());
    }
    else {
      connection.send(message.createErrorReply(u"org.kde.kglobalaccel.NoSuchComponent"_s, QString()));
    }

    return true;

  }

  bool KeyTaken(const QString &id, const int key) const {

    for (QMap<QString, Action>::const_iterator it = actions.constBegin(); it != actions.constEnd(); ++it) {
      if (it.key() != id && it.value().keys.contains(key)) return true;
    }

    return false;

  }

  QMap<QString, Action> actions;
};

QList<int> Keys(const QKeySequence &key_sequence) {
  return QList<int>() << key_sequence[0].toCombined();
}

const QKeySequence kStopAfterKey(Qt::ControlModifier | Qt::AltModifier | Qt::Key_S);

class GlobalShortcutsBackendKGlobalAccelTest : public ::testing::Test {
 protected:
  void SetUp() override {

    Settings s;
    s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
    s.setValue(GlobalShortcutsSettings::kUseKGlobalAccel, true);
    s.setValue(GlobalShortcutsSettings::kUseX11, false);
    s.setValue(u"stop_after"_s, kStopAfterKey.toString());
    s.endGroup();

  }

  void TearDown() override {

    Settings s;
    s.remove(QLatin1String(GlobalShortcutsSettings::kSettingsGroup));

  }

  static bool OnPrivateSessionBus() {
    return qEnvironmentVariableIsSet(kPrivateSessionBusVariable);
  }

  // The tests register a fake KGlobalAccel, so they are never run on the session bus of the desktop, where they would change the shortcuts of the user.
  // The test is run again in a new process with a private session bus instead.
  static void RunOnPrivateSessionBus() {

    const QString dbus_run_session = QStandardPaths::findExecutable(u"dbus-run-session"_s);
    if (dbus_run_session.isEmpty()) {
      GTEST_SKIP() << "dbus-run-session is needed to run the test on a private session bus.";
    }

    const ::testing::TestInfo *test_info = ::testing::UnitTest::GetInstance()->current_test_info();
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QLatin1String(kPrivateSessionBusVariable), u"1"_s);
    QProcess process;
    process.setProcessEnvironment(environment);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(dbus_run_session, QStringList() << u"--"_s << QCoreApplication::applicationFilePath() << u"--gtest_filter=%1.%2"_s.arg(QString::fromUtf8(test_info->test_suite_name()), QString::fromUtf8(test_info->name())));
    ASSERT_TRUE(process.waitForFinished(60000));
    const QByteArray output = process.readAll();
    EXPECT_EQ(QProcess::NormalExit, process.exitStatus()) << output.toStdString();
    EXPECT_EQ(0, process.exitCode()) << output.toStdString();

  }

  // Registers the fake KGlobalAccel on the private session bus.
  static void RegisterFakeKGlobalAccel(FakeKGlobalAccel *fake_kglobalaccel) {

    QDBusConnection session_bus = QDBusConnection::sessionBus();
    ASSERT_TRUE(session_bus.isConnected());
    ASSERT_FALSE(session_bus.interface()->isServiceRegistered(QLatin1String(kKGlobalAccelService))) << "KGlobalAccel is already running, this is not a private session bus.";
    ASSERT_TRUE(session_bus.registerVirtualObject(QLatin1String(kKGlobalAccelPath), fake_kglobalaccel));
    ASSERT_TRUE(session_bus.registerService(QLatin1String(kKGlobalAccelService)));

  }
};

// Regression test: saving the global shortcuts settings unregistered the shortcuts from KGlobalAccel, which removed the shortcuts changed in the KDE settings.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ReregisteringKeepsShortcutChangedInKDE) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *action = manager.shortcuts().value(u"stop_after"_s).action;
  ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  // The shortcut is changed in the KDE settings.
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F5));

  // Saving the settings registers the shortcuts again.
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F5)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F5), action->shortcut());

}

// A shortcut changed in Strawberry is still set in KGlobalAccel.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ReregisteringSetsShortcutChangedInStrawberry) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *action = manager.shortcuts().value(u"stop_after"_s).action;

  action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), action->shortcut());

}

// Regression test: a shortcut changed in Strawberry before the shortcuts were first registered, like with KGlobalAccel disabled, was not taken as changed, so the shortcut stored by KGlobalAccel was loaded instead.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutChangedBeforeRegisteringIsSet) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  // KGlobalAccel has a shortcut stored from before.
  FakeKGlobalAccel::Action stored_action;
  stored_action.keys = Keys(QKeySequence(Qt::Key_F5));
  stored_action.fresh = false;
  fake_kglobalaccel.actions.insert(u"stop_after"_s, stored_action);

  {
    Settings s;
    s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
    s.setValue(GlobalShortcutsSettings::kUseKGlobalAccel, false);
    s.endGroup();
  }

  GlobalShortcutsManager manager;
  QAction *action = manager.shortcuts().value(u"stop_after"_s).action;
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F5)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  // The shortcut is changed and KGlobalAccel is enabled.
  action->setShortcut(QKeySequence(Qt::Key_F6));
  {
    Settings s;
    s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
    s.setValue(GlobalShortcutsSettings::kUseKGlobalAccel, true);
    s.endGroup();
  }
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), action->shortcut());

}

// Regression test: the key of a shortcut which was cleared was still stored by KGlobalAccel for the inactive action, so it could not be set for another action.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyMovedToAnotherShortcutIsSet) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  stop_after_action->setShortcut(QKeySequence());
  show_osd_action->setShortcut(kStopAfterKey);
  manager.ReloadSettings();

  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  EXPECT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(kStopAfterKey, show_osd_action->shortcut());

}

// Regression test: when a shortcut was cleared and then set again to the key it had when it was last registered, the shortcut stored by KGlobalAccel was loaded instead.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ClearedShortcutSetAgainIsSet) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *action = manager.shortcuts().value(u"stop_after"_s).action;
  ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  // The shortcut is changed in the KDE settings.
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F6));

  action->setShortcut(QKeySequence());
  manager.ReloadSettings();
  action->setShortcut(kStopAfterKey);
  manager.ReloadSettings();

  EXPECT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(kStopAfterKey, action->shortcut());

}

// Regression test: after saving the settings loaded a shortcut changed in the KDE settings, the settings page still had the shortcut from before, so saving the settings again set that shortcut in KGlobalAccel.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, SavingSettingsAgainKeepsShortcutChangedInKDE) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *action = manager.shortcuts().value(u"stop_after"_s).action;
  ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  GlobalShortcutsSettingsPage page(nullptr, &manager);
  page.Load();

  // The shortcut is changed in the KDE settings while the settings are open.
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F5));

  page.Save();
  ASSERT_EQ(QKeySequence(Qt::Key_F5), action->shortcut());
  page.Save();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F5)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F5), action->shortcut());

}

}  // namespace
