/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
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
#include "version.h"

#include <QtGlobal>

#ifdef Q_OS_WIN32
#  include <windows.h>
#endif  // Q_OS_WIN32

#include <glib.h>

#include <utility>
#include <memory>

#include <QObject>
#include <QApplication>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QSysInfo>
#include <QLibraryInfo>
#include <QByteArray>
#include <QByteArrayList>
#include <QEvent>
#include <QEventLoop>
#include <QTimer>
#include <QDeadlineTimer>
#include <QMetaObject>
#include <QNetworkProxy>
#include <QString>
#include <QStringList>
#include <QLocale>
#include <QThread>
#include <QStyle>
#include <QStyleHints>
#include <QMessageBox>
#ifdef HAVE_TRANSLATIONS
#  include <QTranslator>
#endif

#include "main.h"

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"

#include "core/logging.h"
#include "core/standardpaths.h"
#include "settings/settings.h"
#include "settings/settingsmigration.h"

#include "utilities/envutils.h"
#include "utilities/styleutils.h"

#include <kdsingleapplication.h>

#ifdef Q_OS_UNIX
  #include "core/unixsignalwatcher.h"
#endif

#ifdef HAVE_QTSPARKLE
#  include <qtsparkle-qt6/Updater>
#endif  // HAVE_QTSPARKLE

#ifdef Q_OS_MACOS
#  include "utilities/macosutils.h"
#  include "core/mac_startup.h"
#endif

#ifdef HAVE_MPRIS2
#  include "mpris2/mpris2.h"
#endif

#ifdef HAVE_DISCORD_RPC
#  include "discord/discordrichpresence.h"
#endif

#include "core/iconloader.h"
#include "core/commandlineoptions.h"
#include "network/networkproxyfactory.h"

#include "core/application.h"
#include "core/database.h"
#include "core/metatypes.h"
#include "core/mainwindow.h"

#ifdef Q_OS_MACOS
#  include "systemtrayicon/macsystemtrayicon.h"
#else
#  include "systemtrayicon/qtsystemtrayicon.h"
#endif

#ifdef HAVE_TRANSLATIONS
#  include "core/translations.h"
#endif

#include "constants/behavioursettings.h"
#include "constants/appearancesettings.h"

#if defined(Q_OS_MACOS)
#  include "osd/osdmac.h"
#elif defined(HAVE_DBUS)
#  include "osd/osddbus.h"
#else
#  include "osd/osdbase.h"
#endif

#include "engine/gststartup.h"

using namespace Qt::Literals::StringLiterals;
using std::as_const;
using std::make_unique;
using std::make_shared;

namespace {
// The longest time the start is held up reading messages from other instances, in milliseconds.
constexpr int kReadMessagesTimeout = 1000;
// How long the messages are waited for after the last socket activity, in milliseconds.
constexpr int kReadMessagesQuietTime = 100;

// Restarts the timer on socket activity, which is another instance connecting or sending its message.
class SocketActivityFilter : public QObject {
 public:
  explicit SocketActivityFilter(QTimer *timer) : timer_(timer) {}

  bool eventFilter(QObject *object, QEvent *event) override {

    Q_UNUSED(object)

    if (event->type() == QEvent::SockAct) {
      timer_->start();
    }

    return false;

  }

