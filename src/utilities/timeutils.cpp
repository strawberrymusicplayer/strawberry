/*
 * Strawberry Music Player
 * Copyright 2010, David Sansome <me@davidsansome.com>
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

#include <algorithm>
#include <limits>

#include <QtGlobal>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QRegularExpression>
#include <QDate>
#include <QSize>
#include <QLocale>

#include "constants/timeconstants.h"
#include "timeutils.h"

namespace Utilities {

using namespace Qt::Literals::StringLiterals;

QString PrettyTime(const qint64 seconds) {

  // last.fm sometimes gets the track length wrong, so you end up with negative times.
  // The absolute value is computed unsigned, since qAbs() of the lowest value overflows.
  const quint64 absolute_seconds = seconds < 0 ? 0 - static_cast<quint64>(seconds) : static_cast<quint64>(seconds);

  const quint64 hours = absolute_seconds / (60 * 60);
  const quint64 minutes = (absolute_seconds / 60) % 60;
  const quint64 remaining_seconds = absolute_seconds % 60;

  QString ret;
  if (hours > 0) ret = QString::asprintf("%llu:%02llu:%02llu", hours, minutes, remaining_seconds);
  else ret = QString::asprintf("%llu:%02llu", minutes, remaining_seconds);

  return ret;

}

QString PrettyTimeDelta(const int seconds) {
  return (seconds >= 0 ? QLatin1Char('+') : QLatin1Char('-')) + PrettyTime(seconds);
}

QString PrettyTimeNanosec(const qint64 nanoseconds) {
  return PrettyTime(nanoseconds / kNsecPerSec);
}

QString WordyTime(const quint64 seconds) {

  constexpr quint64 secs_per_day = static_cast<quint64>(kSecsPerDay);
  const quint64 days = seconds / secs_per_day;

  QStringList parts;

  // The plural form is chosen by the translation, since languages have other plural rules, like Russian with one form for 2 to 4 and another for 5 and more.
  if (days > 0) parts << QObject::tr("%n day(s)", nullptr, static_cast<int>(std::min(days, static_cast<quint64>(std::numeric_limits<int>::max()))));
  parts << PrettyTime(static_cast<qint64>(seconds - days * secs_per_day));

  return parts.join(u' ');

}

QString WordyTimeNanosec(const quint64 nanoseconds) {
  return WordyTime(nanoseconds / kNsecPerSec);
}

QString Ago(const qint64 seconds_since_epoch, const QLocale &locale) {

  const QDateTime now = QDateTime::currentDateTime();
  const QDateTime then = QDateTime::fromSecsSinceEpoch(seconds_since_epoch);
  const qint64 days_ago = then.date().daysTo(now.date());

  // The time and date are formatted with the locale, since QTime::toString() and QDate::toString() only take the format from it, and always use the C locale, then the AM/PM text, month names and digits would be in English.
  if (days_ago == 0) return QObject::tr("Today") + u' ' + locale.toString(then.time(), QLocale::ShortFormat);
  if (days_ago == 1) return QObject::tr("Yesterday") + u' ' + locale.toString(then.time(), QLocale::ShortFormat);
  if (days_ago > 1 && days_ago <= 7) return QObject::tr("%n day(s) ago", nullptr, static_cast<int>(days_ago));

  // A time on a later day, for example from a clock which was wrong, has the date like the times more than a week ago.
  return locale.toString(then.date(), QLocale::ShortFormat);

}

QString PrettyFutureDate(const QDate date) {

  const QDate now = QDate::currentDate();
  const qint64 delta_days = now.daysTo(date);

  if (delta_days < 0) return QString();
  if (delta_days == 0) return QObject::tr("Today");
  if (delta_days == 1) return QObject::tr("Tomorrow");
  if (delta_days <= 7) return QObject::tr("In %n day(s)", nullptr, static_cast<int>(delta_days));
  if (delta_days <= 14) return QObject::tr("Next week");

  return QObject::tr("In %n week(s)", nullptr, static_cast<int>(std::min(delta_days / 7, static_cast<qint64>(std::numeric_limits<int>::max()))));

}

QDateTime ParseRFC822DateTime(const QString &text) {

  static const QRegularExpression regexp(u"(\\d{1,2}) (\\w{3,12}) (\\d+) (\\d{1,2}):(\\d{1,2}):(\\d{1,2})"_s);
  QRegularExpressionMatch re_match = regexp.match(text);
  if (!re_match.hasMatch()) {
    return QDateTime();
  }

  enum class MatchNames { DAYS = 1, MONTHS, YEARS, HOURS, MINUTES, SECONDS };

  QMap<QString, int> monthmap;
  monthmap[u"Jan"_s] = 1;
  monthmap[u"Feb"_s] = 2;
  monthmap[u"Mar"_s] = 3;
  monthmap[u"Apr"_s] = 4;
  monthmap[u"May"_s] = 5;
  monthmap[u"Jun"_s] = 6;
  monthmap[u"Jul"_s] = 7;
  monthmap[u"Aug"_s] = 8;
  monthmap[u"Sep"_s] = 9;
  monthmap[u"Oct"_s] = 10;
  monthmap[u"Nov"_s] = 11;
  monthmap[u"Dec"_s] = 12;
  monthmap[u"January"_s] = 1;
  monthmap[u"February"_s] = 2;
  monthmap[u"March"_s] = 3;
  monthmap[u"April"_s] = 4;
  monthmap[u"May"_s] = 5;
  monthmap[u"June"_s] = 6;
  monthmap[u"July"_s] = 7;
  monthmap[u"August"_s] = 8;
  monthmap[u"September"_s] = 9;
  monthmap[u"October"_s] = 10;
  monthmap[u"November"_s] = 11;
  monthmap[u"December"_s] = 12;

  const QDate date(re_match.captured(static_cast<int>(MatchNames::YEARS)).toInt(), monthmap[re_match.captured(static_cast<int>(MatchNames::MONTHS))], re_match.captured(static_cast<int>(MatchNames::DAYS)).toInt());

  const QTime time(re_match.captured(static_cast<int>(MatchNames::HOURS)).toInt(), re_match.captured(static_cast<int>(MatchNames::MINUTES)).toInt(), re_match.captured(static_cast<int>(MatchNames::SECONDS)).toInt());

  return QDateTime(date, time);

}

}  // namespace Utilities
