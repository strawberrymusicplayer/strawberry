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

#include <QApplication>
#include <QGuiApplication>
#include <QMetaObject>
#include <QSignalSpy>
#include <QCoreApplication>
#include <QByteArray>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QKeySequence>
#include <QAction>
#include <QShortcut>
#include <QDialog>
#include <QGroupBox>
#include <QRadioButton>
#include <QCheckBox>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QKeyEvent>
#include <QEvent>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusArgument>
#include <QDBusMetaType>
#include <QDBusVirtualObject>
#include <QDBusObjectPath>
#include <QElapsedTimer>

#include "settings/settings.h"
#include "constants/globalshortcutssettings.h"
#include "globalshortcuts/globalshortcutsmanager.h"
#include "settings/globalshortcutssettingspage.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kPrivateSessionBusVariable[] = "STRAWBERRY_TEST_PRIVATE_SESSION_BUS";
// The address of the session bus of the process which runs the test on the private session bus.
constexpr char kParentSessionBusAddressVariable[] = "STRAWBERRY_TEST_PARENT_SESSION_BUS_ADDRESS";
constexpr char kKGlobalAccelService[] = "org.kde.kglobalaccel";
constexpr char kKGlobalAccelPath[] = "/kglobalaccel";
constexpr char kComponentPath[] = "/component/strawberry";

// A key sequence like kglobalacceld sends it with shortcutKeys() and setShortcutKeys(), an array of the 4 keys in a structure.
struct FakeKeySequence {
  QList<int> keys;
};

QDBusArgument &operator<<(QDBusArgument &argument, const FakeKeySequence &key_sequence) {

  argument.beginStructure();
  argument.beginArray(QMetaType::fromType<int>());
  for (int i = 0; i < 4; ++i) {
    argument << key_sequence.keys.value(i, 0);
  }
  argument.endArray();
  argument.endStructure();

  return argument;

}

const QDBusArgument &operator>>(const QDBusArgument &argument, FakeKeySequence &key_sequence) {

  key_sequence.keys.clear();
  argument.beginStructure();
  argument.beginArray();
  while (!argument.atEnd()) {
    int key = 0;
    argument >> key;
    key_sequence.keys << key;
  }
  argument.endArray();
  argument.endStructure();

  return argument;

}

}  // namespace

Q_DECLARE_METATYPE(FakeKeySequence)

namespace {

// Handles the calls of the KGlobalAccel backend like kglobalacceld.
// Unregistering an action removes its stored shortcut, making it inactive keeps it, and setting a shortcut returns the stored shortcut instead, unless autoloading is disabled.
// A key which another action has, also an inactive action, is not set, unless allow_duplicate_keys is set, like kglobalacceld, which only logs it.
// setShortcutKeys() doesn't set a key sequence which is a part of a key sequence of another action, or the other way around, setShortcut() only has the first key of each key sequence.
// Setting a shortcut fails with an error when fail_set_shortcut is set, and releasing a shortcut by setting no keys fails when fail_release is set.
// When error_after_set_shortcut is the ID of an action, its shortcut is set, but an error is returned, like after a timeout, releasing it by setting no keys doesn't return an error.
// keys has the first key of each key sequence, like shortcut() returns, the key sequences with more keys are in key_sequences, at the same index, also when two key sequences start with the same key, setShortcut() sets key sequences with one key.
// Without shortcut_keys, shortcutKeys() and setShortcutKeys() are not available, like in KGlobalAccel before KDE Frameworks 5.90.
class FakeKGlobalAccel : public QDBusVirtualObject {
 public:
  struct Action {
    QList<int> keys;
    QList<QKeySequence> key_sequences;
    bool fresh = true;

    // Returns the key sequence at the index, the key sequence in key_sequences is only used when it starts with the key, so it's not used when keys were changed without it.
    QKeySequence KeySequence(const qsizetype i) const {

      const int key = keys.value(i, 0);
      const QKeySequence key_sequence = key_sequences.value(i);
      if (!key_sequence.isEmpty() && key_sequence[0].toCombined() == key) return key_sequence;
      return QKeySequence(key);

    }

    // Sets the key sequence with more keys for the first key sequence which starts with its first key.
    void SetKeySequence(const QKeySequence &key_sequence) {

      const qsizetype i = keys.indexOf(key_sequence[0].toCombined());
      if (i < 0) return;
      while (key_sequences.count() <= i) key_sequences << QKeySequence();
      key_sequences[i] = key_sequence;

    }

    // Returns the first key sequence which starts with the key.
    QKeySequence KeySequenceWithFirstKey(const int key) const {

      return KeySequence(keys.indexOf(key));

    }
  };

  FakeKGlobalAccel() {

    qDBusRegisterMetaType<FakeKeySequence>();
    qDBusRegisterMetaType<QList<FakeKeySequence>>();

  }

  QList<FakeKeySequence> KeySequences(const QString &id) const {

    const Action action = actions.value(id);
    QList<FakeKeySequence> key_sequences;
    for (qsizetype key_index = 0; key_index < action.keys.count(); ++key_index) {
      const QKeySequence key_sequence = action.KeySequence(key_index);
      FakeKeySequence fake_key_sequence;
      for (int i = 0; i < key_sequence.count(); ++i) {
        fake_key_sequence.keys << key_sequence[i].toCombined();
      }
      key_sequences << fake_key_sequence;
    }

    return key_sequences;

  }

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
    else if ((message.member() == "shortcutKeys"_L1 || message.member() == "setShortcutKeys"_L1) && !shortcut_keys) {
      connection.send(message.createErrorReply(u"org.freedesktop.DBus.Error.UnknownMethod"_s, u"No such method"_s));
    }
    else if (message.member() == "setShortcut"_L1 && fail_set_shortcut_legacy) {
      connection.send(message.createErrorReply(u"org.freedesktop.DBus.Error.UnknownMethod"_s, u"No such method"_s));
    }
    else if (message.member() == "setShortcut"_L1 && (fail_set_shortcut || (fail_release && qdbus_cast<QList<int>>(arguments.value(1)).isEmpty()))) {
      connection.send(message.createErrorReply(u"org.freedesktop.DBus.Error.Failed"_s, u"Failed"_s));
    }
    else if (message.member() == "setShortcutKeys"_L1 && (fail_set_shortcut || (!fail_set_shortcut_id.isEmpty() && id == fail_set_shortcut_id) || (fail_release && qdbus_cast<QList<FakeKeySequence>>(arguments.value(1)).isEmpty()))) {
      connection.send(message.createErrorReply(u"org.freedesktop.DBus.Error.Failed"_s, u"Failed"_s));
    }
    else if (message.member() == "shortcutKeys"_L1) {
      ++shortcut_keys_calls;
      if (fail_shortcut_keys || fail_shortcut_keys_calls > 0) {
        if (fail_shortcut_keys_calls > 0) --fail_shortcut_keys_calls;
        if (shortcut_keys_times_out) {
          connection.send(message.createErrorReply(u"org.freedesktop.DBus.Error.NoReply"_s, u"No reply"_s));
        }
        else {
          connection.send(message.createErrorReply(u"org.freedesktop.DBus.Error.Failed"_s, u"Failed"_s));
        }
      }
      else {
        connection.send(message.createReply(QVariant::fromValue(KeySequences(id))));
        if (!keys_changed_after_reading.isEmpty() && id == keys_changed_after_reading) {
          actions[id].keys = changed_keys;
          actions[id].key_sequences.clear();
          keys_changed_after_reading.clear();
        }
      }
    }
    else if (message.member() == "setShortcutKeys"_L1) {
      ++set_shortcut_keys_calls;
      const QList<FakeKeySequence> key_sequences = qdbus_cast<QList<FakeKeySequence>>(arguments.value(1));
      const uint flags = arguments.value(2).toUInt();
      Action &action = actions[id];
      if ((flags & 0x4) != 0 || action.fresh) {
        action.keys.clear();
        action.key_sequences.clear();
        for (const FakeKeySequence &key_sequence : key_sequences) {
          int key = key_sequence.keys.value(0, 0);
          if (backtab_as_shift_tab && (key & ~Qt::KeyboardModifierMask) == Qt::Key_Backtab) {
            key = (key & Qt::KeyboardModifierMask) | Qt::ShiftModifier | Qt::Key_Tab;
          }
          if (KeySequenceTaken(id, QKeySequence(key, key_sequence.keys.value(1, 0), key_sequence.keys.value(2, 0), key_sequence.keys.value(3, 0)))) continue;
          action.keys << key;
          action.key_sequences << (key_sequence.keys.value(1, 0) != 0 ? QKeySequence(key, key_sequence.keys.value(1, 0), key_sequence.keys.value(2, 0), key_sequence.keys.value(3, 0)) : QKeySequence());
        }
        action.fresh = false;
      }
      if ((flags & 0x2) != 0) active.insert(id);
      if (id == error_after_set_shortcut && !key_sequences.isEmpty()) {
        connection.send(message.createErrorReply(u"org.freedesktop.DBus.Error.NoReply"_s, u"No reply"_s));
      }
      else {
        connection.send(message.createReply(QVariant::fromValue(KeySequences(id))));
      }
      if ((stop_after_release && key_sequences.isEmpty()) || (!stop_after_set_shortcut.isEmpty() && id == stop_after_set_shortcut && !key_sequences.isEmpty())) {
        QDBusConnection(connection).unregisterService(QLatin1String(kKGlobalAccelService));
      }
    }
    else if (message.member() == "setShortcut"_L1) {
      const QList<int> keys = qdbus_cast<QList<int>>(arguments.value(1));
      const uint flags = arguments.value(2).toUInt();
      Action &action = actions[id];
      if ((flags & 0x4) != 0 || action.fresh) {
        action.keys.clear();
        action.key_sequences.clear();
        for (const int key : keys) {
          if (!KeyTaken(id, key)) action.keys << key;
        }
        action.fresh = false;
      }
      if ((flags & 0x2) != 0) active.insert(id);
      if (id == error_after_set_shortcut && !keys.isEmpty()) {
        connection.send(message.createErrorReply(u"org.freedesktop.DBus.Error.NoReply"_s, u"No reply"_s));
      }
      else {
        connection.send(message.createReply(QVariant::fromValue(action.keys)));
      }
    }
    else if (message.member() == "shortcut"_L1) {
      ++shortcut_calls;
      if (fail_shortcut) {
        connection.send(message.createErrorReply(u"org.freedesktop.DBus.Error.NoReply"_s, u"No reply"_s));
      }
      else {
        connection.send(message.createReply(QVariant::fromValue(actions.value(id).keys)));
      }
    }
    else if (message.member() == "unRegister"_L1) {
      actions.remove(id);
      active.remove(id);
      connection.send(message.createReply());
    }
    else if (message.member() == "setInactive"_L1) {
      active.remove(id);
      connection.send(message.createReply());
    }
    else if (message.member() == "getComponent"_L1 && get_component_no_reply_calls > 0) {
      --get_component_no_reply_calls;
      connection.send(message.createErrorReply(u"org.freedesktop.DBus.Error.NoReply"_s, u"No reply"_s));
    }
    else if (message.member() == "getComponent"_L1) {
      connection.send(message.createReply(QVariant::fromValue(QDBusObjectPath(QLatin1String(kComponentPath)))));
    }
    else {
      connection.send(message.createErrorReply(u"org.kde.kglobalaccel.NoSuchComponent"_s, QString()));
    }

    return true;

  }

  // Whether another action has a key sequence which is the key sequence, or a part of it, or the other way around.
  // An empty key sequence, like kglobalacceld has for a key it can't use, is not a part of another key sequence.
  bool KeySequenceTaken(const QString &id, const QKeySequence &key_sequence) const {

    if (allow_duplicate_keys || key_sequence.isEmpty()) return false;
    for (QMap<QString, Action>::const_iterator it = actions.constBegin(); it != actions.constEnd(); ++it) {
      if (it.key() == id) continue;
      for (qsizetype key_index = 0; key_index < it.value().keys.count(); ++key_index) {
        const QKeySequence other_key_sequence = it.value().KeySequence(key_index);
        if (other_key_sequence.isEmpty()) continue;
        const QKeySequence &shorter = other_key_sequence.count() <= key_sequence.count() ? other_key_sequence : key_sequence;
        const QKeySequence &longer = other_key_sequence.count() <= key_sequence.count() ? key_sequence : other_key_sequence;
        for (int start = 0; start + shorter.count() <= longer.count(); ++start) {
          bool match = true;
          for (int i = 0; i < shorter.count(); ++i) {
            if (shorter[i] != longer[start + i]) match = false;
          }
          if (match) return true;
        }
      }
    }

    return false;

  }

  bool KeyTaken(const QString &id, const int key) const {

    if (allow_duplicate_keys) return false;
    for (QMap<QString, Action>::const_iterator it = actions.constBegin(); it != actions.constEnd(); ++it) {
      if (it.key() != id && it.value().keys.contains(key)) return true;
    }

    return false;

  }

