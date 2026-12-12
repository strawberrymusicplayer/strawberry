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

#include "core/commandlineoptions.h"

// On Windows, the options are read from the command line of the process, not from argv.
#ifndef Q_OS_WIN32

namespace {

// Parses the arguments like main() does, with the program name as the first argument.
CommandlineOptions::ParseResult Parse(const QByteArrayList &arguments, CommandlineOptions::PlayerAction *player_action = nullptr) {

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

#endif  // Q_OS_WIN32
