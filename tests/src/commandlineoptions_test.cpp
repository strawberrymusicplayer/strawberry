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

#include <QtGlobal>

#include "gtest_include.h"

#include <vector>

#ifndef Q_OS_WIN32
#  include <unistd.h>
#  include <getopt.h>
#endif

#include <QByteArray>
#include <QByteArrayList>
#include <QList>
#include <QString>
#include <QUrl>

#include "core/commandlineoptions.h"

using namespace Qt::Literals::StringLiterals;

// On Windows, the options are read from the command line of the process, not from argv.
#ifndef Q_OS_WIN32

namespace {

// Parses the arguments like main() does, with the program name as the first argument.
CommandlineOptions::ParseResult Parse(const QByteArrayList &arguments, CommandlineOptions::PlayerAction *player_action = nullptr, int *volume_modifier = nullptr, int *play_track_at = nullptr, QByteArray *serialized = nullptr) {

  QByteArrayList all_arguments = QByteArrayList() << QByteArrayLiteral("strawberry") << arguments;
  std::vector<char*> argv;
  argv.reserve(static_cast<size_t>(all_arguments.count()) + 1);
  for (QByteArray &argument : all_arguments) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);

  // getopt keeps its state between the calls, so it's reset for each parse.
#ifdef __GLIBC__
  optind = 0;
#else
  optreset = 1;
  optind = 1;
#endif

  CommandlineOptions options(static_cast<int>(all_arguments.count()), argv.data());
  const CommandlineOptions::ParseResult result = options.Parse();
  if (player_action) *player_action = options.player_action();
  if (volume_modifier) *volume_modifier = options.volume_modifier();
  if (play_track_at) *play_track_at = options.play_track_at();
  if (serialized) *serialized = options.Serialize();

  return result;

}

}  // namespace

// Regression test: the help exited with status 1, like the errors, and the version exited from inside the parser.
TEST(CommandlineOptionsTest, HelpAndVersionExitWithoutError) {

  EXPECT_EQ(CommandlineOptions::ParseResult::Exit, Parse(QByteArrayList() << QByteArrayLiteral("--help")));
  EXPECT_EQ(CommandlineOptions::ParseResult::Exit, Parse(QByteArrayList() << QByteArrayLiteral("-h")));
  EXPECT_EQ(CommandlineOptions::ParseResult::Exit, Parse(QByteArrayList() << QByteArrayLiteral("--version")));

}

TEST(CommandlineOptionsTest, UnknownOptionIsAnError) {

  EXPECT_EQ(CommandlineOptions::ParseResult::Error, Parse(QByteArrayList() << QByteArrayLiteral("--no-such-option")));
  // An option without its required argument is an error too.
  EXPECT_EQ(CommandlineOptions::ParseResult::Error, Parse(QByteArrayList() << QByteArrayLiteral("--volume")));

}

TEST(CommandlineOptionsTest, PlayerOptionsRun) {

  CommandlineOptions::PlayerAction player_action = CommandlineOptions::PlayerAction::None;
  EXPECT_EQ(CommandlineOptions::ParseResult::Run, Parse(QByteArrayList() << QByteArrayLiteral("--play"), &player_action));
  EXPECT_EQ(CommandlineOptions::PlayerAction::Play, player_action);
  EXPECT_EQ(CommandlineOptions::ParseResult::Run, Parse(QByteArrayList()));

}

// Regression test: resizing the window was a player action, so it replaced another player action, like playing.
TEST(CommandlineOptionsTest, ResizingTheWindowKeepsThePlayerAction) {

  const QList<QByteArrayList> all_arguments = QList<QByteArrayList>() << (QByteArrayList() << QByteArrayLiteral("--play") << QByteArrayLiteral("-w") << QByteArrayLiteral("800x600"))
                                                                      << (QByteArrayList() << QByteArrayLiteral("-w") << QByteArrayLiteral("800x600") << QByteArrayLiteral("--play"));
  for (const QByteArrayList &arguments : all_arguments) {
    QByteArray serialized;
    EXPECT_EQ(CommandlineOptions::ParseResult::Run, Parse(arguments, nullptr, nullptr, nullptr, &serialized));
    // The options are sent to the running instance like this.
    CommandlineOptions options;
    options.Load(serialized);
    EXPECT_EQ(CommandlineOptions::PlayerAction::Play, options.player_action());
    EXPECT_EQ(u"800x600"_s, options.window_size());
  }

  // The options are not empty with only the window size, otherwise the running instance would only show the window.
  QByteArray serialized;
  EXPECT_EQ(CommandlineOptions::ParseResult::Run, Parse(QByteArrayList() << QByteArrayLiteral("--resize-window") << QByteArrayLiteral("800x600"), nullptr, nullptr, nullptr, &serialized));
  CommandlineOptions options;
  options.Load(serialized);
  EXPECT_EQ(CommandlineOptions::PlayerAction::None, options.player_action());
  EXPECT_FALSE(options.is_empty());

}