  QMap<QString, Action> actions;
  // The actions which are active, a key is only pressed for them, setting the shortcut makes the action active, also when an error is returned after setting it.
  QSet<QString> active;
  bool fail_set_shortcut = false;
  // setShortcutKeys() fails for this action.
  QString fail_set_shortcut_id;
  // The number of the next calls to getComponent() which fail like when KGlobalAccel doesn't reply.
  int get_component_no_reply_calls = 0;
  bool fail_release = false;
  QString error_after_set_shortcut;
  bool shortcut_keys = true;
  // shortcutKeys() fails, the calls are counted.
  bool fail_shortcut_keys = false;
  // shortcutKeys() fails like when KGlobalAccel doesn't reply.
  bool shortcut_keys_times_out = false;
  int shortcut_keys_calls = 0;
  // The number of the next calls to shortcutKeys() which fail.
  int fail_shortcut_keys_calls = 0;
  int set_shortcut_keys_calls = 0;
  // KGlobalAccel stops after releasing a shortcut, like when it's stopped while the shortcuts are registered.
  bool stop_after_release = false;
  // KGlobalAccel stops after setting the shortcut of this action.
  QString stop_after_set_shortcut;
  // Backtab is set as Shift+Tab, like kglobalacceld.
  bool backtab_as_shift_tab = false;
  // The keys of this action are changed to changed_keys after they're read, like when they're changed in the KDE settings then.
  QString keys_changed_after_reading;
  QList<int> changed_keys;
  // shortcut() fails like when KGlobalAccel doesn't reply, the calls are counted.
  bool fail_shortcut = false;
  int shortcut_calls = 0;
  bool allow_duplicate_keys = false;
  // setShortcut() is not available, like in KGlobalAccel built without the deprecated methods.
  bool fail_set_shortcut_legacy = false;
};

QList<int> Keys(const QKeySequence &key_sequence) {
  return QList<int>() << key_sequence[0].toCombined();
}

const QKeySequence kStopAfterKey(Qt::ControlModifier | Qt::AltModifier | Qt::Key_S);

void SetUseKGlobalAccel(const bool use_kglobalaccel) {

  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  s.setValue(GlobalShortcutsSettings::kUseKGlobalAccel, use_kglobalaccel);
  s.endGroup();

}

// The key shown for the shortcut in the settings page.
QString ShownKey(GlobalShortcutsSettingsPage *page, const QString &id) {

  QTreeWidget *list = page->findChild<QTreeWidget*>(u"list"_s);
  for (int i = 0; i < list->topLevelItemCount(); ++i) {
    if (list->topLevelItem(i)->data(0, Qt::UserRole).toString() == id) {
      return list->topLevelItem(i)->text(1);
    }
  }

  return QString();

}

// Selects the shortcut in the settings page.
GlobalShortcutsBackend *KGlobalAccelBackend(GlobalShortcutsManager *manager) {

  const QList<GlobalShortcutsBackend*> backends = manager->findChildren<GlobalShortcutsBackend*>();
  for (GlobalShortcutsBackend *backend : backends) {
    if (backend->type() == GlobalShortcutsBackend::Type::KGlobalAccel) return backend;
  }

  return nullptr;

}

void SelectShortcut(GlobalShortcutsSettingsPage *page, const QString &id) {

  QTreeWidget *list = page->findChild<QTreeWidget*>(u"list"_s);
  for (int i = 0; i < list->topLevelItemCount(); ++i) {
    if (list->topLevelItem(i)->data(0, Qt::UserRole).toString() == id) {
      list->setCurrentItem(list->topLevelItem(i));
      return;
    }
  }

}

// Opens the key grabber for the selected shortcut in the settings page, and presses the key, or cancels it without a key.
void GrabKey(GlobalShortcutsSettingsPage *page, const QKeySequence &key_sequence = QKeySequence()) {

  QTimer::singleShot(0, [key_sequence]() {
    QDialog *grabber = qobject_cast<QDialog*>(QApplication::activeModalWidget());
    if (!grabber) return;
    if (key_sequence.isEmpty()) {
      grabber->reject();
      return;
    }
    QKeyEvent event(QEvent::ShortcutOverride, key_sequence[0].key(), key_sequence[0].keyboardModifiers());
    QCoreApplication::sendEvent(grabber, &event);
  });
  // The key grabber is opened by the custom radio button.
  page->findChild<QRadioButton*>(u"radio_custom"_s)->click();

}

QKeySequence SavedShortcut(const QString &id) {

  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  const QKeySequence key_sequence = QKeySequence::fromString(s.value(id).toString());
  s.endGroup();
  return key_sequence;

}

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

  // The variables can also be inherited from the environment, so the session bus also has to be another session bus than the one of the process which runs the test on the private session bus.
  static bool OnPrivateSessionBus() {

    if (qEnvironmentVariable(kPrivateSessionBusVariable) != "1"_L1 || !qEnvironmentVariableIsSet(kParentSessionBusAddressVariable)) return false;
    const QString session_bus_address = qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS");
    return !session_bus_address.isEmpty() && session_bus_address != qEnvironmentVariable(kParentSessionBusAddressVariable);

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
    environment.insert(QLatin1String(kParentSessionBusAddressVariable), qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS"));
    // The test is already selected for this shard, in the child process it's the only test, which would not run in another shard than the first.
    environment.remove(u"GTEST_TOTAL_SHARDS"_s);
    environment.remove(u"GTEST_SHARD_INDEX"_s);
    // The test is already repeated in this process, the fake KGlobalAccel is not registered again in the same child process.
    environment.remove(u"GTEST_REPEAT"_s);
    // The platform is also used in the child process, like when it was given with -platform.
    if (!QGuiApplication::platformName().isEmpty()) {
      environment.insert(u"QT_QPA_PLATFORM"_s, QGuiApplication::platformName());
    }
    QProcess process;
    process.setProcessEnvironment(environment);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(dbus_run_session, QStringList() << u"--"_s << QCoreApplication::applicationFilePath() << u"--gtest_filter=%1.%2"_s.arg(QString::fromUtf8(test_info->test_suite_name()), QString::fromUtf8(test_info->name())));
    ASSERT_TRUE(process.waitForFinished(60000));
    const QByteArray output = process.readAll();
    EXPECT_EQ(QProcess::NormalExit, process.exitStatus()) << output.toStdString();
    EXPECT_EQ(0, process.exitCode()) << output.toStdString();

  }

  // Presses the key of the shortcut like KGlobalAccel, which sends the signal from the component of the application when the action is active, until the action is triggered, the backend only gets the signal after it got the component.
  // The signal is only sent again when the backend didn't get it, so one key press can't trigger the action twice.
  // Returns how many times the action was triggered.
  static qsizetype PressKey(const FakeKGlobalAccel &fake_kglobalaccel, QAction *action, const QString &id) {

    QSignalSpy triggered_spy(action, &QAction::triggered);
    if (!fake_kglobalaccel.active.contains(id)) return 0;
    QElapsedTimer timer;
    timer.start();
    while (triggered_spy.isEmpty() && timer.elapsed() < 5000) {
      QDBusMessage message = QDBusMessage::createSignal(QLatin1String(kComponentPath), u"org.kde.kglobalaccel.Component"_s, u"globalShortcutPressed"_s);
      message << QCoreApplication::applicationName() << id << static_cast<qint64>(0);
      QDBusConnection::sessionBus().send(message);
      // The bus delivers the messages of a connection in order, so when a call to the bus returned, the signal was delivered, the backend got it when it had the component.
      QDBusConnection::sessionBus().interface()->isServiceRegistered(QLatin1String(kKGlobalAccelService));
      QCoreApplication::processEvents();
      if (triggered_spy.isEmpty()) triggered_spy.wait(100);
    }
    triggered_spy.wait(200);

    return triggered_spy.count();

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

  // The shortcut is cleared in the settings.
  action->setShortcut(QKeySequence());
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  manager.ReloadSettings();
  ASSERT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  ASSERT_TRUE(action->shortcut().isEmpty());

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

// Regression test: a shortcut changed while KGlobalAccel was disabled was taken as not changed after a restart, so the shortcut stored by KGlobalAccel was loaded instead when it was enabled again.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutChangedWhileDisabledIsSetAfterRestart) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  {
    GlobalShortcutsManager manager;
    ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

    // KGlobalAccel is disabled and the shortcut is changed, like when the settings are saved.
    SetUseKGlobalAccel(false);
    Settings s;
    s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
    s.setValue(u"stop_after"_s, QKeySequence(Qt::Key_F6).toString());
    s.endGroup();
    manager.shortcuts().value(u"stop_after"_s).action->setShortcut(QKeySequence(Qt::Key_F6));
    manager.ReloadSettings();
  }

  // Strawberry is restarted, and KGlobalAccel is enabled again.
  GlobalShortcutsManager manager;
  QAction *action = manager.shortcuts().value(u"stop_after"_s).action;
  ASSERT_EQ(QKeySequence(Qt::Key_F6), action->shortcut());
  SetUseKGlobalAccel(true);
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), action->shortcut());

}

// A shortcut changed in the KDE settings while Strawberry was not running is kept when Strawberry is started, the saved shortcut is not taken as changed in Strawberry.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, StartingKeepsShortcutChangedInKDE) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  // The shortcut was registered before, both without and with the registered shortcuts saved.
  for (const bool registered_saved : {false, true}) {
    if (registered_saved) {
      Settings s;
      s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
      s.setValue(u"stop_after"_s, kStopAfterKey.toString());
      s.beginGroup(GlobalShortcutsSettings::kKGlobalAccelRegisteredGroup);
      s.setValue(u"stop_after"_s, kStopAfterKey.toString());
      s.endGroup();
      s.endGroup();
    }
    FakeKGlobalAccel::Action stored_action;
    stored_action.keys = Keys(QKeySequence(Qt::Key_F5));
    stored_action.fresh = false;
    fake_kglobalaccel.actions.insert(u"stop_after"_s, stored_action);

    GlobalShortcutsManager manager;

    EXPECT_EQ(Keys(QKeySequence(Qt::Key_F5)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys) << registered_saved;
    EXPECT_EQ(QKeySequence(Qt::Key_F5), manager.shortcuts().value(u"stop_after"_s).action->shortcut()) << registered_saved;
  }

}

// Regression test: a shortcut changed in the KDE settings was only set for the action, the application wide shortcut still had the key from before, and the shortcut was not saved.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutChangedInKDEIsSetEverywhere) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const GlobalShortcutsManager::Shortcut shortcut = manager.shortcuts().value(u"stop_after"_s);
  ASSERT_EQ(GlobalShortcutsManager::ApplicationKeySequences(kStopAfterKey), shortcut.shortcut->keys());

  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F5));
  manager.ReloadSettings();

  EXPECT_EQ(QKeySequence(Qt::Key_F5), shortcut.action->shortcut());
  EXPECT_EQ(GlobalShortcutsManager::ApplicationKeySequences(QKeySequence(Qt::Key_F5)), shortcut.shortcut->keys());
  EXPECT_EQ(QKeySequence(Qt::Key_F5), SavedShortcut(u"stop_after"_s));

}

// Regression test: a shortcut removed in the KDE settings was kept in Strawberry, and setting the same key again didn't set it in KGlobalAccel.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutRemovedInKDEIsRemoved) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const GlobalShortcutsManager::Shortcut shortcut = manager.shortcuts().value(u"stop_after"_s);
  ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  fake_kglobalaccel.actions[u"stop_after"_s].keys.clear();
  manager.ReloadSettings();

  EXPECT_TRUE(shortcut.action->shortcut().isEmpty());
  EXPECT_EQ(GlobalShortcutsManager::ApplicationKeySequences(QKeySequence()), shortcut.shortcut->keys());
  EXPECT_TRUE(SavedShortcut(u"stop_after"_s).isEmpty());

  // Setting the key again sets it in KGlobalAccel.
  shortcut.action->setShortcut(kStopAfterKey);
  manager.ReloadSettings();

  EXPECT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(kStopAfterKey, shortcut.action->shortcut());

}

// When setting a shortcut fails, the shortcut is kept, and set the next time.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, FailedSetShortcutKeepsShortcut) {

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

  fake_kglobalaccel.fail_set_shortcut = true;
  action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  EXPECT_EQ(QKeySequence(Qt::Key_F6), action->shortcut());

  fake_kglobalaccel.fail_set_shortcut = false;
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), action->shortcut());

}

// Regression test: the play/pause key returned by KGlobalAccel was saved as it was, but loaded normalized, so after a restart, the shortcut was taken as changed in Strawberry, and replaced the shortcut in KGlobalAccel.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, PlayPauseKeyFromKDEIsNotTakenAsChanged) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  const QList<int> toggle_play_pause_keys = Keys(QKeySequence(Qt::Key_MediaTogglePlayPause));

  {
    GlobalShortcutsManager manager;
    ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

    // The play/pause key is set for the shortcut in the KDE settings, which KGlobalAccel returns as the toggle play/pause key.
    fake_kglobalaccel.actions[u"stop_after"_s].keys = toggle_play_pause_keys;
    manager.ReloadSettings();
    ASSERT_EQ(QKeySequence(Qt::Key_MediaPlay), manager.shortcuts().value(u"stop_after"_s).action->shortcut());
  }

  // Strawberry is restarted.
  GlobalShortcutsManager manager;

  EXPECT_EQ(toggle_play_pause_keys, fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_MediaPlay), manager.shortcuts().value(u"stop_after"_s).action->shortcut());

}

