/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2012, David Sansome <me@davidsansome.com>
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

#include "config.h"
#include "version.h"

#include <iostream>

#include <QtGlobal>

#include <gst/gst.h>

#ifdef Q_OS_WIN32
#  include <windows.h>
#endif

#include <QObject>
#include <QIODevice>
#include <QDataStream>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QByteArray>
#include <QString>
#include <QUrl>

#include "commandlineoptions.h"
#include "core/logging.h"

#ifdef HAVE_CHROMAPRINT
#  include "engine/chromaprinter.h"
#endif

#ifdef HAVE_GETOPT_WIN
#  define GETOPT_WIN_NO_COMPAT_MACROS
#  include <getopt_win.h>
#else
#  include <getopt.h>
#endif

using namespace Qt::Literals::StringLiterals;

namespace {

// The arguments are wide character strings on Windows.
// The option structs are qualified with :: instead of struct, MSVC 14.44 declares a new struct in this namespace for "struct option_w" instead of using the global one.
#if defined(Q_OS_WIN32) && defined(HAVE_GETOPT_WIN)
using GetOptOption = ::getopt_win_option_w;
int GetOptLong(const int argc, wchar_t **argv, const wchar_t *optstring, const GetOptOption *long_options) { return getopt_win_long_w(argc, argv, optstring, long_options, nullptr); }
const wchar_t *GetOptArgument() { return getopt_win_optarg_w; }
int GetOptIndex() { return getopt_win_optind; }
#elif defined(Q_OS_WIN32)
using GetOptOption = ::option_w;
int GetOptLong(const int argc, wchar_t **argv, const wchar_t *optstring, const GetOptOption *long_options) { return getopt_long_w(argc, argv, optstring, long_options, nullptr); }
const wchar_t *GetOptArgument() { return optarg_w; }
int GetOptIndex() { return optind; }
#else
using GetOptOption = ::option;
int GetOptLong(const int argc, char **argv, const char *optstring, const GetOptOption *long_options) { return getopt_long(argc, argv, optstring, long_options, nullptr); }
const char *GetOptArgument() { return optarg; }
int GetOptIndex() { return optind; }
#endif

constexpr char kHelpText[] =
    "%1: strawberry [%2] [%3]\n"
    "\n"
    "%4:\n"
    "  -p, --play                 %5\n"
    "  -t, --play-pause           %6\n"
    "  -u, --pause                %7\n"
    "  -s, --stop                 %8\n"
    "  -q, --stop-after-current   %9\n"
    "  -r, --previous             %10\n"
    "  -f, --next                 %11\n"
    "  -v, --volume <value>       %12\n"
    "  --volume-up                %13\n"
    "  --volume-down              %14\n"
    "  --volume-increase-by       %15\n"
    "  --volume-decrease-by       %16\n"
    "  --seek-to <seconds>        %17\n"
    "  --seek-by <seconds>        %18\n"
    "  --restart-or-previous      %19\n"
    "\n"
    "%20:\n"
    "  -c, --create <name>        %21\n"
    "  -a, --append               %22\n"
    "  -l, --load                 %23\n"
    "  -k, --play-track <n>       %24\n"
    "  -i, --play-playlist <name> %25\n"
    "\n"
    "%26:\n"
    "  -o, --show-osd             %27\n"
    "  -y, --toggle-pretty-osd    %28\n"
    "  -g, --language <lang>      %29\n"
    "  -w, --resize-window <WxH>  %30\n"
    "      --quiet                %31\n"
    "      --verbose              %32\n"
    "      --log-levels <levels>  %33\n"
    "      --version              %34\n"
    "      --create-fingerprint <filename>  %35\n";

constexpr char kVersionText[] = "Strawberry %1";

}  // namespace

CommandlineOptions::CommandlineOptions(int argc, char **argv)
    : argc_(argc),
#ifdef Q_OS_WIN32
      argv_(nullptr),
#else
      argv_(argv),
