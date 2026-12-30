/*
 * Strawberry Music Player
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QStandardPaths>
#include <QProcess>
#include <QTimer>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QMessageBox>
#include <QWidget>

#include "filemanagerutils.h"
#include "core/logging.h"

using namespace Qt::Literals::StringLiterals;

namespace Utilities {

namespace {

// More directories than this are not opened, and more than the confirmation limit are only opened when the user confirms.
constexpr qsizetype kMaxDirectories = 50;
constexpr qsizetype kConfirmDirectories = 5;

void OpenDirectoryWithDesktopServices(const QString &path) {

  QDesktopServices::openUrl(QUrl::fromLocalFile(path));

}

#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)

constexpr int kXdgMimeTimeoutMs = 5000;

struct FileManagerCommand {
  QString program;
  QStringList params;
};

// Returns the value of the Exec key in the Desktop Entry group of the desktop file, with the escape sequences of the value replaced, or a null string if it has none.
// The desktop file is not read with QSettings, since the INI format makes a list of a value with a comma, and has other quoting and escaping.
QString DesktopFileExec(const QString &filename) {

  QFile file(filename);
  if (!file.open(QIODevice::ReadOnly)) return QString();

  bool desktop_entry_group = false;
  const QStringList lines = QString::fromUtf8(file.readAll()).split(u'\n');
  for (const QString &line : lines) {
    const QString trimmed_line = line.trimmed();
    if (trimmed_line.isEmpty() || trimmed_line.startsWith(u'#')) continue;
    if (trimmed_line.startsWith(u'[')) {
      desktop_entry_group = trimmed_line == "[Desktop Entry]"_L1;
      continue;
    }
    if (!desktop_entry_group) continue;
    const qsizetype equal_sign = trimmed_line.indexOf(u'=');
    if (equal_sign < 0 || trimmed_line.left(equal_sign).trimmed() != "Exec"_L1) continue;
    const QString value = trimmed_line.mid(equal_sign + 1).trimmed();
    QString unescaped_value;
    for (qsizetype i = 0; i < value.size(); ++i) {
      if (value[i] != u'\\' || i + 1 == value.size()) {
        unescaped_value += value[i];
        continue;
      }
      const QChar escaped_char = value[++i];
      if (escaped_char == u's') unescaped_value += u' ';
      else if (escaped_char == u'n') unescaped_value += u'\n';
      else if (escaped_char == u't') unescaped_value += u'\t';
      else if (escaped_char == u'r') unescaped_value += u'\r';
      else unescaped_value += escaped_char;
    }
    return unescaped_value;
  }

  return QString();

}

// Splits the Exec value into the program and its arguments, with the field codes such as %U removed.
// Arguments with spaces are quoted, and in them a backslash escapes the next character.
QStringList DesktopFileExecArguments(const QString &exec) {

  QStringList arguments;
  QString argument;
  bool has_argument = false;
  bool quoted = false;
  for (qsizetype i = 0; i < exec.size(); ++i) {
    const QChar c = exec[i];
    if (quoted) {
      if (c == u'"') {
        quoted = false;
      }
      else if (c == u'\\' && i + 1 < exec.size()) {
        argument += exec[++i];
      }
      else {
        argument += c;
      }
    }
    else if (c == u' ' || c == u'\t') {
      if (has_argument) {
        arguments << argument;
        argument.clear();
        has_argument = false;
      }
    }
    else if (c == u'"') {
      quoted = true;
      has_argument = true;
    }
    else if (c == u'%') {
      // The file or directory to show is added depending on the file manager, so the field codes are removed, and %% is a percent sign.
      if (i + 1 < exec.size() && exec[i + 1] == u'%') {
        argument += u'%';
        has_argument = true;
      }
      ++i;
    }
    else {
      argument += c;
      has_argument = true;
    }
  }
  if (has_argument) arguments << argument;

  return arguments;

}

// Returns the program and parameters of the file manager from its desktop file, or an empty program if it is not found.
FileManagerCommand FileManagerCommandFromDesktopFile(const QString &desktop_file) {

  if (desktop_file.isEmpty()) return FileManagerCommand();

  const QStringList data_dirs = QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation);
  for (const QString &data_dir : data_dirs) {
    const QString desktop_file_path = QStringLiteral("%1/applications/%2").arg(data_dir, desktop_file);
    if (!QFile::exists(desktop_file_path)) continue;
    const QString exec = DesktopFileExec(desktop_file_path);
    if (exec.isNull()) continue;
    QStringList params = DesktopFileExecArguments(exec);
    // An Exec with only field codes or spaces has no program.
    if (params.isEmpty()) return FileManagerCommand();
    const QString program = params.takeFirst();
    return FileManagerCommand{ program, params };
  }

  return FileManagerCommand();

}

void OpenInFileManager(const FileManagerCommand &file_manager, const QString &path, const QUrl &url) {

  if (!url.isLocalFile()) return;

  // The file manager is recognized by the file name of the program, so it is also recognized when the program is not in /usr/bin.
  const QString program_name = QFileInfo(file_manager.program).fileName();

  QStringList arguments = file_manager.params;
  if (program_name.startsWith("nautilus"_L1) ||
      program_name.startsWith("dolphin"_L1) ||
      program_name.startsWith("konqueror"_L1)) {
    arguments << u"--select"_s << url.toLocalFile();
  }
  else if (program_name.startsWith("caja"_L1)) {
    arguments << u"--no-desktop"_s << path;
  }
  else if (program_name.startsWith("pcmanfm"_L1) || program_name.startsWith("thunar"_L1) || program_name.startsWith("spacefm"_L1)) {
    arguments << path;
  }
  else {
    // Without a file manager, or with a file manager which is not known, like exo-open, open the directory with the default application for directories.
    // kfmclient also opens the directory this way, since it has no option to select a file, and exits when given an unknown option.
    OpenDirectoryWithDesktopServices(path);
    return;
  }

  if (!QProcess::startDetached(file_manager.program, arguments)) {
    qLog(Error) << "Could not start file manager" << file_manager.program;
    OpenDirectoryWithDesktopServices(path);
  }

}

// Opens the directories with the default file manager, which is queried with xdg-mime without waiting for it, since it's a shell script, which can take long, and this is called on the GUI thread.
// Without the default file manager, like when xdg-mime fails or doesn't finish in time, the directories are opened with the default application for directories.
void OpenInDefaultFileManager(const QMap<QString, QUrl> &dirs) {

  // The process is a child of the application, so it's deleted when the application exits before it finishes.
  QProcess *process = new QProcess(QCoreApplication::instance());
  process->setObjectName(u"xdg-mime"_s);
  QTimer *timer = new QTimer(process);
  timer->setSingleShot(true);
  QObject::connect(timer, &QTimer::timeout, process, [process]() {
    qLog(Error) << "Could not get the default file manager with xdg-mime, it did not finish in time";
    process->kill();
  });

  // Called once, either when the process finished, also when it was killed, or when it couldn't be started, then finished is not emitted.
  const auto open_directories = [process, timer, dirs](const FileManagerCommand &file_manager) {
    timer->stop();
    for (QMap<QString, QUrl>::const_iterator it = dirs.cbegin(); it != dirs.cend(); ++it) {
      OpenInFileManager(file_manager, it.key(), it.value());
    }
    process->deleteLater();
  };
  QObject::connect(process, &QProcess::finished, process, [process, open_directories](const int exit_code, const QProcess::ExitStatus exit_status) {
    Q_UNUSED(exit_code)
    const QString desktop_file = exit_status == QProcess::NormalExit ? QString::fromUtf8(process->readLine()).simplified() : QString();
    open_directories(FileManagerCommandFromDesktopFile(desktop_file));
  });
  QObject::connect(process, &QProcess::errorOccurred, process, [process, open_directories](const QProcess::ProcessError error) {
    if (error != QProcess::FailedToStart) return;
    qLog(Error) << "Could not get the default file manager with xdg-mime" << process->errorString();
    open_directories(FileManagerCommand());
  });

  process->startCommand(u"xdg-mime query default inode/directory"_s);
  // When it couldn't be started, it's already handled, and the process is deleted later.
  if (process->state() != QProcess::NotRunning) timer->start(kXdgMimeTimeoutMs);

}

#endif  // defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)

#ifdef Q_OS_MACOS
// Better than opening the directory, also selects the file.
// The program is started detached, so the GUI is not blocked while it runs, and the directory is opened instead if it can't be started.
void RevealFileInFinder(const QString &path, const QString &filename) {

  if (!QProcess::startDetached(u"/usr/bin/open"_s, QStringList() << u"-R"_s << filename)) {
    qLog(Error) << "Could not reveal" << filename << "in Finder";
    OpenDirectoryWithDesktopServices(path);
  }

}
#endif  // Q_OS_MACOS

#ifdef Q_OS_WIN32
// The program is started detached, so the GUI is not blocked while it runs, and the directory is opened instead if it can't be started.
// Only whether it can be started is checked, explorer.exe exits with 1 also when the file is shown.
void ShowFileInExplorer(const QString &path, const QString &filename) {

  // Explorer splits its arguments at commas, and QProcess only quotes arguments with spaces, so the path is always quoted, a path on Windows can't contain quotes.
  QProcess process;
  process.setProgram(u"explorer.exe"_s);
  process.setNativeArguments(u"/select,\""_s + QDir::toNativeSeparators(filename) + u'"');
  if (!process.startDetached()) {
    qLog(Error) << "Could not show" << filename << "in Explorer";
    OpenDirectoryWithDesktopServices(path);
  }

}
#endif  // Q_OS_WIN32

}  // namespace

// Opens the directories of the files in the file browser, the parent is the window for the dialogs asking about many directories.
void OpenInFileBrowser(const QList<QUrl> &urls, QWidget *parent) {

  QMap<QString, QUrl> dirs;

  for (const QUrl &url : urls) {
    if (!url.isLocalFile()) {
      continue;
    }
    const QString path = url.toLocalFile();
    // The directory is checked first, so only the files are checked until one in each directory exists, checking a file can be slow, like on a network filesystem, and it's done on the GUI thread.
    const QString directory = QFileInfo(path).dir().path();
    if (dirs.contains(directory)) continue;
    if (!QFile::exists(path)) continue;

    dirs.insert(directory, url);
    // With too many directories, none of them are opened, so the rest of the files are not checked.
    if (dirs.count() > kMaxDirectories) break;
  }

  if (dirs.count() > kMaxDirectories) {
    QMessageBox messagebox(QMessageBox::Critical, QObject::tr("Show in file browser"), QObject::tr("Too many songs selected."), QMessageBox::NoButton, parent);
    messagebox.exec();
    return;
  }

  if (dirs.count() > kConfirmDirectories) {
    QMessageBox messagebox(QMessageBox::Information, QObject::tr("Show in file browser"), QObject::tr("%1 songs in %2 different directories selected, are you sure you want to open them all?").arg(urls.count()).arg(dirs.count()), QMessageBox::Open|QMessageBox::Cancel, parent);
    messagebox.setTextFormat(Qt::RichText);
    int result = messagebox.exec();
    switch (result) {
      case QMessageBox::Open:
        break;
      case QMessageBox::Cancel:
      default:
        return;
    }
  }

  if (dirs.isEmpty()) return;

#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
  // The default file manager is the same for all directories, and getting it starts a process, so get it only once.
  OpenInDefaultFileManager(dirs);
#else
  QMap<QString, QUrl>::iterator i;
  for (i = dirs.begin(); i != dirs.end(); ++i) {
#  if defined(Q_OS_MACOS)
    // Revealing multiple files in the finder only opens one window, so it also makes sense to reveal at most one per directory
    RevealFileInFinder(i.key(), i.value().toLocalFile());
#  elif defined(Q_OS_WIN32)
    ShowFileInExplorer(i.key(), i.value().toLocalFile());
#  endif
  }
#endif

}

}  // namespace Utilities