// Regression test: a shortcut without a key was not registered, so after a shortcut was removed in the KDE settings, a shortcut set again in the KDE settings was not loaded.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutSetAgainInKDEIsLoaded) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  {
    GlobalShortcutsManager manager;
    QAction *action = manager.shortcuts().value(u"stop_after"_s).action;
    ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
    // The actions which never had a shortcut are not added to KGlobalAccel.
    EXPECT_FALSE(fake_kglobalaccel.actions.contains(u"love"_s));

    // The shortcut is removed and set again in the KDE settings.
    fake_kglobalaccel.actions[u"stop_after"_s].keys.clear();
    manager.ReloadSettings();
    ASSERT_TRUE(action->shortcut().isEmpty());
    fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F6));
    manager.ReloadSettings();

    EXPECT_EQ(QKeySequence(Qt::Key_F6), action->shortcut());
    EXPECT_EQ(QKeySequence(Qt::Key_F6), SavedShortcut(u"stop_after"_s));
    EXPECT_FALSE(fake_kglobalaccel.actions.contains(u"love"_s));

    // The shortcut is removed again.
    fake_kglobalaccel.actions[u"stop_after"_s].keys.clear();
    manager.ReloadSettings();
    ASSERT_TRUE(action->shortcut().isEmpty());
  }

  // The shortcut is set in the KDE settings while Strawberry is not running.
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F7));
  GlobalShortcutsManager manager;

  EXPECT_EQ(QKeySequence(Qt::Key_F7), manager.shortcuts().value(u"stop_after"_s).action->shortcut());
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

}

// Regression test: when releasing the key of a shortcut failed, the shortcut the key was moved to was replaced with the shortcut KGlobalAccel returned, so the key set in Strawberry was lost.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, FailedReleaseKeepsRequestedShortcut) {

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

  // The key is moved to another shortcut in the settings, and releasing it fails.
  fake_kglobalaccel.fail_release = true;
  stop_after_action->setShortcut(QKeySequence());
  show_osd_action->setShortcut(kStopAfterKey);
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s << u"show_osd"_s);
  manager.ReloadSettings();

  EXPECT_EQ(kStopAfterKey, show_osd_action->shortcut());
  EXPECT_TRUE(stop_after_action->shortcut().isEmpty());

  // The shortcuts are set the next time.
  fake_kglobalaccel.fail_release = false;
  manager.ReloadSettings();

  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  EXPECT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(kStopAfterKey, show_osd_action->shortcut());

}

// Regression test: when KGlobalAccel set a shortcut but returned an error, the registered shortcut wasn't changed, so when the shortcut was cleared again, it was taken as not changed, and the key was kept in KGlobalAccel.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ClearedShortcutIsReleasedAfterError) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *love_action = manager.shortcuts().value(u"love"_s).action;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  ASSERT_FALSE(fake_kglobalaccel.actions.contains(u"love"_s));
  ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  // A shortcut which was not registered before.
  fake_kglobalaccel.error_after_set_shortcut = u"love"_s;
  love_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"love"_s).keys);

  fake_kglobalaccel.error_after_set_shortcut.clear();
  love_action->setShortcut(QKeySequence());
  manager.ReloadSettings();

  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"love"_s).keys.isEmpty());
  EXPECT_TRUE(love_action->shortcut().isEmpty());

  // A shortcut which was registered without a key, which loads the keys KGlobalAccel has.
  fake_kglobalaccel.actions[u"stop_after"_s].keys.clear();
  manager.ReloadSettings();
  ASSERT_TRUE(stop_after_action->shortcut().isEmpty());

  fake_kglobalaccel.error_after_set_shortcut = u"stop_after"_s;
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F7));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  fake_kglobalaccel.error_after_set_shortcut.clear();
  stop_after_action->setShortcut(QKeySequence());
  manager.ReloadSettings();

  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  EXPECT_TRUE(stop_after_action->shortcut().isEmpty());

  // A shortcut set back to the registered shortcut after an error is set again.
  stop_after_action->setShortcut(kStopAfterKey);
  manager.ReloadSettings();
  ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  fake_kglobalaccel.error_after_set_shortcut = u"stop_after"_s;
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F8));
  manager.ReloadSettings();
  fake_kglobalaccel.error_after_set_shortcut.clear();
  stop_after_action->setShortcut(kStopAfterKey);
  manager.ReloadSettings();

  EXPECT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(kStopAfterKey, stop_after_action->shortcut());

}

// Regression test: when loading the shortcut KGlobalAccel has failed, the shortcut was taken as changed in Strawberry, so the next time, the shortcut changed in the KDE settings was replaced.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, FailedLoadKeepsShortcutChangedInKDE) {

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

  // F5 is set in the KDE settings, and loading it fails.
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F5));
  fake_kglobalaccel.fail_set_shortcut = true;
  manager.ReloadSettings();
  ASSERT_EQ(kStopAfterKey, action->shortcut());

  fake_kglobalaccel.fail_set_shortcut = false;
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F5)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F5), action->shortcut());

}

// Regression test: a key set in the KDE settings for a shortcut was shown in the settings page also when another shortcut had the same key changed there but not saved, so saving the settings set the key for both shortcuts, and KGlobalAccel didn't set it for the shortcut changed in the settings page.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, UnsavedShortcutGetsKeySetInKDE) {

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
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F5));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F5)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);

  GlobalShortcutsSettingsPage page(nullptr, &manager);
  page.Load();
  page.findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);

  // F6 is set for a shortcut in the settings page.
  SelectShortcut(&page, u"stop_after"_s);
  GrabKey(&page, QKeySequence(Qt::Key_F6));

  // F6 is set for another shortcut in the KDE settings, while the key grabber is used for a third shortcut.
  SelectShortcut(&page, u"next_track"_s);
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F6));
  GrabKey(&page);
  ASSERT_EQ(QKeySequence(Qt::Key_F6), show_osd_action->shortcut());

  page.Save();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"show_osd"_s).keys.isEmpty());
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());
  EXPECT_TRUE(show_osd_action->shortcut().isEmpty());

}

// Regression test: a key set in the KDE settings was compared with the key a shortcut had in the settings page before the key grabber, so it was cleared, also when the shortcut got another key from the key grabber.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySetInKDEIsKeptWhenUnsavedShortcutGetsAnotherKey) {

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
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F5));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F5)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);

  GlobalShortcutsSettingsPage page(nullptr, &manager);
  page.Load();
  page.findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);

  // F6 is set for a shortcut in the settings page.
  SelectShortcut(&page, u"stop_after"_s);
  GrabKey(&page, QKeySequence(Qt::Key_F6));

  // F6 is set for another shortcut in the KDE settings, while F7 is set for the first shortcut with the key grabber.
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F6));
  GrabKey(&page, QKeySequence(Qt::Key_F7));
  ASSERT_EQ(QKeySequence(Qt::Key_F6), show_osd_action->shortcut());

  page.Save();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F7), stop_after_action->shortcut());
  EXPECT_EQ(QKeySequence(Qt::Key_F6), show_osd_action->shortcut());

}

// Regression test: clicking None for a shortcut without a key wasn't taken as changed, because the key was the same as the registered key, so a key set in the KDE settings since was loaded, instead of removed.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, NoneClickedRemovesKeySetInKDE) {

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

  // The shortcut is removed in the KDE settings.
  fake_kglobalaccel.actions[u"stop_after"_s].keys.clear();
  manager.ReloadSettings();
  ASSERT_TRUE(action->shortcut().isEmpty());

  GlobalShortcutsSettingsPage page(nullptr, &manager);
  page.Load();
  page.findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);

  // F6 is set in the KDE settings, then None is clicked for the shortcut.
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F6));
  SelectShortcut(&page, u"stop_after"_s);
  page.findChild<QRadioButton*>(u"radio_none"_s)->click();

  page.Save();

  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  EXPECT_TRUE(action->shortcut().isEmpty());

}

// Regression test: only the first key KGlobalAccel has for a shortcut was kept, so when another key of that shortcut was set for another shortcut, it was not released, and KGlobalAccel didn't set it, also not the next times.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, OtherKeyFromKDEIsReleased) {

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
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F5));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F5)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);

  // F5 and F6 are set for the shortcut in the KDE settings, Strawberry uses the first.
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F5)) + Keys(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();
  ASSERT_EQ(QKeySequence(Qt::Key_F5), show_osd_action->shortcut());

  // F6 is set for another shortcut in Strawberry.
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F5)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());
  EXPECT_EQ(QKeySequence(Qt::Key_F5), show_osd_action->shortcut());

}

// Regression test: a key loaded from the KDE settings which was cleared because a shortcut changed in the settings page had the same key was taken as changed there, so it stayed cleared when that shortcut got another key, and saving removed it from KGlobalAccel.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ClearedKeySetInKDEIsShownAgainWhenUnsavedShortcutGetsAnotherKey) {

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
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F5));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F5)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);

  GlobalShortcutsSettingsPage page(nullptr, &manager);
  page.Load();
  page.findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);

  // F6 is set for a shortcut in the settings page.
  SelectShortcut(&page, u"stop_after"_s);
  GrabKey(&page, QKeySequence(Qt::Key_F6));

  // F6 is set for another shortcut in the KDE settings, it's cleared in the settings page when the key grabber is cancelled for a third shortcut.
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F6));
  SelectShortcut(&page, u"next_track"_s);
  GrabKey(&page);
  ASSERT_EQ(QKeySequence(Qt::Key_F6), show_osd_action->shortcut());
  EXPECT_TRUE(ShownKey(&page, u"show_osd"_s).isEmpty());

  // F7 is set for the first shortcut, so the key loaded from the KDE settings is kept.
  SelectShortcut(&page, u"stop_after"_s);
  GrabKey(&page, QKeySequence(Qt::Key_F7));
  EXPECT_EQ(QKeySequence(Qt::Key_F6).toString(QKeySequence::NativeText), ShownKey(&page, u"show_osd"_s));

  page.Save();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F7), stop_after_action->shortcut());
  EXPECT_EQ(QKeySequence(Qt::Key_F6), show_osd_action->shortcut());

}

// Regression test: a shortcut changed in the settings page was taken as not changed when the shortcut loaded from KGlobalAccel was the same, so it was replaced when the shortcut was changed in the KDE settings again.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, UnsavedShortcutIsKeptWhenChangedInKDE) {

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
  page.findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);

  // F6 is set for the shortcut in the settings page.
  SelectShortcut(&page, u"stop_after"_s);
  GrabKey(&page, QKeySequence(Qt::Key_F6));

  // F6 and then F7 is set in the KDE settings, while the key grabber is used for another shortcut.
  SelectShortcut(&page, u"show_osd"_s);
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F6));
  GrabKey(&page);
  ASSERT_EQ(QKeySequence(Qt::Key_F6), action->shortcut());
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F7));
  GrabKey(&page);
  ASSERT_EQ(QKeySequence(Qt::Key_F7), action->shortcut());

  page.Save();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), action->shortcut());

}

// Regression test: the shortcuts are registered again after the key grabber, which can load a shortcut changed in the KDE settings, but the settings page still had the shortcut from before, so saving the settings set that shortcut in KGlobalAccel.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyGrabberKeepsShortcutChangedInKDE) {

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
  page.findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);

  // The shortcut is changed in the KDE settings while the settings are open.
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F5));

  // The key grabber is opened and cancelled.
  QTimer::singleShot(0, []() {
    QDialog *grabber = qobject_cast<QDialog*>(QApplication::activeModalWidget());
    ASSERT_NE(nullptr, grabber);
    grabber->reject();
  });
  page.findChild<QRadioButton*>(u"radio_custom"_s)->click();
  ASSERT_EQ(QKeySequence(Qt::Key_F5), action->shortcut());

  page.Save();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F5)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F5), action->shortcut());

}

// Regression test: the keys KGlobalAccel returned when the shortcuts were registered were used when another key of a shortcut was released, so a key set for that shortcut in the KDE settings since was removed.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyAddedInKDEIsKeptWhenOtherKeyIsReleased) {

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
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F5));
  manager.ReloadSettings();

  // F5 and F6 are set for the shortcut in the KDE settings.
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F5)) + Keys(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();
  ASSERT_EQ(QKeySequence(Qt::Key_F5), show_osd_action->shortcut());

  // F7 is also set for the shortcut in the KDE settings, and F6 is set for another shortcut in Strawberry.
  fake_kglobalaccel.actions[u"show_osd"_s].keys << Keys(QKeySequence(Qt::Key_F7));
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F5)) + Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());
  EXPECT_EQ(QKeySequence(Qt::Key_F5), show_osd_action->shortcut());

}

// Regression test: the shortcuts changed in the settings were only kept in memory, so a shortcut set again to the key it was registered with while KGlobalAccel was disabled was not taken as changed after a restart, and the shortcut set in the KDE settings was loaded instead.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutSetToSameKeyWhileDisabledIsSetAfterRestart) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  {
    GlobalShortcutsManager manager;
    manager.ReloadSettings();
    ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

    // KGlobalAccel is disabled, and the shortcut is changed in the KDE settings.
    SetUseKGlobalAccel(false);
    manager.ReloadSettings();
    fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F5));

    // The shortcut is set to the same key again in the settings.
    manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  }

  // Strawberry is restarted with KGlobalAccel enabled.
  SetUseKGlobalAccel(true);
  GlobalShortcutsManager manager;
  manager.ReloadSettings();

  EXPECT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(kStopAfterKey, manager.shortcuts().value(u"stop_after"_s).action->shortcut());

}