 private:
  QTimer *timer_;
};

void ReadMessagesFromOtherInstances() {

  const QDeadlineTimer deadline(kReadMessagesTimeout);

  QEventLoop loop;
  QTimer quiet_timer;
  quiet_timer.setSingleShot(true);
  quiet_timer.setInterval(kReadMessagesQuietTime);
  QObject::connect(&quiet_timer, &QTimer::timeout, &loop, &QEventLoop::quit);

  SocketActivityFilter socket_activity_filter(&quiet_timer);
  QCoreApplication::instance()->installEventFilter(&socket_activity_filter);

  QCoreApplication::processEvents(QEventLoop::AllEvents, kReadMessagesTimeout);

  // Another instance can have connected without its message having arrived yet, so after socket activity, the events are processed until there's no socket activity for a while.
  // Without socket activity, no other instance is sending a message, and the start isn't held up.
  if (quiet_timer.isActive() && !deadline.hasExpired()) {
    QTimer deadline_timer;
    deadline_timer.setSingleShot(true);
    QObject::connect(&deadline_timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    deadline_timer.start(static_cast<int>(deadline.remainingTime()));
    loop.exec();
  }

  QCoreApplication::instance()->removeEventFilter(&socket_activity_filter);

}

}  // namespace

int main(int argc, char *argv[]) {

#ifdef Q_OS_MACOS
  // Do Mac specific startup to get media keys working.
  // This must go before QApplication initialization.
  mac::MacMain();
#endif

  QCoreApplication::setApplicationName(u"Strawberry"_s);
  QCoreApplication::setOrganizationName(u"Strawberry"_s);
  QCoreApplication::setApplicationVersion(QStringLiteral(STRAWBERRY_VERSION_DISPLAY));
  QCoreApplication::setOrganizationDomain(u"strawberrymusicplayer.org"_s);

  // This makes us show up nicely in gnome-volume-control
  g_set_application_name("Strawberry");
  g_setenv("PULSE_PROP_application.icon_name", "strawberry", TRUE);
  g_setenv("PULSE_PROP_media.role", "music", TRUE);

  RegisterMetaTypes();

  // Initialize logging.  Log levels are set after the commandline options are parsed below.
  logging::Init();
  logging::InstallGLibLogHandler();

  CommandlineOptions options(argc, argv);
  QByteArrayList messages_before_main_window;
  {
    // Only a core application is created before checking for another instance, KDSingleApplication needs it for its local socket, and the QApplication would need a display server and start threads before the environment is set.
    QCoreApplication core_app(argc, argv);
    // The commandline options are parsed before the QApplication is created, so options like --help, --version and --create-fingerprint work without a display server.
    const CommandlineOptions::ParseResult parse_result = options.Parse();
    if (parse_result == CommandlineOptions::ParseResult::Exit) return 0;
    if (parse_result == CommandlineOptions::ParseResult::Error) return 1;
    logging::SetLevels(options.log_levels());

    // The environment is set while only the main thread runs, QApplication starts threads (for example the xcb event reader and D-Bus), which can read the environment while it's changed.
    // It's also set before the fingerprint is created, so GStreamer finds the plugins bundled with Strawberry.
#ifdef Q_OS_MACOS
    // Must happen after QCoreApplication::setOrganizationName(), and before the settings are read for the GStreamer environment.
    Utilities::SetEnv("XDG_CONFIG_HOME", StandardPaths::WritableLocation(StandardPaths::StandardLocation::AppConfigLocation));
#endif
    GstStartup::SetEnvironment();

    if (parse_result == CommandlineOptions::ParseResult::CreateFingerprint) {
      return GstStartup::CreateFingerprint(options.fingerprint_filename()) ? 0 : 1;
    }

    // The instance is checked after the commandline options are parsed, since options like --help and --create-fingerprint exit without starting Strawberry, and must not become the primary instance while they run.
    KDSingleApplication single_app(QCoreApplication::applicationName().toLower(), KDSingleApplication::Option::IncludeUsernameInSocketName);
    if (!single_app.isPrimaryInstance()) {
      if (options.is_empty()) {
        qLog(Info) << "Strawberry is already running - activating existing window (1)";
      }
      if (single_app.sendMessage(options.Serialize())) {
        return 0;
      }
      // KDSingleApplication also reports that this is not the primary instance when it can't listen, then there's no primary instance to send to.
      // The instance is checked again after the QApplication is created, so the error can be shown.
      qLog(Warning) << "Could not send message to primary instance (1).";
    }

    QObject::connect(&single_app, &KDSingleApplication::messageReceived, &core_app, [&messages_before_main_window](const QByteArray &message) { messages_before_main_window << message; });

    // KDSingleApplication doesn't wait for the messages to be read, so another instance started now has already exited after sending its message.
    // The messages are read before this instance stops listening, and passed on to the main window when it's created.
    ReadMessagesFromOtherInstances();
  }

  // Output the version, so when people attach log output to bug reports they don't have to tell us which version they're using.
  qLog(Info) << "Strawberry" << STRAWBERRY_VERSION_DISPLAY << "Qt" << QLibraryInfo::version().toString();
  qLog(Info) << QStringLiteral("%1 %2 - (%3 %4) [%5]").arg(QSysInfo::prettyProductName(), QSysInfo::productVersion(), QSysInfo::kernelType(), QSysInfo::kernelVersion(), QSysInfo::currentCpuArchitecture());

#ifdef Q_OS_MACOS
  Utilities::IncreaseFDLimit();
#endif

  QGuiApplication::setApplicationDisplayName(u"Strawberry Music Player"_s);
  QGuiApplication::setDesktopFileName(u"org.strawberrymusicplayer.strawberry"_s);
  QGuiApplication::setQuitOnLastWindowClosed(false);

  QApplication a(argc, argv);

#ifdef Q_OS_LINUX
  if (Utilities::IsWSL()) {
    const QString message = u"Strawberry is not supported when running under the Windows Subsystem for Linux (WSL). Please use the native Windows version instead."_s;
    qLog(Error) << message;
    QMessageBox::critical(nullptr, u"Unsupported environment"_s, message);
    return 1;
  }
#endif

  KDSingleApplication single_app(QCoreApplication::applicationName().toLower(), KDSingleApplication::Option::IncludeUsernameInSocketName);
  if (!single_app.isPrimaryInstance()) {
    if (options.is_empty()) {
      qLog(Info) << "Strawberry is already running - activating existing window (2)";
    }
    // The messages from other instances read before another instance became the primary instance are passed on to it, in the order they were received, since the instances that sent them have already exited.
    messages_before_main_window << options.Serialize();
    for (const QByteArray &message : as_const(messages_before_main_window)) {
      if (!single_app.sendMessage(message)) {
        const QString error = u"Strawberry seems to be running already, but it could not be reached. If it's not running, the single instance socket could not be created."_s;
        qLog(Error) << error;
        QMessageBox::critical(nullptr, u"Could not start Strawberry"_s, error);
        return 1;
      }
    }
    return 0;
  }

  QThread::currentThread()->setObjectName(u"Main"_s);

#if defined(USE_BUNDLE)
  qLog(Debug) << "Looking for resources in" << QCoreApplication::libraryPaths();
#endif

  QString gstreamer_error;
  if (!GstStartup::Initialize(gstreamer_error)) {
    const QString message = u"Could not initialize GStreamer: %1"_s.arg(gstreamer_error);
    qLog(Error) << message;
    QMessageBox::critical(nullptr, u"GStreamer error"_s, message);
    return 1;
  }

  // Gnome on Ubuntu has menu icons disabled by default.  I think that's a bad idea, and makes some menus in Strawberry look confusing.
  QCoreApplication::setAttribute(Qt::AA_DontShowIconsInMenus, false);

  SettingsMigration::Migrate();

  // QApplication always has a style, it creates the default style when it's first used.
  const QString default_style = QApplication::style()->objectName();
  {
    Settings s;
    s.beginGroup(AppearanceSettings::kSettingsGroup);
    const QString style_name = s.value(AppearanceSettings::kStyle).toString();
    const bool dark_mode = s.value(AppearanceSettings::kDarkMode, false).toBool();
    s.endGroup();
    if (!style_name.isEmpty() && style_name.compare("default"_L1, Qt::CaseInsensitive) != 0) {
      // When the style can't be created, the style is not changed, so the default style is kept.
      if (!QApplication::setStyle(style_name)) {
        qLog(Error) << "Could not set style" << style_name << "- using the default style" << default_style;
      }
    }
    const QString current_style = QApplication::style()->objectName();
    if (dark_mode && Utilities::StyleHasDarkModeSupport(current_style)) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
      QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Dark);
#endif
    }
    qLog(Debug) << "Style:" << current_style;
  }

  // Resources
  Q_INIT_RESOURCE(data);
  Q_INIT_RESOURCE(icons);