#endif
      url_list_action_(UrlListAction::None),
      player_action_(PlayerAction::None),
      set_volume_(-1),
      volume_modifier_(0),
      seek_to_(-1),
      seek_by_(0),
      play_track_at_(-1),
      show_osd_(false),
      toggle_pretty_osd_(false),
      log_levels_(QLatin1String(logging::kDefaultLogLevels)) {

#ifdef Q_OS_WIN32
  // The arguments are read with the wide character API, so they are not converted to the ANSI code page.
  // The count is taken from the same call, the count from main() is for the arguments split by the C runtime, which can differ, for example when it expands wildcards.
  // Options which are received from another instance are not parsed, so the command line is only read when the arguments are given.
  argc_ = 0;
  if (argv) {
    int wide_argc = 0;
    argv_ = CommandLineToArgvW(GetCommandLineW(), &wide_argc);
    if (argv_) {
      argc_ = wide_argc;
    }
    else {
      qLog(Error) << "Failed to read the command line arguments";
    }
  }
#endif

#ifdef Q_OS_MACOS
  // Remove -psn_xxx option that Mac passes when opened from Finder.
  RemoveArg(u"-psn"_s, 1);
#endif

  // Remove the -session option that KDE passes
  RemoveArg(u"-session"_s, 2);

}

void CommandlineOptions::RemoveArg(const QString &starts_with, int count) {

  for (int i = 0; i < argc_; ++i) {
    const QString opt = OptArgToString(argv_[i]);
    if (opt.startsWith(starts_with)) {
      for (int j = i; j < argc_ - count + 1; ++j) {
        argv_[j] = argv_[j + count];
      }
      argc_ -= count;
      break;
    }
  }

}