// Regression test: when another key of a shortcut was released, the keys were read and set with shortcut() and setShortcut(), which only have the first key of a key sequence, so a key sequence with more keys set in the KDE settings was changed to its first key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySequenceFromKDEIsKeptWhenOtherKeyIsReleased) {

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
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F5));
  manager.ReloadSettings();

  // F6 and Ctrl+K, Ctrl+C are also set for the shortcut in the KDE settings.
  const QKeySequence key_sequence(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  const int key_sequence_first_key = key_sequence[0].toCombined();
  FakeKGlobalAccel::Action &show_osd = fake_kglobalaccel.actions[u"show_osd"_s];
  show_osd.keys = Keys(QKeySequence(Qt::Key_F5)) + Keys(QKeySequence(Qt::Key_F6)) + QList<int>() << key_sequence_first_key;
  show_osd.SetKeySequence(key_sequence);

  // F6 is set for another shortcut in Strawberry.
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F5)) + QList<int>() << key_sequence_first_key, fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(key_sequence, fake_kglobalaccel.actions.value(u"show_osd"_s).KeySequenceWithFirstKey(key_sequence_first_key));
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());

}

// Regression test: without shortcutKeys(), in KGlobalAccel before KDE Frameworks 5.90, the keys of a shortcut can't be read without changing the key sequences with more keys, so the key was not released from the other shortcut, and the key could not be moved to another shortcut.
// The other shortcut is released when the key is its only key, like when it was cleared in the settings.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, OtherShortcutIsReleasedWithoutShortcutKeys) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.shortcut_keys = false;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);

  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"show_osd"_s).keys.isEmpty());
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());
  EXPECT_TRUE(show_osd_action->shortcut().isEmpty());

}

// Regression test: without shortcutKeys(), the whole other shortcut was released, so its other keys, like the keys set in the KDE settings, were removed.
// The key is not moved then, the other shortcut keeps its keys, and the key is tried again the next time.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, OtherShortcutWithOtherKeysIsKeptWithoutShortcutKeys) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.shortcut_keys = false;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F5));
  manager.ReloadSettings();

  // F5 and F6 are set for the shortcut in the KDE settings, and F6 is set for another shortcut in Strawberry.
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F5)) + Keys(QKeySequence(Qt::Key_F6));
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F5)) + Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F5), show_osd_action->shortcut());
  EXPECT_FALSE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.contains(Qt::Key_F6));
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());

  // F5 is removed in the KDE settings, then the key is moved.
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"show_osd"_s).keys.isEmpty());
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());

}

// Regression test: when KGlobalAccel stopped while the settings were saved, a shortcut not changed in the settings kept the key which was set for a shortcut changed there, like with KGlobalAccel, which releases it, but the shortcuts were registered with the other backends, so both shortcuts had the key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyIsRemovedFromOtherShortcutWhenKGlobalAccelIsNotUsed) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  // KGlobalAccel is not running.
  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  QAction *mute_action = manager.shortcuts().value(u"mute"_s).action;
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.shortcuts().value(u"show_osd"_s).shortcut->setKeys(GlobalShortcutsManager::ApplicationKeySequences(QKeySequence(Qt::Key_F6)));
  ASSERT_FALSE(manager.shortcuts().value(u"show_osd"_s).shortcut->keys().isEmpty());
  mute_action->setShortcut(QKeySequence(Qt::Key_F7));
  {
    Settings s;
    s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
    s.setValue(u"show_osd"_s, QKeySequence(Qt::Key_F6).toString());
    s.endGroup();
  }

  // Saved like with KGlobalAccel, the shortcut not changed keeps the key.
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.shortcuts().value(u"stop_after"_s).shortcut->setKeys(GlobalShortcutsManager::ApplicationKeySequences(QKeySequence(Qt::Key_F6)));
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  manager.ReloadSettings();

  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());
  EXPECT_TRUE(show_osd_action->shortcut().isEmpty());
  EXPECT_TRUE(manager.shortcuts().value(u"show_osd"_s).shortcut->keys().isEmpty());
  EXPECT_EQ(QKeySequence(Qt::Key_F7), mute_action->shortcut());
  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  EXPECT_TRUE(s.contains(u"show_osd"_s));
  EXPECT_TRUE(s.value(u"show_osd"_s).toString().isEmpty());
  s.endGroup();

  // The shortcuts changed are only used once.
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();
  EXPECT_EQ(QKeySequence(Qt::Key_F6), show_osd_action->shortcut());

}

// Opens the settings page, sets F6 for stop_after in it, and F6 and F7 for show_osd in the KDE settings, which is not shown for show_osd after the key grabber is cancelled for another shortcut.
void HideKeyFromKDEInSettingsPage(GlobalShortcutsManager *manager, FakeKGlobalAccel *fake_kglobalaccel, GlobalShortcutsSettingsPage *page) {

  manager->shortcuts().value(u"show_osd"_s).action->setShortcut(QKeySequence(Qt::Key_F5));
  manager->ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F5)), fake_kglobalaccel->actions.value(u"show_osd"_s).keys);

  page->Load();
  page->findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);

  SelectShortcut(page, u"stop_after"_s);
  GrabKey(page, QKeySequence(Qt::Key_F6));

  fake_kglobalaccel->actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F6)) + Keys(QKeySequence(Qt::Key_F7));
  SelectShortcut(page, u"next_track"_s);
  GrabKey(page);
  ASSERT_EQ(QKeySequence(Qt::Key_F6), manager->shortcuts().value(u"show_osd"_s).action->shortcut());
  ASSERT_TRUE(ShownKey(page, u"show_osd"_s).isEmpty());

}

// Regression test: a key loaded from the KDE settings which was not shown in the settings page, because a shortcut changed there had the same key, was saved as no shortcut, so all keys of that shortcut were removed from KGlobalAccel, not only the key changed in the settings page.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyNotShownInSettingsPageKeepsOtherKeysFromKDE) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  GlobalShortcutsSettingsPage page(nullptr, &manager);
  HideKeyFromKDEInSettingsPage(&manager, &fake_kglobalaccel, &page);
  if (HasFatalFailure()) return;

  page.Save();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), manager.shortcuts().value(u"stop_after"_s).action->shortcut());
  EXPECT_EQ(QKeySequence(Qt::Key_F7), manager.shortcuts().value(u"show_osd"_s).action->shortcut());

}

// Regression test: a key loaded from the KDE settings which was not shown in the settings page, because a shortcut changed there had the same key, was only shown again after the key grabber was used, not when None was clicked for the shortcut changed there.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyNotShownInSettingsPageIsShownAgainWhenNoneIsClicked) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  GlobalShortcutsSettingsPage page(nullptr, &manager);
  HideKeyFromKDEInSettingsPage(&manager, &fake_kglobalaccel, &page);
  if (HasFatalFailure()) return;

  SelectShortcut(&page, u"stop_after"_s);
  page.findChild<QRadioButton*>(u"radio_none"_s)->click();
  EXPECT_EQ(QKeySequence(Qt::Key_F6).toString(QKeySequence::NativeText), ShownKey(&page, u"show_osd"_s));

  page.Save();

  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)) + Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), manager.shortcuts().value(u"show_osd"_s).action->shortcut());

}

// Regression test: when the keys of a shortcut could not be read, like when KGlobalAccel doesn't reply, they were still read for each other shortcut, also when registering the shortcuts without changes, so registering waited until each call timed out.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeysOfOtherShortcutsAreNotReadAfterError) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  manager.shortcuts().value(u"show_osd"_s).action->setShortcut(QKeySequence(Qt::Key_F5));
  manager.ReloadSettings();

  // The keys are not read when registering, setShortcutKeys() returns the whole key sequences.
  fake_kglobalaccel.fail_shortcut_keys = true;
  fake_kglobalaccel.shortcut_keys_calls = 0;
  manager.ReloadSettings();
  EXPECT_EQ(0, fake_kglobalaccel.shortcut_keys_calls);

  // The keys of the other shortcuts are also only read once when releasing the key, and not read again when registering.
  fake_kglobalaccel.shortcut_keys_calls = 0;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  EXPECT_EQ(1, fake_kglobalaccel.shortcut_keys_calls);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());

}

// Regression test: a shortcut which got a media key from the KDE settings was taken as a media shortcut, so the keys changed in the KDE settings later were not used for it.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, MediaKeyFromKDEIsChangedInKDEAgain) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *action = manager.shortcuts().value(u"stop_after"_s).action;

  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_MediaPlay));
  manager.ReloadSettings();
  ASSERT_EQ(QKeySequence(Qt::Key_MediaPlay), action->shortcut());

  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F7));
  manager.ReloadSettings();

  EXPECT_EQ(QKeySequence(Qt::Key_F7), action->shortcut());

}

// Regression test: KGlobalAccel only returns the first key of a key sequence when setting a shortcut, so a key sequence with more keys set in the KDE settings was used and saved as its first key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySequenceFromKDEIsUsedWhole) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *action = manager.shortcuts().value(u"stop_after"_s).action;

  const QKeySequence key_sequence(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  const int key_sequence_first_key = key_sequence[0].toCombined();
  FakeKGlobalAccel::Action &stop_after = fake_kglobalaccel.actions[u"stop_after"_s];
  stop_after.keys = QList<int>() << key_sequence_first_key;
  stop_after.SetKeySequence(key_sequence);
  manager.ReloadSettings();

  EXPECT_EQ(key_sequence, action->shortcut());
  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  EXPECT_EQ(key_sequence.toString(), s.value(u"stop_after"_s).toString());
  s.endGroup();

}

// Regression test: KGlobalAccel can return an empty key for a key it can't use, and the first key was used, so the shortcut was saved as no shortcut, also when there was another key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, EmptyKeyFromKDEIsSkipped) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *action = manager.shortcuts().value(u"stop_after"_s).action;

  fake_kglobalaccel.actions[u"stop_after"_s].keys = QList<int>() << 0 << Keys(QKeySequence(Qt::Key_F7));
  manager.ReloadSettings();

  EXPECT_EQ(QKeySequence(Qt::Key_F7), action->shortcut());

}

// Regression test: the whole key sequences were only read when KGlobalAccel returned other keys than the shortcut has, it only returns the first key of each key sequence, so a key sequence with more keys set in the KDE settings, which starts with the key of the shortcut, was not used.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySequenceFromKDEStartingWithKeyIsUsed) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *action = manager.shortcuts().value(u"stop_after"_s).action;

  const QKeySequence key_sequence(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  const QKeySequence first_key(key_sequence[0]);
  action->setShortcut(first_key);
  manager.ReloadSettings();
  ASSERT_EQ(Keys(first_key), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  // The key sequence is set in the KDE settings.
  fake_kglobalaccel.actions[u"stop_after"_s].SetKeySequence(key_sequence);
  manager.ReloadSettings();

  EXPECT_EQ(key_sequence, action->shortcut());

}

// Regression test: when a key was taken from a shortcut not changed in the settings page with the key grabber, the shortcut was taken as changed to no shortcut, so all its keys were removed from KGlobalAccel, not only that key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, GrabbedKeyIsOnlyKeyRemovedFromOtherShortcut) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();
  // F7 is also set for the shortcut in the KDE settings.
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F6)) + Keys(QKeySequence(Qt::Key_F7));

  GlobalShortcutsSettingsPage page(nullptr, &manager);
  page.Load();
  page.findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);
  ASSERT_EQ(QKeySequence(Qt::Key_F6).toString(QKeySequence::NativeText), ShownKey(&page, u"show_osd"_s));

  SelectShortcut(&page, u"stop_after"_s);
  GrabKey(&page, QKeySequence(Qt::Key_F6));
  ASSERT_TRUE(ShownKey(&page, u"show_osd"_s).isEmpty());

  page.Save();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F7), show_osd_action->shortcut());

}

// Without KGlobalAccel, the key which is not shown is removed from the shortcut not changed in the settings page, so two shortcuts don't have the same key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyNotShownInSettingsPageIsRemovedWithoutKGlobalAccel) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  GlobalShortcutsSettingsPage page(nullptr, &manager);
  HideKeyFromKDEInSettingsPage(&manager, &fake_kglobalaccel, &page);
  if (HasFatalFailure()) return;

  page.findChild<QCheckBox*>(u"checkbox_kglobalaccel"_s)->setChecked(false);
  page.Save();

  EXPECT_EQ(QKeySequence(Qt::Key_F6), manager.shortcuts().value(u"stop_after"_s).action->shortcut());
  EXPECT_TRUE(manager.shortcuts().value(u"show_osd"_s).action->shortcut().isEmpty());

}

// Regression test: clicking Default for a shortcut didn't remove its default key from another shortcut changed in the settings page, so both shortcuts were saved with the same key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, DefaultKeyIsRemovedFromOtherChangedShortcut) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence next_track_default_key = manager.shortcuts().value(u"next_track"_s).default_key;
  ASSERT_FALSE(next_track_default_key.isEmpty());

  GlobalShortcutsSettingsPage page(nullptr, &manager);
  page.Load();
  page.findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);

  // The key is taken from next_track with the key grabber, then Default is clicked for next_track.
  SelectShortcut(&page, u"stop_after"_s);
  GrabKey(&page, next_track_default_key);
  ASSERT_EQ(next_track_default_key.toString(QKeySequence::NativeText), ShownKey(&page, u"stop_after"_s));
  ASSERT_TRUE(ShownKey(&page, u"next_track"_s).isEmpty());
  SelectShortcut(&page, u"next_track"_s);
  page.findChild<QRadioButton*>(u"radio_default"_s)->click();
  EXPECT_TRUE(ShownKey(&page, u"stop_after"_s).isEmpty());

  page.Save();

  EXPECT_TRUE(manager.shortcuts().value(u"stop_after"_s).action->shortcut().isEmpty());
  EXPECT_EQ(next_track_default_key, manager.shortcuts().value(u"next_track"_s).action->shortcut());

}

