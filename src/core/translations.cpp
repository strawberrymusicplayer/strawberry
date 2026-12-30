/*
 * Strawberry Music Player
 * Copyright 2019-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <utility>

#include <QCoreApplication>
#include <QTranslator>
#include <QString>
#include <QStringList>
#include <QDir>
#include <QLocale>

#include "translations.h"
#include "core/logging.h"

using namespace Qt::Literals::StringLiterals;

Translations::Translations() = default;

Translations::~Translations() {

  for (QTranslator *t : std::as_const(translations_)) {
    QCoreApplication::removeTranslator(t);
    delete t;
  }

}

bool Translations::LoadTranslation(const QString &prefix, const QString &path, const QString &language) {

  const QString basefilename = prefix + u'_' + language;
  QTranslator *t = new QTranslator;
  if (!t->load(basefilename, path)) {
    delete t;
    return false;
  }

  qLog(Debug) << "Translations loaded from" << basefilename;
  QCoreApplication::installTranslator(t);
  translations_ << t;

  return true;

}

// Returns the languages of the Strawberry translations in the paths, like de_DE for strawberry_de_DE.qm.
QStringList Translations::AvailableLanguages(const QStringList &paths) {

  static const QString kPrefix = u"strawberry_"_s;
  static const QString kSuffix = u".qm"_s;

  QStringList languages;
  for (const QString &path : paths) {
    const QStringList filenames = QDir(path).entryList(QStringList() << kPrefix + u'*' + kSuffix, QDir::Files);
    for (const QString &filename : filenames) {
      languages << filename.mid(kPrefix.length(), filename.length() - kPrefix.length() - kSuffix.length());
    }
  }
  languages.removeDuplicates();
  languages.sort();

  return languages;

}

// Returns the available language for the first of the languages that has one, or an empty string.
// The translations have a region, so a language in another region, or without a region, uses the same language in another region, like de_DE for de_AT.
QString Translations::FindLanguage(const QStringList &languages, const QStringList &available_languages) {

  for (const QString &language : languages) {

    const QString code = QString(language).replace(u'-', u'_');
    if (code.isEmpty()) continue;

    for (const QString &available_language : available_languages) {
      if (available_language.compare(code, Qt::CaseInsensitive) == 0) return available_language;
    }

    // QLocale fills in the likely script and territory, so the scripts of Chinese are matched, and a language without a region gets its main region.
    const QLocale locale(code);
    if (locale.language() == QLocale::C || locale.language() == QLocale::AnyLanguage) continue;

    // Of the other regions, the main region of the language is preferred, like fr_FR for fr_CA.
    const QLocale::Territory main_territory = QLocale(locale.language(), locale.script(), QLocale::AnyTerritory).territory();
    QString main_territory_language;
    QString other_territory_language;
    for (const QString &available_language : available_languages) {
      const QLocale available_locale(available_language);
      if (available_locale.language() != locale.language() || available_locale.script() != locale.script()) continue;
      if (available_locale.territory() == locale.territory()) return available_language;
      if (available_locale.territory() == main_territory) {
        main_territory_language = available_language;
      }
      else if (other_territory_language.isEmpty()) {
        other_territory_language = available_language;
      }
    }
    if (!main_territory_language.isEmpty()) return main_territory_language;
    if (!other_territory_language.isEmpty()) return other_territory_language;

  }

  return QString();

}
