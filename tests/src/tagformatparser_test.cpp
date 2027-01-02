/*
 * Strawberry Music Player
 * Copyright 2026, Strawberrytag contributors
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

#include "gtest_include.h"

#include <QMap>
#include <QString>

#include "tagtable/tagformatparser.h"

using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=returning-void-expression

TEST(TagFormatParserTest, Placeholders) {
  EXPECT_EQ(TagFormatParser::Placeholders(u"%track% - %Artist% - %title%"_s), QStringList({u"track"_s, u"artist"_s, u"title"_s}));
  EXPECT_TRUE(TagFormatParser::Placeholders(u"no placeholders"_s).isEmpty());
}

TEST(TagFormatParserTest, IsValidPattern) {
  const QStringList known = {u"artist"_s, u"title"_s};
  EXPECT_TRUE(TagFormatParser::IsValidPattern(u"%artist% - %title%"_s, known));
  EXPECT_TRUE(TagFormatParser::IsValidPattern(u"%dummy% %title%"_s, known));
  EXPECT_FALSE(TagFormatParser::IsValidPattern(u"%album%"_s, known));
  EXPECT_FALSE(TagFormatParser::IsValidPattern(u"plain"_s, known));
}

TEST(TagFormatParserTest, ParseFilenameSimple) {
  const auto values = TagFormatParser::ParseFilename(u"%track% - %artist% - %title%"_s, u"/music/x/03 - Daft Punk - One More Time.mp3"_s);
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(values->value(u"track"_s), u"03"_s);
  EXPECT_EQ(values->value(u"artist"_s), u"Daft Punk"_s);
  EXPECT_EQ(values->value(u"title"_s), u"One More Time"_s);
}

TEST(TagFormatParserTest, ParseFilenameKeepsDashesInLastField) {
  const auto values = TagFormatParser::ParseFilename(u"%artist% - %title%"_s, u"/a/Artist - Title - Remix.flac"_s);
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(values->value(u"artist"_s), u"Artist"_s);
  EXPECT_EQ(values->value(u"title"_s), u"Title - Remix"_s);
}

TEST(TagFormatParserTest, ParseFilenameWithDirectories) {
  const auto values = TagFormatParser::ParseFilename(u"%artist%/%album%/%track% %title%"_s, u"/music/Air/Moon Safari/01 La femme d'argent.ogg"_s);
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(values->value(u"artist"_s), u"Air"_s);
  EXPECT_EQ(values->value(u"album"_s), u"Moon Safari"_s);
  EXPECT_EQ(values->value(u"track"_s), u"01"_s);
  EXPECT_EQ(values->value(u"title"_s), u"La femme d'argent"_s);
}

TEST(TagFormatParserTest, ParseFilenameBackslashSeparator) {
  const auto values = TagFormatParser::ParseFilename(u"%album%\\%title%"_s, u"/music/Album Name/Song.mp3"_s);
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(values->value(u"album"_s), u"Album Name"_s);
  EXPECT_EQ(values->value(u"title"_s), u"Song"_s);
}

TEST(TagFormatParserTest, ParseFilenameDummy) {
  const auto values = TagFormatParser::ParseFilename(u"%dummy% - %title%"_s, u"/x/ignored - Title.mp3"_s);
  ASSERT_TRUE(values.has_value());
  EXPECT_FALSE(values->contains(u"dummy"_s));
  EXPECT_EQ(values->value(u"title"_s), u"Title"_s);
}

TEST(TagFormatParserTest, ParseFilenameNoMatch) {
  EXPECT_FALSE(TagFormatParser::ParseFilename(u"%track% - %title%"_s, u"/x/NoSeparator.mp3"_s).has_value());
  EXPECT_FALSE(TagFormatParser::ParseFilename(u"%a%/%b%/%c%"_s, u"file.mp3"_s).has_value());
  EXPECT_FALSE(TagFormatParser::ParseFilename(u"%artist%/%title%"_s, u"Song.mp3"_s).has_value());
  EXPECT_FALSE(TagFormatParser::ParseFilename(u"%artist%/%title%"_s, u"./Song.mp3"_s).has_value());
  EXPECT_FALSE(TagFormatParser::ParseFilename(u"%artist%/%title%"_s, u"/Song.mp3"_s).has_value());
}

TEST(TagFormatParserTest, ParseFilenameRelativePath) {
  const auto values = TagFormatParser::ParseFilename(u"%artist%/%title%"_s, u"Air/Song.mp3"_s);
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(values->value(u"artist"_s), u"Air"_s);
  EXPECT_EQ(values->value(u"title"_s), u"Song"_s);
}

TEST(TagFormatParserTest, ParseFilenameRegexCharsAreLiteral) {
  const auto values = TagFormatParser::ParseFilename(u"(%year%) [%album%]"_s, u"/x/(1998) [Moon.Safari].mp3"_s);
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(values->value(u"year"_s), u"1998"_s);
  EXPECT_EQ(values->value(u"album"_s), u"Moon.Safari"_s);
}

TEST(TagFormatParserTest, Format) {
  const auto value = [](const QString &field) -> std::optional<QString> {
    if (field == u"artist"_s) return u"Air"_s;
    if (field == u"title"_s) return u"Sexy Boy"_s;
    return std::nullopt;
  };
  EXPECT_EQ(TagFormatParser::Format(u"%artist% - %Title%"_s, value), u"Air - Sexy Boy"_s);
  EXPECT_EQ(TagFormatParser::Format(u"100%% %artist%"_s, value), u"100% Air"_s);
  EXPECT_EQ(TagFormatParser::Format(u"%unknown% %artist%"_s, value), u"%unknown% Air"_s);
  EXPECT_EQ(TagFormatParser::Format(u"50% off"_s, value), u"50% off"_s);
  EXPECT_EQ(TagFormatParser::Format(u"%unknown%%artist%"_s, value), u"%unknown%Air"_s);
  EXPECT_EQ(TagFormatParser::Format(u"50% off %artist%"_s, value), u"50% off Air"_s);
}

TEST(TagFormatParserTest, SanitizeFilename) {
  EXPECT_EQ(TagFormatParser::SanitizeFilename(u"AC/DC: Back?"_s), u"AC_DC_ Back_"_s);
  EXPECT_EQ(TagFormatParser::SanitizeFilename(u"Name. "_s), u"Name"_s);
}