// Regression test: KGlobalAccel also doesn't set a key which is a part of a key sequence of another action, only the same key sequence was released from the other shortcut, so a key sequence with more keys set in the KDE settings, which starts with the key, was kept, and the key was not set.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySequenceFromKDEStartingWithKeyIsReleased) {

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
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F5));
  manager.ReloadSettings();

  // Ctrl+K, Ctrl+C and F7 are set for the shortcut in the KDE settings, and Ctrl+K is set for another shortcut in Strawberry.
  const QKeySequence key_sequence(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  const QKeySequence first_key(key_sequence[0]);
  FakeKGlobalAccel::Action &show_osd = fake_kglobalaccel.actions[u"show_osd"_s];
  show_osd.keys = Keys(first_key) + Keys(QKeySequence(Qt::Key_F7));
  show_osd.SetKeySequence(key_sequence);
  stop_after_action->setShortcut(first_key);
  manager.ReloadSettings();

  EXPECT_EQ(Keys(first_key), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(first_key, stop_after_action->shortcut());
  EXPECT_EQ(QKeySequence(Qt::Key_F7), show_osd_action->shortcut());

}

// Regression test: when the default media key of a shortcut was moved to another shortcut, it was released from the shortcut in KGlobalAccel, but the shortcut kept it in Strawberry, since the shortcuts with a media key keep it, so both shortcuts had the key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, MediaKeyMovedToOtherShortcutIsRemovedFromShortcut) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  ASSERT_EQ(media_next_key, next_track_action->shortcut());
  ASSERT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"next_track"_s).keys);

  GlobalShortcutsSettingsPage page(nullptr, &manager);
  page.Load();
  page.findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);

  SelectShortcut(&page, u"stop_after"_s);
  GrabKey(&page, media_next_key);
  page.Save();

  EXPECT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"next_track"_s).keys.isEmpty());
  EXPECT_EQ(media_next_key, manager.shortcuts().value(u"stop_after"_s).action->shortcut());
  EXPECT_TRUE(next_track_action->shortcut().isEmpty());
  EXPECT_TRUE(ShownKey(&page, u"next_track"_s).isEmpty());

}

// Regression test: when KGlobalAccel stopped after the settings page was loaded, the key which is not shown was still kept for the shortcut not changed in the settings page, so two shortcuts had the same key with the other backends.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyNotShownInSettingsPageIsRemovedWhenKGlobalAccelStopped) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  GlobalShortcutsSettingsPage page(nullptr, &manager);
  HideKeyFromKDEInSettingsPage(&manager, &fake_kglobalaccel, &page);
  if (HasFatalFailure()) return;

  ASSERT_TRUE(QDBusConnection::sessionBus().unregisterService(QLatin1String(kKGlobalAccelService)));
  page.Save();

  EXPECT_EQ(QKeySequence(Qt::Key_F6), manager.shortcuts().value(u"stop_after"_s).action->shortcut());
  EXPECT_TRUE(manager.shortcuts().value(u"show_osd"_s).action->shortcut().isEmpty());

}

// Regression test: after shortcutKeys() failed once, like when KGlobalAccel didn't reply, the whole other shortcut was released for the next shortcut changed in Strawberry, like when KGlobalAccel is too old to have shortcutKeys(), so its other keys were removed.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutKeysErrorDoesNotReleaseWholeShortcut) {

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
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  // F7 is also set for the shortcut in the KDE settings, two shortcuts are changed in Strawberry, and reading the keys fails once.
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F6)) + Keys(QKeySequence(Qt::Key_F7));
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  manager.shortcuts().value(u"mute"_s).action->setShortcut(QKeySequence(Qt::Key_F8));
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  // KGlobalAccel doesn't set the key, it's set the next time.
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)) + Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());

  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F7), show_osd_action->shortcut());

}

// Regression test: a key which was not shown in the settings page, and removed from the shortcut when saving while KGlobalAccel was stopped, was taken as the shortcut cleared when KGlobalAccel was started again, so all its keys were removed from KGlobalAccel, not only that key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyRemovedWhileKGlobalAccelStoppedIsOnlyKeyReleased) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  GlobalShortcutsSettingsPage page(nullptr, &manager);
  HideKeyFromKDEInSettingsPage(&manager, &fake_kglobalaccel, &page);
  if (HasFatalFailure()) return;

  ASSERT_TRUE(QDBusConnection::sessionBus().unregisterService(QLatin1String(kKGlobalAccelService)));
  page.Save();
  ASSERT_TRUE(manager.shortcuts().value(u"show_osd"_s).action->shortcut().isEmpty());

  // KGlobalAccel is started again.
  ASSERT_TRUE(QDBusConnection::sessionBus().registerService(QLatin1String(kKGlobalAccelService)));
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), manager.shortcuts().value(u"stop_after"_s).action->shortcut());
  EXPECT_EQ(QKeySequence(Qt::Key_F7), manager.shortcuts().value(u"show_osd"_s).action->shortcut());

}

// Regression test: a shortcut was set with setShortcut(), which only has the first key of each key sequence, so a key sequence with more keys was set as its first key, and a shortcut changed in Strawberry was set again each time, since KGlobalAccel returned another key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySequenceWithMoreKeysIsSet) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  const QKeySequence key_sequence(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  stop_after_action->setShortcut(key_sequence);
  manager.ReloadSettings();

  EXPECT_EQ(QList<int>() << key_sequence[0].toCombined(), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(key_sequence, fake_kglobalaccel.actions.value(u"stop_after"_s).KeySequenceWithFirstKey(key_sequence[0].toCombined()));
  EXPECT_EQ(key_sequence, stop_after_action->shortcut());

}

// Regression test: after shortcutKeys() failed once, the shortcuts were loaded from the reply of setShortcut(), which only has the first key of each key sequence, so a key sequence with more keys of a shortcut not changed was changed to its first key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySequenceWithMoreKeysIsKeptAfterShortcutKeysError) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *toggle_scrobbling_action = manager.shortcuts().value(u"toggle_scrobbling"_s).action;
  const QKeySequence key_sequence(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  toggle_scrobbling_action->setShortcut(key_sequence);
  manager.ReloadSettings();
  ASSERT_EQ(key_sequence, toggle_scrobbling_action->shortcut());

  // Another shortcut is changed in Strawberry, and reading the keys of the other shortcuts fails, the shortcut with the key sequence is registered after that.
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  manager.shortcuts().value(u"stop_after"_s).action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  EXPECT_EQ(key_sequence, toggle_scrobbling_action->shortcut());
  EXPECT_EQ(key_sequence, fake_kglobalaccel.actions.value(u"toggle_scrobbling"_s).KeySequenceWithFirstKey(key_sequence[0].toCombined()));

}

// The media key of next_track is removed in the KDE settings, Strawberry keeps it, then it's moved to another shortcut in Strawberry.
void MoveMediaKeyRemovedInKDE(FakeKGlobalAccel *fake_kglobalaccel) {

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;

  fake_kglobalaccel->actions[u"next_track"_s].keys.clear();
  manager.ReloadSettings();
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  stop_after_action->setShortcut(media_next_key);
  manager.ReloadSettings();

  EXPECT_EQ(Keys(media_next_key), fake_kglobalaccel->actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(media_next_key, stop_after_action->shortcut());
  EXPECT_TRUE(next_track_action->shortcut().isEmpty());

}

// Regression test: when the media key of a shortcut was removed in the KDE settings, Strawberry kept it for the shortcut, and when it was moved to another shortcut, both shortcuts had it in Strawberry, since KGlobalAccel didn't have it, so it was not released.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, MediaKeyRemovedInKDEIsRemovedWhenMovedToOtherShortcut) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  MoveMediaKeyRemovedInKDE(&fake_kglobalaccel);

}

// The same without shortcutKeys(), in KGlobalAccel before KDE Frameworks 5.90.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, MediaKeyRemovedInKDEIsRemovedWhenMovedToOtherShortcutWithoutShortcutKeys) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.shortcut_keys = false;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  MoveMediaKeyRemovedInKDE(&fake_kglobalaccel);

}

// Regression test: KGlobalAccel can set a key which another shortcut has, so when releasing the key from the other shortcut failed, the shortcut was still set, and taken as registered, so the key was not released again, and both shortcuts kept it.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyNotReleasedFromOtherShortcutIsReleasedNextTime) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.allow_duplicate_keys = true;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  // F7 is also set for the shortcut in the KDE settings, and reading the keys fails when the key is moved to another shortcut.
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F6)) + Keys(QKeySequence(Qt::Key_F7));
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F7), show_osd_action->shortcut());
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());

}

// Regression test: when a media key removed in the KDE settings was moved to another shortcut, and reading the keys of the other shortcuts failed, KGlobalAccel still set the key, so both shortcuts kept it in Strawberry, also after registering again.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, MediaKeyRemovedInKDEIsRemovedAfterReadError) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  fake_kglobalaccel.actions[u"next_track"_s].keys.clear();
  manager.ReloadSettings();
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  stop_after_action->setShortcut(media_next_key);
  manager.ReloadSettings();
  manager.ReloadSettings();

  EXPECT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(media_next_key, stop_after_action->shortcut());
  EXPECT_TRUE(next_track_action->shortcut().isEmpty());

}

// Regression test: without shortcutKeys(), when shortcut() failed, like when KGlobalAccel doesn't reply, it was still called for each other shortcut changed in Strawberry, so registering waited until each call timed out.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeysOfOtherShortcutsAreNotReadAfterErrorWithoutShortcutKeys) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.shortcut_keys = false;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  manager.ReloadSettings();

  fake_kglobalaccel.fail_shortcut = true;
  fake_kglobalaccel.shortcut_calls = 0;
  manager.shortcuts().value(u"stop_after"_s).action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.shortcuts().value(u"mute"_s).action->setShortcut(QKeySequence(Qt::Key_F8));
  manager.ReloadSettings();

  EXPECT_EQ(1, fake_kglobalaccel.shortcut_calls);

  // The keys are released and the shortcuts are set the next time.
  fake_kglobalaccel.fail_shortcut = false;
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F8)), fake_kglobalaccel.actions.value(u"mute"_s).keys);

}

// Regression test: without setShortcutKeys(), a key sequence with more keys was set as its first key, which is another shortcut.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySequenceWithMoreKeysIsNotSetWithoutShortcutKeys) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.shortcut_keys = false;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  const QKeySequence key_sequence(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  stop_after_action->setShortcut(key_sequence);
  manager.ReloadSettings();

  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  EXPECT_EQ(key_sequence, stop_after_action->shortcut());

}

// Regression test: when KGlobalAccel didn't reply when setting a shortcut, the other shortcuts were still set, so registering waited until each call timed out.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutsAreNotSetAfterNoReply) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  // next_track is set before the other shortcuts.
  fake_kglobalaccel.error_after_set_shortcut = u"next_track"_s;
  fake_kglobalaccel.set_shortcut_keys_calls = 0;
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  // The shortcut changed in Strawberry is released first, then next_track doesn't reply, and the other shortcuts are not set.
  EXPECT_EQ(2, fake_kglobalaccel.set_shortcut_keys_calls);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());

  // The shortcut changed in Strawberry is set the next time.
  fake_kglobalaccel.error_after_set_shortcut.clear();
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

}

// Regression test: the settings page only didn't show a key set in the KDE settings when it was the same as a key changed in the settings page, not when it was a part of it, or the other way around, so when KGlobalAccel stopped before saving, the other backends kept both shortcuts, and used the same first key for them.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySequenceStartingWithKeyFromSettingsPageIsNotShown) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *toggle_scrobbling_action = manager.shortcuts().value(u"toggle_scrobbling"_s).action;
  const QKeySequence key_sequence(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  toggle_scrobbling_action->setShortcut(key_sequence);
  manager.ReloadSettings();
  ASSERT_EQ(key_sequence, toggle_scrobbling_action->shortcut());

  GlobalShortcutsSettingsPage page(nullptr, &manager);
  page.Load();
  page.findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);

  SelectShortcut(&page, u"stop_after"_s);
  GrabKey(&page, QKeySequence(Qt::ControlModifier | Qt::Key_K));
  EXPECT_TRUE(ShownKey(&page, u"toggle_scrobbling"_s).isEmpty());

  // KGlobalAccel is stopped before saving.
  ASSERT_TRUE(QDBusConnection::sessionBus().unregisterService(QLatin1String(kKGlobalAccelService)));
  page.Save();

  EXPECT_EQ(QKeySequence(Qt::ControlModifier | Qt::Key_K), manager.shortcuts().value(u"stop_after"_s).action->shortcut());
  EXPECT_TRUE(toggle_scrobbling_action->shortcut().isEmpty());

}

