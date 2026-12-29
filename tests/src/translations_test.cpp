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

#include <QString>
#include <QStringList>
#include <QFile>
#include <QTemporaryDir>

#include "core/translations.h"

using namespace Qt::Literals::StringLiterals;

namespace {

const QStringList kAvailableLanguages = QStringList() << u"de_DE"_s << u"el_CY"_s << u"el_GR"_s << u"en_US"_s << u"es_AR"_s << u"es_ES"_s << u"es_MX"_s << u"fr_BE"_s << u"fr_FR"_s << u"pt_BR"_s << u"zh_CN"_s << u"zh_TW"_s;

QString FindLanguage(const QStringList &languages) {

  return Translations::FindLanguage(languages, kAvailableLanguages);

}

}  // namespace

TEST(TranslationsTest, FindLanguageUsesTheExactLanguage) {

  EXPECT_EQ(u"fr_BE"_s, FindLanguage(QStringList() << u"fr_BE"_s));
  EXPECT_EQ(u"es_MX"_s, FindLanguage(QStringList() << u"es-MX"_s));
  EXPECT_EQ(u"el_CY"_s, FindLanguage(QStringList() << u"el_cy"_s));

}

// Regression test: the translations all have a region, so a language in another region, or without a region, found no translation.
TEST(TranslationsTest, FindLanguageUsesTheSameLanguageInAnotherRegion) {

  EXPECT_EQ(u"de_DE"_s, FindLanguage(QStringList() << u"de_AT"_s));
  EXPECT_EQ(u"de_DE"_s, FindLanguage(QStringList() << u"de"_s));
  EXPECT_EQ(u"en_US"_s, FindLanguage(QStringList() << u"en_GB"_s));
  EXPECT_EQ(u"pt_BR"_s, FindLanguage(QStringList() << u"pt_PT"_s));

}

TEST(TranslationsTest, FindLanguagePrefersTheMainRegionOfTheLanguage) {

  EXPECT_EQ(u"fr_FR"_s, FindLanguage(QStringList() << u"fr_CA"_s));
  EXPECT_EQ(u"es_ES"_s, FindLanguage(QStringList() << u"es_CO"_s));
  EXPECT_EQ(u"el_GR"_s, FindLanguage(QStringList() << u"el"_s));

}

TEST(TranslationsTest, FindLanguageMatchesTheChineseScripts) {

  EXPECT_EQ(u"zh_CN"_s, FindLanguage(QStringList() << u"zh_Hans_CN"_s));
  EXPECT_EQ(u"zh_TW"_s, FindLanguage(QStringList() << u"zh_Hant_TW"_s));
  EXPECT_EQ(u"zh_TW"_s, FindLanguage(QStringList() << u"zh_HK"_s));
  EXPECT_EQ(u"zh_CN"_s, FindLanguage(QStringList() << u"zh_SG"_s));

}

TEST(TranslationsTest, FindLanguageUsesTheFirstLanguageWithATranslation) {

  EXPECT_EQ(u"en_US"_s, FindLanguage(QStringList() << u"da_DK"_s << u"da"_s << u"en_GB"_s << u"de_DE"_s));
  EXPECT_EQ(QString(), FindLanguage(QStringList() << u"da_DK"_s << u"nn"_s));
  EXPECT_EQ(QString(), FindLanguage(QStringList() << u"C"_s << QString()));
  EXPECT_EQ(QString(), FindLanguage(QStringList()));

}

TEST(TranslationsTest, AvailableLanguagesListsTheStrawberryTranslations) {

  QTemporaryDir dir1;
  QTemporaryDir dir2;
  ASSERT_TRUE(dir1.isValid());
  ASSERT_TRUE(dir2.isValid());
  const QStringList filenames1 = QStringList() << u"strawberry_fr_FR.qm"_s << u"strawberry_de_DE.qm"_s << u"qt_de.qm"_s << u"strawberry_de_DE.ts"_s;
  for (const QString &filename : filenames1) {
    QFile file(dir1.filePath(filename));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }
  {
    QFile file(dir2.filePath(u"strawberry_de_DE.qm"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  EXPECT_EQ(QStringList() << u"de_DE"_s << u"fr_FR"_s, Translations::AvailableLanguages(QStringList() << dir1.path() << dir2.path() << dir1.filePath(u"missing"_s)));

}