CommandlineOptions::ParseResult CommandlineOptions::Parse() {

#ifdef Q_OS_WIN32
#  define OPTSTR(s) L##s
#else
#  define OPTSTR(s) s
#endif

  static constexpr GetOptOption kOptions[] = {
      { OPTSTR("help"), no_argument, nullptr, 'h' },
      { OPTSTR("play"), no_argument, nullptr, 'p' },
      { OPTSTR("play-pause"), no_argument, nullptr, 't' },
      { OPTSTR("pause"), no_argument, nullptr, 'u' },
      { OPTSTR("stop"), no_argument, nullptr, 's' },
      { OPTSTR("stop-after-current"), no_argument, nullptr, 'q' },
      { OPTSTR("previous"), no_argument, nullptr, 'r' },
      { OPTSTR("next"), no_argument, nullptr, 'f' },
      { OPTSTR("volume"), required_argument, nullptr, 'v' },
      { OPTSTR("volume-up"), no_argument, nullptr, LongOptions::VolumeUp },
      { OPTSTR("volume-down"), no_argument, nullptr, LongOptions::VolumeDown },
      { OPTSTR("volume-increase-by"), required_argument, nullptr, LongOptions::VolumeIncreaseBy },
      { OPTSTR("volume-decrease-by"), required_argument, nullptr, LongOptions::VolumeDecreaseBy },
      { OPTSTR("seek-to"), required_argument, nullptr, LongOptions::SeekTo },
      { OPTSTR("seek-by"), required_argument, nullptr, LongOptions::SeekBy },
      { OPTSTR("restart-or-previous"), no_argument, nullptr, LongOptions::RestartOrPrevious },
      { OPTSTR("create"), required_argument, nullptr, 'c' },
      { OPTSTR("append"), no_argument, nullptr, 'a' },
      { OPTSTR("load"), no_argument, nullptr, 'l' },
      { OPTSTR("play-track"), required_argument, nullptr, 'k' },
      { OPTSTR("play-playlist"), required_argument, nullptr, 'i' },
      { OPTSTR("show-osd"), no_argument, nullptr, 'o' },
      { OPTSTR("toggle-pretty-osd"), no_argument, nullptr, 'y' },
      { OPTSTR("language"), required_argument, nullptr, 'g' },
      { OPTSTR("resize-window"), required_argument, nullptr, 'w' },
      { OPTSTR("quiet"), no_argument, nullptr, LongOptions::Quiet },
      { OPTSTR("verbose"), no_argument, nullptr, LongOptions::Verbose },
      { OPTSTR("log-levels"), required_argument, nullptr, LongOptions::LogLevels },
      { OPTSTR("version"), no_argument, nullptr, LongOptions::Version },
      { OPTSTR("create-fingerprint"), required_argument, nullptr, LongOptions::CreateFingerPrint },
      { nullptr, 0, nullptr, 0 }
  };

  // Parse the arguments
  bool ok = false;
  Q_FOREVER {
    const int c = GetOptLong(argc_, argv_, OPTSTR("hptusqrfv:c:alk:i:oyg:w:"), kOptions);
    const auto *option_argument = GetOptArgument();

#undef OPTSTR

    // End of the options
    if (c == -1) break;

    switch (c) {
      case 'h':{
        QString translated_help_text = QString::fromUtf8(kHelpText)
                .arg(QObject::tr("Usage"),
                     QObject::tr("options"),
                     QObject::tr("URL(s)"),
                     QObject::tr("Player options"),
                     QObject::tr("Start the playlist currently playing"),
                     QObject::tr("Play if stopped, pause if playing"),
                     QObject::tr("Pause playback"),
                     QObject::tr("Stop playback"),
                     QObject::tr("Stop playback after current track"),
                     QObject::tr("Skip backwards in playlist"),
                     QObject::tr("Skip forwards in playlist"),
                     QObject::tr("Set the volume to <value> percent"),
                     QObject::tr("Increase the volume by 4 percent"),
                     QObject::tr("Decrease the volume by 4 percent"),
                     QObject::tr("Increase the volume by <value> percent"),
                     QObject::tr("Decrease the volume by <value> percent"),
                     QObject::tr("Seek the currently playing track to an absolute position"),
                     QObject::tr("Seek the currently playing track by a relative amount"),
                     QObject::tr("Restart the track, or play the previous track if within 8 seconds of start."),
                     QObject::tr("Playlist options"),
                     QObject::tr("Create a new playlist with files"),
                     QObject::tr("Append files/URLs to the playlist"),
                     QObject::tr("Loads files/URLs, replacing current playlist"),
                     QObject::tr("Play the <n>th track in the playlist"),
                     QObject::tr("Play given playlist"),
                     QObject::tr("Other options"),
                     QObject::tr("Display the on-screen-display"),
                     QObject::tr("Toggle visibility for the pretty on-screen-display"),
                     QObject::tr("Change the language"),
                     QObject::tr("Resize the window"),
                     QObject::tr("Equivalent to --log-levels *:1"),
                     QObject::tr("Equivalent to --log-levels *:3"),
                     QObject::tr("Comma separated list of class:level, level is 0-3"),
                     QObject::tr("Print out version information"),
                     QObject::tr("Create fingerprint")
                     );

        std::cout << translated_help_text.toLocal8Bit().constData();
        return ParseResult::Exit;
      }

      case 'p':
        player_action_ = PlayerAction::Play;
        break;
      case 't':
        player_action_ = PlayerAction::PlayPause;
        break;
      case 'u':
        player_action_ = PlayerAction::Pause;
        break;
      case 's':
        player_action_ = PlayerAction::Stop;
        break;
      case 'q':
        player_action_ = PlayerAction::StopAfterCurrent;
        break;
      case 'r':
        player_action_ = PlayerAction::Previous;
        break;
      case 'f':
        player_action_ = PlayerAction::Next;
        break;
      case 'i':
        player_action_ = PlayerAction::PlayPlaylist;
        playlist_name_ = OptArgToString(option_argument);
        break;
      case 'c':
        url_list_action_ = UrlListAction::CreateNew;
        playlist_name_ = OptArgToString(option_argument);
        break;
      case 'a':
        url_list_action_ = UrlListAction::Append;
        break;
      case 'l':
        url_list_action_ = UrlListAction::Load;
        break;
      case 'o':
        show_osd_ = true;
        break;
      case 'y':
        toggle_pretty_osd_ = true;
        break;
      case 'g':
        language_ = OptArgToString(option_argument);
        break;
      case LongOptions::VolumeUp:
        volume_modifier_ = +4;
        break;
      case LongOptions::VolumeDown:
        volume_modifier_ = -4;
        break;
      case LongOptions::Quiet:
        log_levels_ = u"1"_s;
        break;
      case LongOptions::Verbose:
        log_levels_ = u"3"_s;
        break;
      case LongOptions::LogLevels:
        log_levels_ = OptArgToString(option_argument);
        break;
      case LongOptions::Version:{
        QString version_text = QString::fromUtf8(kVersionText).arg(QLatin1String(STRAWBERRY_VERSION_DISPLAY));
        std::cout << version_text.toLocal8Bit().constData() << std::endl;
        return ParseResult::Exit;
      }
      case 'v':
        set_volume_ = OptArgToString(option_argument).toInt(&ok);
        if (!ok) set_volume_ = -1;
        break;

      case LongOptions::VolumeIncreaseBy:
        volume_modifier_ = OptArgToString(option_argument).toInt(&ok);
        if (!ok) volume_modifier_ = 0;
        break;

      case LongOptions::VolumeDecreaseBy:
        volume_modifier_ = -OptArgToString(option_argument).toInt(&ok);
        if (!ok) volume_modifier_ = 0;
        break;

      case LongOptions::SeekTo:
        seek_to_ = OptArgToString(option_argument).toInt(&ok);
        if (!ok) seek_to_ = -1;
        break;

      case LongOptions::SeekBy:
        seek_by_ = OptArgToString(option_argument).toInt(&ok);
        if (!ok) seek_by_ = 0;
        break;

      case LongOptions::RestartOrPrevious:
        player_action_ = PlayerAction::RestartOrPrevious;
        break;

      case 'k':
        play_track_at_ = OptArgToString(option_argument).toInt(&ok);
        if (!ok) play_track_at_ = -1;
        break;

      case 'w':
        window_size_ = OptArgToString(option_argument);
        player_action_ = PlayerAction::ResizeWindow;
        break;

      case LongOptions::CreateFingerPrint:{
        QString fingerprint;
#ifdef HAVE_CHROMAPRINT
        gst_init(nullptr, nullptr);
        Chromaprinter chromaprinter(OptArgToString(option_argument));
        fingerprint = chromaprinter.CreateFingerprint();
#endif
        if (fingerprint.isEmpty()) return ParseResult::Error;
        std::cout << fingerprint.toLocal8Bit().toStdString() << std::endl;
        return ParseResult::Exit;
      }

      case '?':
      default:
        return ParseResult::Error;
    }
  }

  // Get any filenames or URLs following the arguments
  for (int i = GetOptIndex(); i < argc_; ++i) {
    const QString value = DecodeName(argv_[i]);
    QFileInfo fileinfo(value);
    if (fileinfo.exists()) {
      urls_ << QUrl::fromLocalFile(fileinfo.absoluteFilePath());
    }
    else {
      urls_ << QUrl::fromUserInput(value);
    }
  }

  return ParseResult::Run;

}