// The key sequences of two shortcuts can start with the same key, KGlobalAccel sets both.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySequencesStartingWithSameKeyAreKept) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  const QKeySequence ctrl_k_ctrl_c(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  const QKeySequence ctrl_k_ctrl_x(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_X);
  show_osd_action->setShortcut(ctrl_k_ctrl_c);
  manager.ReloadSettings();

  stop_after_action->setShortcut(ctrl_k_ctrl_x);
  manager.ReloadSettings();

  EXPECT_EQ(ctrl_k_ctrl_c, fake_kglobalaccel.actions.value(u"show_osd"_s).KeySequenceWithFirstKey(ctrl_k_ctrl_c[0].toCombined()));
  EXPECT_EQ(ctrl_k_ctrl_x, fake_kglobalaccel.actions.value(u"stop_after"_s).KeySequenceWithFirstKey(ctrl_k_ctrl_x[0].toCombined()));
  EXPECT_EQ(ctrl_k_ctrl_c, show_osd_action->shortcut());
  EXPECT_EQ(ctrl_k_ctrl_x, stop_after_action->shortcut());

}

// A key which is a part of a key sequence of another shortcut, not its first key, is also released from the other shortcut, KGlobalAccel doesn't set it otherwise.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyInKeySequenceOfOtherShortcutIsReleased) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  const QKeySequence ctrl_k_ctrl_c(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  show_osd_action->setShortcut(ctrl_k_ctrl_c);
  manager.ReloadSettings();

  stop_after_action->setShortcut(QKeySequence(Qt::ControlModifier | Qt::Key_C));
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::ControlModifier | Qt::Key_C)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"show_osd"_s).keys.isEmpty());
  EXPECT_EQ(QKeySequence(Qt::ControlModifier | Qt::Key_C), stop_after_action->shortcut());
  EXPECT_TRUE(show_osd_action->shortcut().isEmpty());

}

// Regression test: a shortcut was released with setShortcut(), which KGlobalAccel can be built without, so a shortcut cleared in the settings was never released.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutIsReleasedWithShortcutKeys) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.fail_set_shortcut_legacy = true;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  ASSERT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  stop_after_action->setShortcut(QKeySequence());
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  manager.ReloadSettings();

  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  EXPECT_TRUE(stop_after_action->shortcut().isEmpty());

}

// Regression test: without setShortcutKeys(), a key sequence with more keys is not set, but it was still released from the other shortcuts, which lost all their keys.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySequenceWithMoreKeysIsNotReleasedWithoutShortcutKeys) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.shortcut_keys = false;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  // The other shortcut only has the key, so it would be released, like for a key sequence with one key.
  GlobalShortcutsManager manager;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);

  manager.shortcuts().value(u"stop_after"_s).action->setShortcut(QKeySequence(Qt::Key_F6, Qt::Key_F8));
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), show_osd_action->shortcut());

}

// Regression test: a shortcut changed in the settings didn't supersede a shortcut changed before with the same key which was still not set, so that shortcut took the key back the next time.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutChangedInSettingsSupersedesPendingShortcut) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;

  // The media key is removed in the KDE settings, then it's moved to another shortcut, and reading the keys fails, so that shortcut is still not set.
  fake_kglobalaccel.actions[u"next_track"_s].keys.clear();
  manager.ReloadSettings();
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  fake_kglobalaccel.shortcut_keys_times_out = true;
  stop_after_action->setShortcut(media_next_key);
  manager.ReloadSettings();
  fake_kglobalaccel.shortcut_keys_times_out = false;
  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  EXPECT_EQ(media_next_key, stop_after_action->shortcut());

  // The default key is set for the shortcut with the media key in the settings.
  next_track_action->setShortcut(media_next_key);
  manager.MarkShortcutsChanged(QStringList() << u"next_track"_s);
  manager.ReloadSettings();
  EXPECT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"next_track"_s).keys);
  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  manager.ReloadSettings();

  EXPECT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"next_track"_s).keys);
  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  EXPECT_EQ(media_next_key, next_track_action->shortcut());
  EXPECT_TRUE(stop_after_action->shortcut().isEmpty());

}

// Regression test: without KGlobalAccel, the settings page didn't show a key sequence with more keys when a shortcut changed there had a key which was a part of it, and saved it without the key, but the other backends only use the first key of a key sequence.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySequenceIsShownWithoutKGlobalAccelWhenFirstKeyIsNotChanged) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  GlobalShortcutsManager manager;
  QAction *toggle_scrobbling_action = manager.shortcuts().value(u"toggle_scrobbling"_s).action;
  const QKeySequence ctrl_k_ctrl_c(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  toggle_scrobbling_action->setShortcut(ctrl_k_ctrl_c);

  GlobalShortcutsSettingsPage page(nullptr, &manager);
  page.Load();
  page.findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);

  SelectShortcut(&page, u"stop_after"_s);
  GrabKey(&page, QKeySequence(Qt::ControlModifier | Qt::Key_C));
  EXPECT_EQ(ctrl_k_ctrl_c.toString(QKeySequence::NativeText), ShownKey(&page, u"toggle_scrobbling"_s));

  // The first key is the same.
  SelectShortcut(&page, u"mute"_s);
  GrabKey(&page, QKeySequence(Qt::ControlModifier | Qt::Key_K));
  EXPECT_TRUE(ShownKey(&page, u"toggle_scrobbling"_s).isEmpty());

  page.Save();

  EXPECT_TRUE(toggle_scrobbling_action->shortcut().isEmpty());
  EXPECT_EQ(QKeySequence(Qt::ControlModifier | Qt::Key_C), manager.shortcuts().value(u"stop_after"_s).action->shortcut());

}

// Regression test: when KGlobalAccel stopped while the shortcuts were registered, the shortcuts were taken as registered with KGlobalAccel, so the key of a shortcut changed in the settings was not removed from a shortcut not changed there, and both shortcuts had it.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyIsRemovedFromOtherShortcutWhenKGlobalAccelStopsWhileRegistering) {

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
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);

  // Saved like with KGlobalAccel, the shortcut not changed keeps the key, KGlobalAccel stops after the shortcut changed is released.
  fake_kglobalaccel.stop_after_release = true;
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  manager.ReloadSettings();

  // The key was removed by the settings, not moved by KGlobalAccel.
  EXPECT_FALSE(QDBusConnection::sessionBus().interface()->isServiceRegistered(QLatin1String(kKGlobalAccelService)));
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());
  EXPECT_TRUE(show_osd_action->shortcut().isEmpty());

}

// Regression test: when reading the keys of the other shortcuts timed out, the shortcuts were still set, so each call also waited until it timed out.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutsAreNotSetAfterReadingKeysTimesOut) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;

  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  fake_kglobalaccel.shortcut_keys_times_out = true;
  fake_kglobalaccel.set_shortcut_keys_calls = 0;
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  // Only the shortcut changed in Strawberry is released, before the keys are read.
  EXPECT_EQ(1, fake_kglobalaccel.set_shortcut_keys_calls);
  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  // The shortcuts are not active with KGlobalAccel, so the other backends are used.
  EXPECT_FALSE(KGlobalAccelBackend(&manager)->is_active());

  // The shortcut changed in Strawberry is set the next time.
  manager.ReloadSettings();
  EXPECT_TRUE(KGlobalAccelBackend(&manager)->is_active());
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());

}

// Regression test: when KGlobalAccel stopped while the shortcuts were set, the actions already added were kept, and added again when the shortcuts were registered again, so a shortcut was triggered twice when its key was pressed.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutIsTriggeredOnceAfterKGlobalAccelStoppedWhileRegistering) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.stop_after_set_shortcut = u"next_track"_s;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  ASSERT_FALSE(QDBusConnection::sessionBus().interface()->isServiceRegistered(QLatin1String(kKGlobalAccelService)));
  ASSERT_FALSE(KGlobalAccelBackend(&manager)->is_active());

  // KGlobalAccel is started again.
  fake_kglobalaccel.stop_after_set_shortcut.clear();
  ASSERT_TRUE(QDBusConnection::sessionBus().registerService(QLatin1String(kKGlobalAccelService)));
  manager.ReloadSettings();
  ASSERT_TRUE(KGlobalAccelBackend(&manager)->is_active());

  // The key is pressed like KGlobalAccel, so the signal is also delivered after the component is requested again.
  EXPECT_EQ(1, PressKey(fake_kglobalaccel, manager.shortcuts().value(u"next_track"_s).action, u"next_track"_s));

}

// Regression test: when KGlobalAccel didn't have the key of the other shortcut, like a media key removed in the KDE settings, Strawberry's key of the other shortcut was removed before the shortcut changed in Strawberry was set, so it was lost when setting the shortcut failed.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, MediaKeyIsKeptWhenSettingShortcutFails) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  // The media key is removed in the KDE settings, Strawberry keeps it.
  fake_kglobalaccel.actions[u"next_track"_s].keys.clear();
  manager.ReloadSettings();
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  // The media key is moved to another shortcut, but setting it fails.
  fake_kglobalaccel.fail_set_shortcut = true;
  stop_after_action->setShortcut(media_next_key);
  manager.ReloadSettings();

  EXPECT_EQ(media_next_key, next_track_action->shortcut());
  EXPECT_EQ(media_next_key, stop_after_action->shortcut());

  // The shortcut is set the next time, then the media key is removed from the other shortcut.
  fake_kglobalaccel.fail_set_shortcut = false;
  manager.ReloadSettings();

  EXPECT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(media_next_key, stop_after_action->shortcut());
  EXPECT_TRUE(next_track_action->shortcut().isEmpty());

}

// Regression test: without setShortcutKeys(), a key sequence with more keys which was not changed in Strawberry was not registered, so the key set for the shortcut in the KDE settings was not loaded.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeySetInKDEIsLoadedForKeySequenceWithMoreKeysWithoutShortcutKeys) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  // The key sequence was registered before, with a newer KGlobalAccel.
  const QKeySequence ctrl_k_ctrl_c(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  {
    Settings s;
    s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
    s.setValue(u"show_osd"_s, ctrl_k_ctrl_c.toString());
    s.setValue(u"toggle_scrobbling"_s, ctrl_k_ctrl_c.toString());
    s.beginGroup(GlobalShortcutsSettings::kKGlobalAccelRegisteredGroup);
    s.setValue(u"show_osd"_s, ctrl_k_ctrl_c.toString());
    s.setValue(u"toggle_scrobbling"_s, ctrl_k_ctrl_c.toString());
    s.endGroup();
    s.endGroup();
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.shortcut_keys = false;
  // F7 is set for one of the shortcuts in the KDE settings, KGlobalAccel has no key for the other.
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F7));
  fake_kglobalaccel.actions[u"show_osd"_s].fresh = false;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;

  EXPECT_EQ(QKeySequence(Qt::Key_F7), manager.shortcuts().value(u"show_osd"_s).action->shortcut());
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  // The first key of the key sequence is not set.
  EXPECT_EQ(ctrl_k_ctrl_c, manager.shortcuts().value(u"toggle_scrobbling"_s).action->shortcut());
  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"toggle_scrobbling"_s).keys.isEmpty());

}

// Regression test: when the key could not be released from the other shortcuts, the shortcut set in KGlobalAccel was still taken as changed, so its key was set again the next time, also when it was changed in the KDE settings since.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutChangedInKDEIsKeptWhenKeyIsStillReleased) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.allow_duplicate_keys = true;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  // Reading the keys fails when the key is moved to another shortcut, KGlobalAccel sets it anyway.
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  // F9 is set for the shortcut in the KDE settings.
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F9));
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F9)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F9), stop_after_action->shortcut());
  // The other shortcut keeps the key, the shortcut doesn't have it anymore.
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F6), show_osd_action->shortcut());

}

// Regression test: when reading the keys timed out after the shortcuts were set, registering failed, and the actions were removed, so the keys stayed set in KGlobalAccel, but pressing them did nothing.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutsStayActiveWhenReleasingKeyTimesOutAfterRegistering) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.allow_duplicate_keys = true;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  // The key could not be released from the other shortcut, it's released the next time.
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  // Reading the keys times out the next time, after the shortcuts are set.
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  fake_kglobalaccel.shortcut_keys_times_out = true;
  manager.ReloadSettings();
  fake_kglobalaccel.shortcut_keys_times_out = false;

  EXPECT_TRUE(KGlobalAccelBackend(&manager)->is_active());
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(1, PressKey(fake_kglobalaccel, stop_after_action, u"stop_after"_s));

  // The key is released the next time.
  manager.ReloadSettings();
  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"show_osd"_s).keys.isEmpty());
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

}

// Regression test: a key which was still released from the other shortcuts was released when Strawberry's key of the shortcut was the key, a media shortcut keeps its key in Strawberry when it's changed in the KDE settings, so the key was also removed from the other shortcut when the shortcut didn't have it anymore.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyIsNotReleasedWhenShortcutChangedInKDE) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.allow_duplicate_keys = true;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  // The media key is set for another shortcut in the KDE settings, the media key is set again in Strawberry, but it could not be released from the other shortcut.
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(media_next_key);
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  manager.MarkShortcutsChanged(QStringList() << u"next_track"_s);
  manager.ReloadSettings();
  ASSERT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"next_track"_s).keys);

  // F9 is set for the shortcut in the KDE settings, Strawberry keeps the media key.
  fake_kglobalaccel.actions[u"next_track"_s].keys = Keys(QKeySequence(Qt::Key_F9));
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F9)), fake_kglobalaccel.actions.value(u"next_track"_s).keys);
  EXPECT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);

  // The media key is set for the shortcut in the KDE settings again, the key which was not released is not released from the other shortcut anymore then.
  fake_kglobalaccel.actions[u"next_track"_s].keys = Keys(media_next_key);
  manager.ReloadSettings();

  EXPECT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"next_track"_s).keys);
  EXPECT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);

}