#if defined(HAVE_TRANSLATIONS) && !defined(INSTALL_TRANSLATIONS)
  Q_INIT_RESOURCE(translations);
#endif

  IconLoader::Init();

  if (!QGuiApplication::platformName().startsWith("wayland"_L1)) {
    QGuiApplication::setWindowIcon(IconLoader::Load(u"strawberry"_s));
  }

#ifdef HAVE_TRANSLATIONS

  QStringList languages;

  // Load language from command line options
  if (!options.language().isEmpty()) {
    languages << options.language();
  }

  // Load language from settings
  if (languages.isEmpty()) {
    Settings s;
    s.beginGroup(BehaviourSettings::kSettingsGroup);
    const QString language = s.value(BehaviourSettings::kLanguage).toString();
    s.endGroup();
    if (!language.isEmpty()) {
      languages << language;
    }
  }

  const bool language_requested = !languages.isEmpty();

  // Use system UI languages, Translations::FindLanguage() accepts both - and _ as the separator.
  if (languages.isEmpty()) {
    languages = QLocale::system().uiLanguages();
  }

  if (languages.isEmpty()) {
    languages << QLocale::system().name();
  }

  ScopedPtr<Translations> translations = make_unique<Translations>();

  // The current directory isn't searched, since all its files would be listed on every start, and translations in it would be used.
  QStringList translation_paths = QStringList() << u":/i18n"_s
                                                << QStringLiteral(TRANSLATIONS_DIR)
                                                << QCoreApplication::applicationDirPath();
  translation_paths.removeDuplicates();

  // One language is used for both Strawberry and Qt, so Qt is only translated when Strawberry is, and the whole application is in the same language.
  const QString language = Translations::FindLanguage(languages, Translations::AvailableLanguages(translation_paths));
  if (language.isEmpty()) {
    if (language_requested) {
      qLog(Warning) << "No translation for language" << languages.first();
    }
    else {
      qLog(Debug) << "No translation for the system languages" << languages;
    }
  }
  else {
    bool language_loaded = false;
    for (const QString &translation_path : as_const(translation_paths)) {
      if (translations->LoadTranslation(u"strawberry"_s, translation_path, language)) {
        language_loaded = true;
        break;
      }
    }
    if (language_loaded) {
#  if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
      QStringList qt_translation_paths = QLibraryInfo::paths(QLibraryInfo::TranslationsPath);
#  else
      QStringList qt_translation_paths = QStringList() << QLibraryInfo::path(QLibraryInfo::TranslationsPath);
#  endif
      qt_translation_paths.removeDuplicates();
      for (const QString &translation_path : as_const(qt_translation_paths)) {
        if (translations->LoadTranslation(u"qt"_s, translation_path, language)) {
          break;
        }
      }
#  ifdef HAVE_QTSPARKLE
      qtsparkle::LoadTranslations(language);
#  endif
    }
    else {
      qLog(Error) << "Could not load the translation for language" << language;
    }
  }