// Regression test: the volume change wasn't limited, so the largest and smallest numbers overflowed when negated or added to the volume.
TEST(CommandlineOptionsTest, VolumeChangeIsLimited) {

  int volume_modifier = 0;
  EXPECT_EQ(CommandlineOptions::ParseResult::Run, Parse(QByteArrayList() << QByteArrayLiteral("--volume-increase-by") << QByteArrayLiteral("10"), nullptr, &volume_modifier));
  EXPECT_EQ(10, volume_modifier);
  EXPECT_EQ(CommandlineOptions::ParseResult::Run, Parse(QByteArrayList() << QByteArrayLiteral("--volume-decrease-by") << QByteArrayLiteral("10"), nullptr, &volume_modifier));
  EXPECT_EQ(-10, volume_modifier);
  EXPECT_EQ(CommandlineOptions::ParseResult::Run, Parse(QByteArrayList() << QByteArrayLiteral("--volume-increase-by") << QByteArrayLiteral("2147483647"), nullptr, &volume_modifier));
  EXPECT_EQ(100, volume_modifier);
  EXPECT_EQ(CommandlineOptions::ParseResult::Run, Parse(QByteArrayList() << QByteArrayLiteral("--volume-decrease-by") << QByteArrayLiteral("-2147483648"), nullptr, &volume_modifier));
  EXPECT_EQ(100, volume_modifier);

}

// Regression test: the track number counted from 0, so the first track was played with 0, but the help says "Play the <n>th track".
TEST(CommandlineOptionsTest, PlayTrackCountsFromOne) {

  int play_track_at = 0;
  EXPECT_EQ(CommandlineOptions::ParseResult::Run, Parse(QByteArrayList() << QByteArrayLiteral("--play-track") << QByteArrayLiteral("1"), nullptr, nullptr, &play_track_at));
  EXPECT_EQ(0, play_track_at);
  EXPECT_EQ(CommandlineOptions::ParseResult::Run, Parse(QByteArrayList() << QByteArrayLiteral("-k") << QByteArrayLiteral("3"), nullptr, nullptr, &play_track_at));
  EXPECT_EQ(2, play_track_at);

  // There is no track 0, and the option is ignored when it's not a number.
  for (const QByteArray &track : {QByteArrayLiteral("0"), QByteArrayLiteral("-1"), QByteArrayLiteral("first")}) {
    EXPECT_EQ(CommandlineOptions::ParseResult::Run, Parse(QByteArrayList() << QByteArrayLiteral("--play-track") << track, nullptr, nullptr, &play_track_at)) << track.constData();
    EXPECT_EQ(-1, play_track_at) << track.constData();
  }

}

// Regression test: the arguments from main() were changed while parsing, so QApplication, which is given them later, didn't get the -session option.
TEST(CommandlineOptionsTest, ArgumentsFromMainAreNotChanged) {

  QByteArrayList arguments = QByteArrayList() << QByteArrayLiteral("strawberry") << QByteArrayLiteral("/music/song.flac") << QByteArrayLiteral("-session") << QByteArrayLiteral("1234") << QByteArrayLiteral("--play");
  std::vector<char*> argv;
  for (QByteArray &argument : arguments) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);
  const std::vector<char*> argv_before = argv;

#ifdef __GLIBC__
  optind = 0;
#else
  optreset = 1;
  optind = 1;
#endif

  CommandlineOptions options(static_cast<int>(arguments.count()), argv.data());
  EXPECT_EQ(CommandlineOptions::ParseResult::Run, options.Parse());
  EXPECT_EQ(argv_before, argv);
  EXPECT_EQ(CommandlineOptions::PlayerAction::Play, options.player_action());
  ASSERT_EQ(1, options.urls().count());
  EXPECT_EQ(u"/music/song.flac"_s, options.urls().first().toLocalFile());

}

// Regression test: the -session option without its value as the last argument also removed the argument before it.
TEST(CommandlineOptionsTest, SessionOptionWithoutValue) {

  CommandlineOptions::PlayerAction player_action = CommandlineOptions::PlayerAction::None;
  EXPECT_EQ(CommandlineOptions::ParseResult::Run, Parse(QByteArrayList() << QByteArrayLiteral("--play") << QByteArrayLiteral("-session"), &player_action));
  EXPECT_EQ(CommandlineOptions::PlayerAction::Play, player_action);

}

// Regression test: the fingerprint was created while parsing, before the environment for GStreamer was set, so the plugins bundled with Strawberry were not found.
TEST(CommandlineOptionsTest, CreateFingerprintReturnsTheFilename) {

  QByteArrayList arguments = QByteArrayList() << QByteArrayLiteral("strawberry") << QByteArrayLiteral("--create-fingerprint") << QByteArrayLiteral("/music/song.flac") << QByteArrayLiteral("--play");
  std::vector<char*> argv;
  for (QByteArray &argument : arguments) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);

#ifdef __GLIBC__
  optind = 0;
#else
  optreset = 1;
  optind = 1;
#endif

  CommandlineOptions options(static_cast<int>(arguments.count()), argv.data());
  EXPECT_EQ(CommandlineOptions::ParseResult::CreateFingerprint, options.Parse());
  EXPECT_EQ(u"/music/song.flac"_s, options.fingerprint_filename());
  EXPECT_EQ(CommandlineOptions::PlayerAction::None, options.player_action());

}

#endif  // Q_OS_WIN32