// Regression test: KGlobalAccel returns Shift+Tab for Shift+Backtab, which was taken as another key, so the shortcut was taken as not set, and it was set again each time.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShiftBacktabReturnedAsShiftTabIsSet) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.backtab_as_shift_tab = true;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  stop_after_action->setShortcut(QKeySequence(Qt::ShiftModifier | Qt::Key_Backtab));
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::ShiftModifier | Qt::Key_Tab)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  // The shortcut is registered, so it's not set again.
  Settings s;
  s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
  s.beginGroup(GlobalShortcutsSettings::kKGlobalAccelRegisteredGroup);
  EXPECT_EQ(QKeySequence(Qt::ShiftModifier | Qt::Key_Backtab).toString(), s.value(u"stop_after"_s).toString());
  s.endGroup();
  s.endGroup();
  manager.ReloadSettings();
  EXPECT_EQ(QKeySequence(Qt::ShiftModifier | Qt::Key_Backtab), stop_after_action->shortcut());

  // The shortcut is not taken as changed in Strawberry, so a key changed in the KDE settings is loaded.
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F7));
  manager.ReloadSettings();
  EXPECT_EQ(QKeySequence(Qt::Key_F7), stop_after_action->shortcut());
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

}

// Regression test: when Strawberry's key of the other shortcut was removed after the shortcut was set, the keys of the other shortcut read before were used, also a key which was released from it for another shortcut since, so both shortcuts had it.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyReleasedForAnotherShortcutIsNotKeptForOtherShortcut) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *toggle_scrobbling_action = manager.shortcuts().value(u"toggle_scrobbling"_s).action;

  // F7 is set for the media shortcut in the KDE settings, Strawberry keeps the media key.
  fake_kglobalaccel.actions[u"next_track"_s].keys = Keys(QKeySequence(Qt::Key_F7));
  manager.ReloadSettings();
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  // The media key and F7 are moved to other shortcuts at the same time.
  stop_after_action->setShortcut(media_next_key);
  toggle_scrobbling_action->setShortcut(QKeySequence(Qt::Key_F7));
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s << u"toggle_scrobbling"_s);
  manager.ReloadSettings();

  EXPECT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F7)), fake_kglobalaccel.actions.value(u"toggle_scrobbling"_s).keys);
  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"next_track"_s).keys.isEmpty());
  EXPECT_TRUE(next_track_action->shortcut().isEmpty());

}

// Regression test: when KGlobalAccel didn't reply when setting the first shortcut, it can still have set it, but registering failed, and the actions were removed, so the key could be taken without triggering the action.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutStaysActiveWhenSettingShortcutTimesOut) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  // next_track is set before the other shortcuts.
  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.error_after_set_shortcut = u"next_track"_s;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_MediaNext)), fake_kglobalaccel.actions.value(u"next_track"_s).keys);

  EXPECT_TRUE(KGlobalAccelBackend(&manager)->is_active());
  EXPECT_EQ(1, PressKey(fake_kglobalaccel, next_track_action, u"next_track"_s));

  // The other shortcuts are set the next time.
  fake_kglobalaccel.error_after_set_shortcut.clear();
  manager.ReloadSettings();
  EXPECT_EQ(Keys(kStopAfterKey), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

}

// Regression test: a key which was still released from the other shortcuts was only released when it was Strawberry's key of the shortcut, which is only the first key, so it was not released when another key was added before it in the KDE settings, and both shortcuts kept it.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyIsReleasedWhenKeyIsAddedBeforeItInKDE) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.allow_duplicate_keys = true;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  // Reading the keys fails when the key is moved to another shortcut, KGlobalAccel sets it anyway.
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  // F9 is added before the key in the KDE settings.
  const QList<int> keys = QList<int>() << QKeySequence(Qt::Key_F9)[0].toCombined() << QKeySequence(Qt::Key_F6)[0].toCombined();
  fake_kglobalaccel.actions[u"stop_after"_s].keys = keys;
  manager.ReloadSettings();

  EXPECT_EQ(keys, fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F9), stop_after_action->shortcut());
  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"show_osd"_s).keys.isEmpty());
  EXPECT_TRUE(show_osd_action->shortcut().isEmpty());

}

// Regression test: the shortcuts changed in the settings were only taken as changed until the shortcuts were registered, also when KGlobalAccel didn't set them, so when KGlobalAccel was not used the next time, the key was not removed from the other shortcut, and both shortcuts had it.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyIsRemovedFromOtherShortcutWhenKGlobalAccelStopsBeforeShortcutIsSet) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;

  // Moving the media key to another shortcut fails.
  fake_kglobalaccel.fail_set_shortcut = true;
  stop_after_action->setShortcut(media_next_key);
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  manager.ReloadSettings();
  ASSERT_TRUE(KGlobalAccelBackend(&manager)->is_active());
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  // KGlobalAccel stops before the shortcut is set.
  ASSERT_TRUE(QDBusConnection::sessionBus().unregisterService(QLatin1String(kKGlobalAccelService)));
  manager.ReloadSettings();

  EXPECT_EQ(media_next_key, stop_after_action->shortcut());
  EXPECT_TRUE(next_track_action->shortcut().isEmpty());

}

// The shortcuts changed in the settings which KGlobalAccel didn't set are also taken as changed after a restart.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyIsRemovedFromOtherShortcutWhenKGlobalAccelIsNotUsedAfterRestart) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  const QKeySequence media_next_key(Qt::Key_MediaNext);
  {
    GlobalShortcutsManager manager;
    // Moving the media key to another shortcut fails, the shortcut is saved like by the settings.
    fake_kglobalaccel.fail_set_shortcut = true;
    manager.shortcuts().value(u"stop_after"_s).action->setShortcut(media_next_key);
    Settings s;
    s.beginGroup(GlobalShortcutsSettings::kSettingsGroup);
    s.setValue(u"stop_after"_s, media_next_key.toString());
    s.endGroup();
    manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
    manager.ReloadSettings();
    ASSERT_EQ(media_next_key, manager.shortcuts().value(u"next_track"_s).action->shortcut());
  }

  // KGlobalAccel is not running after the restart.
  ASSERT_TRUE(QDBusConnection::sessionBus().unregisterService(QLatin1String(kKGlobalAccelService)));
  GlobalShortcutsManager manager;

  EXPECT_EQ(media_next_key, manager.shortcuts().value(u"stop_after"_s).action->shortcut());
  EXPECT_TRUE(manager.shortcuts().value(u"next_track"_s).action->shortcut().isEmpty());

}

// Regression test: when Strawberry's key of the other shortcut was removed after the shortcut was set, the keys of the other shortcut read before were used, also when the other shortcut was changed in the KDE settings since, which KGlobalAccel returned when the other shortcut was set.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeysReturnedWhenOtherShortcutIsSetAreUsedForOtherShortcut) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;

  // F7 is set for the media shortcut in the KDE settings, Strawberry keeps the media key.
  fake_kglobalaccel.actions[u"next_track"_s].keys = Keys(QKeySequence(Qt::Key_F7));
  manager.ReloadSettings();
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  // The media key is moved to another shortcut, the media shortcut is changed to F8 in the KDE settings after its keys are read.
  fake_kglobalaccel.keys_changed_after_reading = u"next_track"_s;
  fake_kglobalaccel.changed_keys = Keys(QKeySequence(Qt::Key_F8));
  stop_after_action->setShortcut(media_next_key);
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  manager.ReloadSettings();
  ASSERT_TRUE(fake_kglobalaccel.keys_changed_after_reading.isEmpty());

  EXPECT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F8)), fake_kglobalaccel.actions.value(u"next_track"_s).keys);
  EXPECT_EQ(QKeySequence(Qt::Key_F8), next_track_action->shortcut());
  EXPECT_EQ(QKeySequence(Qt::Key_F8), SavedShortcut(u"next_track"_s));

}

// Regression test: when KGlobalAccel didn't reply when getting the component, the signals of the component were not connected, so the keys of the shortcuts were taken without triggering the actions until the shortcuts were registered again.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ComponentIsRequestedAgainWhenKGlobalAccelDoesNotReply) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.get_component_no_reply_calls = 1;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  ASSERT_TRUE(KGlobalAccelBackend(&manager)->is_active());

  EXPECT_EQ(1, PressKey(fake_kglobalaccel, manager.shortcuts().value(u"next_track"_s).action, u"next_track"_s));
  EXPECT_EQ(0, fake_kglobalaccel.get_component_no_reply_calls);

}

// Regression test: when setting the other shortcut failed after its keys were read, Strawberry's key of the other shortcut was changed to the keys read before, also when they were changed in the KDE settings since.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeysOfOtherShortcutAreLoadedAgainWhenSettingItFails) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;

  // F7 is set for the media shortcut in the KDE settings, Strawberry keeps the media key.
  fake_kglobalaccel.actions[u"next_track"_s].keys = Keys(QKeySequence(Qt::Key_F7));
  manager.ReloadSettings();
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  // The media key is moved to another shortcut, the media shortcut is changed to F8 in the KDE settings after its keys are read, and setting it fails.
  fake_kglobalaccel.keys_changed_after_reading = u"next_track"_s;
  fake_kglobalaccel.changed_keys = Keys(QKeySequence(Qt::Key_F8));
  fake_kglobalaccel.fail_set_shortcut_id = u"next_track"_s;
  stop_after_action->setShortcut(media_next_key);
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  manager.ReloadSettings();
  ASSERT_TRUE(fake_kglobalaccel.keys_changed_after_reading.isEmpty());

  EXPECT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  EXPECT_TRUE(next_track_action->shortcut().isEmpty());
  EXPECT_TRUE(SavedShortcut(u"next_track"_s).isEmpty());

  // The key KGlobalAccel has is loaded the next time.
  fake_kglobalaccel.fail_set_shortcut_id.clear();
  manager.ReloadSettings();
  EXPECT_EQ(QKeySequence(Qt::Key_F8), next_track_action->shortcut());

}

// Regression test: when KGlobalAccel returned another key when setting a shortcut changed in the settings, like when another shortcut still had the key, the shortcut was not saved as changed, so when KGlobalAccel was not used the next time, the key was not removed from the other shortcut.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyIsRemovedFromOtherShortcutWhenKGlobalAccelDidNotSetIt) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.shortcut_keys = false;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  show_osd_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.ReloadSettings();

  // F6 and F7 are set for the other shortcut in the KDE settings, KGlobalAccel is too old to release only F6 from it, so it doesn't set F6.
  fake_kglobalaccel.actions[u"show_osd"_s].keys = Keys(QKeySequence(Qt::Key_F6)) + Keys(QKeySequence(Qt::Key_F7));
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  manager.ReloadSettings();
  ASSERT_FALSE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.contains(QKeySequence(Qt::Key_F6)[0].toCombined()));
  ASSERT_EQ(QKeySequence(Qt::Key_F6), show_osd_action->shortcut());

  // KGlobalAccel stops before the shortcut is set.
  ASSERT_TRUE(QDBusConnection::sessionBus().unregisterService(QLatin1String(kKGlobalAccelService)));
  manager.ReloadSettings();

  EXPECT_EQ(QKeySequence(Qt::Key_F6), stop_after_action->shortcut());
  EXPECT_TRUE(show_osd_action->shortcut().isEmpty());

}

// Regression test: when the key of a shortcut set in KGlobalAccel was not released from the other shortcuts yet, the shortcut was not taken as changed when KGlobalAccel was not used the next time, so the key was not removed from the other shortcut.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyIsRemovedFromOtherShortcutWhenKGlobalAccelStopsBeforeKeyIsReleased) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;

  // The media key is removed from the media shortcut in the KDE settings, Strawberry keeps it.
  fake_kglobalaccel.actions[u"next_track"_s].keys.clear();
  manager.ReloadSettings();
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  // The media key is moved to another shortcut, reading the keys of the other shortcuts fails, KGlobalAccel sets it.
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  stop_after_action->setShortcut(media_next_key);
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  manager.ReloadSettings();
  ASSERT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  // KGlobalAccel stops before the key is released.
  ASSERT_TRUE(QDBusConnection::sessionBus().unregisterService(QLatin1String(kKGlobalAccelService)));
  manager.ReloadSettings();

  EXPECT_EQ(media_next_key, stop_after_action->shortcut());
  EXPECT_TRUE(next_track_action->shortcut().isEmpty());

}

// Moves the media key of next_track, which was removed from it in the KDE settings, to stop_after, reading the keys of the other shortcuts fails, so the key is not released from next_track yet.
void MoveMediaKeyWithPendingRelease(GlobalShortcutsManager *manager, FakeKGlobalAccel *fake_kglobalaccel) {

  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager->shortcuts().value(u"next_track"_s).action;
  QAction *stop_after_action = manager->shortcuts().value(u"stop_after"_s).action;

  fake_kglobalaccel->actions[u"next_track"_s].keys.clear();
  manager->ReloadSettings();
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  fake_kglobalaccel->fail_shortcut_keys_calls = 1;
  stop_after_action->setShortcut(media_next_key);
  manager->MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  manager->ReloadSettings();
  ASSERT_EQ(Keys(media_next_key), fake_kglobalaccel->actions.value(u"stop_after"_s).keys);
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

}