#endif  // HAVE_TRANSLATIONS

  Application app;

  const QString database_error = app.database()->startup_error();
  if (!database_error.isEmpty()) {
    QMessageBox::critical(nullptr, u"Strawberry Music Player"_s, database_error);
    app.database()->Close();
    return 1;
  }

  // Network proxy
  QNetworkProxyFactory::setApplicationProxyFactory(NetworkProxyFactory::Instance());

  // Create the tray icon and OSD
#ifdef Q_OS_MACOS
  SharedPtr<SystemTrayIconInterface> tray_icon = make_shared<MacSystemTrayIcon>();
#else
  SharedPtr<SystemTrayIconInterface> tray_icon = make_shared<QtSystemTrayIcon>();
#endif

#if defined(Q_OS_MACOS)
  OSDMac osd(tray_icon, &app);
#elif defined(HAVE_DBUS)
  OSDDBus osd(tray_icon, &app);
#else
  OSDBase osd(tray_icon, &app);
#endif

#ifdef HAVE_MPRIS2
  Mpris2 mpris2(app.player(), app.playlist_manager(), app.current_albumcover_loader());
#endif
#ifdef HAVE_DISCORD_RPC
  DiscordRichPresence discord_rich_presence(app.player(), app.playlist_manager());
#endif

  // Window
  MainWindow w(&app,
               tray_icon,
               &osd,
#ifdef HAVE_DISCORD_RPC
               &discord_rich_presence,
#endif
               options,
               default_style);

#ifdef Q_OS_UNIX
  UnixSignalWatcher unix_signal_watcher;
  unix_signal_watcher.WatchForSignal(SIGTERM);
  QObject::connect(&unix_signal_watcher, &UnixSignalWatcher::UnixSignal, &w, &MainWindow::Exit);
#endif

#if QT_CONFIG(sessionmanager)
  QObject::connect(&a, &QApplication::commitDataRequest, &w, &MainWindow::CommitData, Qt::DirectConnection);
#endif

#ifdef Q_OS_MACOS
  mac::EnableFullScreen(w);
#endif  // Q_OS_MACOS

#ifdef HAVE_MPRIS2
  QObject::connect(&mpris2, &Mpris2::RaiseMainWindow, &w, &MainWindow::Raise);
  QObject::connect(&mpris2, &Mpris2::ExitApplication, &w, &MainWindow::Exit);
#endif
  QObject::connect(&single_app, &KDSingleApplication::messageReceived, &w, QOverload<const QByteArray&>::of(&MainWindow::CommandlineOptionsReceived));
  for (const QByteArray &message : as_const(messages_before_main_window)) {
    QMetaObject::invokeMethod(&w, [&w, message]() { w.CommandlineOptionsReceived(message); }, Qt::QueuedConnection);
  }

  const int exit_code = QCoreApplication::exec();

#if defined(__MINGW32__) && !defined(HAVE_WINPTHREADS)
  // Workaround crash on exit with the GCC win32 threading model (not needed with winpthreads).
  TerminateProcess(GetCurrentProcess(), static_cast<UINT>(exit_code));
#endif

  return exit_code;

}