bool CommandlineOptions::is_empty() const {
  return player_action_ == PlayerAction::None &&
         set_volume_ == -1 &&
         volume_modifier_ == 0 &&
         seek_to_ == -1 &&
         seek_by_ == 0 &&
         play_track_at_ == -1 &&
         !show_osd_ &&
         !toggle_pretty_osd_ &&
         urls_.isEmpty();
}

bool CommandlineOptions::contains_play_options() const {
  return player_action_ != PlayerAction::None || play_track_at_ != -1 || !urls_.isEmpty();
}

QByteArray CommandlineOptions::Serialize() const {

  QBuffer buf;
  if (buf.open(QIODevice::WriteOnly)) {
    QDataStream s(&buf);
    s << *this;
    buf.close();
  }

  return buf.data().toBase64();

}

void CommandlineOptions::Load(const QByteArray &serialized) {

  QByteArray copy = QByteArray::fromBase64(serialized);
  QBuffer buf(&copy);
  if (buf.open(QIODevice::ReadOnly)) {
    QDataStream s(&buf);
    s >> *this;
  }

}

#ifdef Q_OS_WIN32
QString CommandlineOptions::OptArgToString(const wchar_t *opt) {

  return QString::fromWCharArray(opt);

}

QString CommandlineOptions::DecodeName(wchar_t *opt) {

  return QString::fromWCharArray(opt);
}
#else
QString CommandlineOptions::OptArgToString(const char *opt) {

  return QString::fromUtf8(opt);
}

QString CommandlineOptions::DecodeName(char *opt) {

  return QFile::decodeName(opt);

}
#endif

QDataStream &operator<<(QDataStream &s, const CommandlineOptions &a) {

  s << static_cast<quint32>(a.player_action_)
    << static_cast<quint32>(a.url_list_action_)
    << a.set_volume_
    << a.volume_modifier_
    << a.seek_to_
    << a.seek_by_
    << a.play_track_at_
    << a.show_osd_
    << a.urls_
    << a.log_levels_
    << a.toggle_pretty_osd_
    << a.playlist_name_
    << a.window_size_;

  return s;

}

QDataStream &operator>>(QDataStream &s, CommandlineOptions &a) {

  quint32 player_action = 0;
  quint32 url_list_action = 0;

  s >> player_action
    >> url_list_action
    >> a.set_volume_
    >> a.volume_modifier_
    >> a.seek_to_
    >> a.seek_by_
    >> a.play_track_at_
    >> a.show_osd_
    >> a.urls_
    >> a.log_levels_
    >> a.toggle_pretty_osd_
    >> a.playlist_name_
    >> a.window_size_;

  a.player_action_ = static_cast<CommandlineOptions::PlayerAction>(player_action);
  a.url_list_action_ = static_cast<CommandlineOptions::UrlListAction>(url_list_action);

  return s;

}