// Regression test: a shortcut whose key was not released from the other shortcuts yet was still taken as changed when it got another key from KGlobalAccel, and KGlobalAccel stopped before the other shortcuts were registered, so that key was removed from another shortcut.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyFromKDEIsNotRemovedFromOtherShortcutWhenKGlobalAccelStopsAfterKeyWasNotReleased) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *toggle_scrobbling_action = manager.shortcuts().value(u"toggle_scrobbling"_s).action;
  toggle_scrobbling_action->setShortcut(QKeySequence(Qt::Key_F9));
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F9)), fake_kglobalaccel.actions.value(u"toggle_scrobbling"_s).keys);
  MoveMediaKeyWithPendingRelease(&manager, &fake_kglobalaccel);
  if (HasFatalFailure()) return;

  // F9 is moved from another shortcut to the shortcut in the KDE settings, KGlobalAccel stops after the shortcut is registered, before the other shortcut is registered, so Strawberry's key of the other shortcut is still F9.
  fake_kglobalaccel.actions[u"toggle_scrobbling"_s].keys.clear();
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F9));
  fake_kglobalaccel.stop_after_set_shortcut = u"stop_after"_s;
  manager.ReloadSettings();
  ASSERT_FALSE(QDBusConnection::sessionBus().interface()->isServiceRegistered(QLatin1String(kKGlobalAccelService)));
  ASSERT_EQ(QKeySequence(Qt::Key_F9), stop_after_action->shortcut());

  EXPECT_EQ(QKeySequence(Qt::Key_F9), toggle_scrobbling_action->shortcut());

}

// Regression test: when KGlobalAccel stopped before it set a key which another changed shortcut had, because the key was not released from the other shortcuts yet, both changed shortcuts kept the key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, LastChangedShortcutKeepsKeyWhenKGlobalAccelStopsBeforeKeyIsReleased) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *show_osd_action = manager.shortcuts().value(u"show_osd"_s).action;
  MoveMediaKeyWithPendingRelease(&manager, &fake_kglobalaccel);
  if (HasFatalFailure()) return;

  // The key is set for another shortcut in the settings, like with KGlobalAccel, the other shortcuts keep it, KGlobalAccel stops before the shortcut is set.
  show_osd_action->setShortcut(media_next_key);
  manager.MarkShortcutsChanged(QStringList() << u"show_osd"_s);
  ASSERT_TRUE(QDBusConnection::sessionBus().unregisterService(QLatin1String(kKGlobalAccelService)));
  manager.ReloadSettings();

  EXPECT_EQ(media_next_key, show_osd_action->shortcut());
  EXPECT_TRUE(stop_after_action->shortcut().isEmpty());
  EXPECT_TRUE(next_track_action->shortcut().isEmpty());

}

// Regression test: the shortcuts whose key was not released from the other shortcuts yet were loaded in the order of their IDs, so when two of them had the key, and KGlobalAccel was not used the next time, the key was kept for the one with the last ID instead of the one changed last.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, LastChangedShortcutKeepsKeyWhenBothKeysWereNotReleased) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  QAction *mute_action = manager.shortcuts().value(u"mute"_s).action;

  // The media key is set for the media shortcut in the settings, reading the keys of the other shortcuts fails, so it's not released from them yet.
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  manager.MarkShortcutsChanged(QStringList() << u"next_track"_s);
  manager.ReloadSettings();
  ASSERT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"next_track"_s).keys);

  // The media key is removed from the media shortcut in the KDE settings, and set for another shortcut in the settings later, reading the keys fails again.
  fake_kglobalaccel.actions[u"next_track"_s].keys.clear();
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  mute_action->setShortcut(media_next_key);
  manager.MarkShortcutsChanged(QStringList() << u"mute"_s);
  manager.ReloadSettings();
  ASSERT_EQ(Keys(media_next_key), fake_kglobalaccel.actions.value(u"mute"_s).keys);
  ASSERT_EQ(media_next_key, next_track_action->shortcut());

  // KGlobalAccel stops before the keys are released.
  ASSERT_TRUE(QDBusConnection::sessionBus().unregisterService(QLatin1String(kKGlobalAccelService)));
  manager.ReloadSettings();

  EXPECT_EQ(media_next_key, mute_action->shortcut());
  EXPECT_TRUE(next_track_action->shortcut().isEmpty());

}

// Regression test: a shortcut changed later whose key was not released from the other shortcuts yet kept a key it got from KGlobalAccel since, which a shortcut changed before also had, when KGlobalAccel was not used the next time, so both shortcuts had the key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyFromKDEIsRemovedFromLaterChangedShortcutWhenKeyWasNotReleased) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *toggle_scrobbling_action = manager.shortcuts().value(u"toggle_scrobbling"_s).action;

  // F9 and then F6 are set for two shortcuts in the settings, reading the keys of the other shortcuts fails each time, so the keys are not released from them yet.
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  toggle_scrobbling_action->setShortcut(QKeySequence(Qt::Key_F9));
  manager.MarkShortcutsChanged(QStringList() << u"toggle_scrobbling"_s);
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F9)), fake_kglobalaccel.actions.value(u"toggle_scrobbling"_s).keys);
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F6));
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F6)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  // F9 is moved to the shortcut changed later in the KDE settings, KGlobalAccel stops after the shortcut is registered, before the shortcut changed before is registered.
  fake_kglobalaccel.actions[u"toggle_scrobbling"_s].keys.clear();
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F9));
  fake_kglobalaccel.stop_after_set_shortcut = u"stop_after"_s;
  manager.ReloadSettings();
  ASSERT_FALSE(QDBusConnection::sessionBus().interface()->isServiceRegistered(QLatin1String(kKGlobalAccelService)));

  EXPECT_EQ(QKeySequence(Qt::Key_F9), toggle_scrobbling_action->shortcut());
  EXPECT_TRUE(stop_after_action->shortcut().isEmpty());

}

// Regression test: a shortcut whose key was not released from the other shortcuts yet was not taken as changed when it had another key from KGlobalAccel when the shortcuts were registered, so when it got the key from KGlobalAccel again, and KGlobalAccel stopped before the key was released, both shortcuts kept the key.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, KeyIsRemovedFromOtherShortcutWhenShortcutGetsKeyFromKDEAgain) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence media_next_key(Qt::Key_MediaNext);
  QAction *next_track_action = manager.shortcuts().value(u"next_track"_s).action;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  MoveMediaKeyWithPendingRelease(&manager, &fake_kglobalaccel);
  if (HasFatalFailure()) return;

  // F9 is set for the shortcut in the KDE settings, reading the keys fails, so the key is still released the next time.
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(QKeySequence(Qt::Key_F9));
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  manager.ReloadSettings();
  ASSERT_EQ(QKeySequence(Qt::Key_F9), stop_after_action->shortcut());

  // The media key is set for the shortcut in the KDE settings again, KGlobalAccel stops after the shortcut is registered, before the key is released.
  fake_kglobalaccel.actions[u"stop_after"_s].keys = Keys(media_next_key);
  fake_kglobalaccel.stop_after_set_shortcut = u"stop_after"_s;
  manager.ReloadSettings();
  ASSERT_FALSE(QDBusConnection::sessionBus().interface()->isServiceRegistered(QLatin1String(kKGlobalAccelService)));
  ASSERT_EQ(media_next_key, stop_after_action->shortcut());

  EXPECT_TRUE(next_track_action->shortcut().isEmpty());

}

// KGlobalAccel can have two key sequences which start with the same key for a shortcut, only the key sequence set for another shortcut in Strawberry is released from it.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, OtherKeySequenceWithSameFirstKeyIsKeptForOtherShortcut) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence ctrl_k_ctrl_c(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  const QKeySequence ctrl_k_ctrl_x(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_X);
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;

  // Both key sequences are set for another shortcut in the KDE settings.
  FakeKGlobalAccel::Action &show_osd = fake_kglobalaccel.actions[u"show_osd"_s];
  show_osd.keys = Keys(ctrl_k_ctrl_c) + Keys(ctrl_k_ctrl_x);
  show_osd.key_sequences = QList<QKeySequence>() << ctrl_k_ctrl_c << ctrl_k_ctrl_x;
  show_osd.fresh = false;
  ASSERT_EQ(ctrl_k_ctrl_x, show_osd.KeySequence(1));

  stop_after_action->setShortcut(ctrl_k_ctrl_x);
  manager.ReloadSettings();

  EXPECT_EQ(Keys(ctrl_k_ctrl_c), fake_kglobalaccel.actions.value(u"show_osd"_s).keys);
  EXPECT_EQ(ctrl_k_ctrl_c, fake_kglobalaccel.actions.value(u"show_osd"_s).KeySequence(0));
  EXPECT_EQ(ctrl_k_ctrl_x, fake_kglobalaccel.actions.value(u"stop_after"_s).KeySequence(0));
  EXPECT_EQ(ctrl_k_ctrl_x, stop_after_action->shortcut());

}

// Regression test: when a key not shown for the selected shortcut was shown again because the backend was changed, None was still selected for it.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, ShortcutOptionsAreUpdatedWhenKeyIsShownAgain) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  const QKeySequence ctrl_k_ctrl_c(Qt::ControlModifier | Qt::Key_K, Qt::ControlModifier | Qt::Key_C);
  manager.shortcuts().value(u"next_track"_s).action->setShortcut(ctrl_k_ctrl_c);
  manager.ReloadSettings();
  ASSERT_EQ(ctrl_k_ctrl_c, fake_kglobalaccel.actions.value(u"next_track"_s).KeySequence(0));

  GlobalShortcutsSettingsPage page(nullptr, &manager);
  page.Load();
  page.findChild<QGroupBox*>(u"shortcut_options"_s)->setEnabled(true);

  // KGlobalAccel takes Ctrl+C as a part of the key sequence, so it's not shown for the shortcut not changed, which has another default key.
  SelectShortcut(&page, u"stop_after"_s);
  GrabKey(&page, QKeySequence(Qt::ControlModifier | Qt::Key_C));
  SelectShortcut(&page, u"next_track"_s);
  ASSERT_TRUE(ShownKey(&page, u"next_track"_s).isEmpty());
  ASSERT_TRUE(page.findChild<QRadioButton*>(u"radio_none"_s)->isChecked());

  // Without KGlobalAccel, only the first keys are the same, so the key sequence is shown again.
  page.findChild<QCheckBox*>(u"checkbox_kglobalaccel"_s)->setChecked(false);
  ASSERT_EQ(ctrl_k_ctrl_c.toString(QKeySequence::NativeText), ShownKey(&page, u"next_track"_s));

  EXPECT_TRUE(page.findChild<QRadioButton*>(u"radio_custom"_s)->isChecked());
  EXPECT_FALSE(page.findChild<QRadioButton*>(u"radio_none"_s)->isChecked());

}

// Regression test: the keys still released from the other shortcuts were released in the order of the shortcut IDs, so when KGlobalAccel set the same key for two shortcuts, the shortcut changed before could release it from the shortcut changed later.
TEST_F(GlobalShortcutsBackendKGlobalAccelTest, LastChangedShortcutKeepsKeyWhenPendingReleasesAreRetried) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  FakeKGlobalAccel fake_kglobalaccel;
  fake_kglobalaccel.allow_duplicate_keys = true;
  RegisterFakeKGlobalAccel(&fake_kglobalaccel);
  if (HasFatalFailure()) return;

  GlobalShortcutsManager manager;
  QAction *stop_after_action = manager.shortcuts().value(u"stop_after"_s).action;
  QAction *toggle_scrobbling_action = manager.shortcuts().value(u"toggle_scrobbling"_s).action;

  // F9 is set for a shortcut in the settings, and then for another shortcut with an ID sorted after it, reading the keys of the other shortcuts fails each time, so the key is not released from them yet, and KGlobalAccel sets it for both.
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  stop_after_action->setShortcut(QKeySequence(Qt::Key_F9));
  manager.MarkShortcutsChanged(QStringList() << u"stop_after"_s);
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F9)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);
  fake_kglobalaccel.fail_shortcut_keys_calls = 1;
  toggle_scrobbling_action->setShortcut(QKeySequence(Qt::Key_F9));
  manager.MarkShortcutsChanged(QStringList() << u"toggle_scrobbling"_s);
  manager.ReloadSettings();
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F9)), fake_kglobalaccel.actions.value(u"toggle_scrobbling"_s).keys);
  ASSERT_EQ(Keys(QKeySequence(Qt::Key_F9)), fake_kglobalaccel.actions.value(u"stop_after"_s).keys);

  // The keys are released the next time, the shortcut changed last keeps the key.
  manager.ReloadSettings();

  EXPECT_EQ(Keys(QKeySequence(Qt::Key_F9)), fake_kglobalaccel.actions.value(u"toggle_scrobbling"_s).keys);
  EXPECT_TRUE(fake_kglobalaccel.actions.value(u"stop_after"_s).keys.isEmpty());
  EXPECT_EQ(QKeySequence(Qt::Key_F9), toggle_scrobbling_action->shortcut());
  EXPECT_TRUE(stop_after_action->shortcut().isEmpty());

}

}  // namespace
