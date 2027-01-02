/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <limits>
#include <cstdio>
#include <string>

#include "gtest_include.h"

#include <glib.h>

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QStringConverter>
#include <QUrl>
#include <QDateTime>
#include <QTimeZone>
#include <QLocale>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSqlRecord>
#include <QSqlField>
#include <QXmlStreamReader>
#include <QtDebug>
#include <QLoggingCategory>
#include <QObject>
#include <QCoreApplication>
#include <QEvent>
#include <QTranslator>
#include <QBuffer>

#ifdef Q_OS_LINUX
#  include <unistd.h>
#  include <fcntl.h>
#  include <sys/ioctl.h>
#  include <sys/syscall.h>
#  include <linux/fs.h>
#endif

#ifdef Q_OS_WIN32
#  include <windows.h>
#endif

#include "test_utils.h"
#include "environmentvariablerestorer.h"
#include "constants/timeconstants.h"
#include "utilities/envutils.h"
#include "utilities/xmlutils.h"
#include "utilities/strutils.h"
#include "utilities/htmlutils.h"
#include "utilities/urlutils.h"
#include "utilities/timeutils.h"
#include "utilities/lrcutils.h"
#include "utilities/randutils.h"
#include "utilities/colorutils.h"
#include "utilities/transliterate.h"
#include "utilities/textencodingutils.h"
#include "utilities/coverutils.h"
#include "utilities/fileutils.h"
#include "utilities/credentialsutils.h"
#include "utilities/threadutils.h"
#include "includes/sqlhelper.h"
#include "core/logging.h"
#include "core/temporaryfile.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kTestEnvironmentVariable[] = "STRAWBERRY_UTILITIES_TEST";

}  // namespace

TEST(UtilitiesTest, PrettyTimeDelta) {

  ASSERT_EQ(Utilities::PrettyTimeDelta(60), u"+1:00"_s);

  ASSERT_EQ(Utilities::PrettyTimeDelta(3600), u"+1:00:00"_s);

  ASSERT_EQ(Utilities::PrettyTimeDelta(9600), u"+2:40:00"_s);

}

TEST(UtilitiesTest, PrettyTime) {

  ASSERT_EQ(Utilities::PrettyTime(60), u"1:00"_s);

  ASSERT_EQ(Utilities::PrettyTime(3600), u"1:00:00"_s);

  ASSERT_EQ(Utilities::PrettyTime(9600), u"2:40:00"_s);

  ASSERT_EQ(Utilities::PrettyTime(std::numeric_limits<qint64>::min()), u"2562047788015215:30:08"_s);

}

TEST(UtilitiesTest, PrettyTimeNanosec) {

  ASSERT_EQ(Utilities::PrettyTimeNanosec(9600 * kNsecPerSec + 500000000), u"2:40:00"_s);
  ASSERT_EQ(Utilities::PrettyTimeNanosec(-90 * kNsecPerSec), u"1:30"_s);

  // Regression test: the seconds were cast to int, so lengths of more than 68 years were truncated, and could give the lowest int, for which qAbs() overflows.
  ASSERT_EQ(Utilities::PrettyTimeNanosec(std::numeric_limits<qint64>::max()), u"2562047:47:16"_s);
  ASSERT_EQ(Utilities::PrettyTimeNanosec(std::numeric_limits<qint64>::min()), u"2562047:47:16"_s);
  ASSERT_EQ(Utilities::PrettyTimeNanosec(-2147483648LL * kNsecPerSec), u"596523:14:08"_s);

}

TEST(UtilitiesTest, WordyTime) {

  // Without a translation, the plural form is the source text.
  ASSERT_EQ(Utilities::WordyTime(787200), u"9 day(s) 2:40:00"_s);

}

TEST(UtilitiesTest, WordyTimeNanosec) {}

TEST(UtilitiesTest, Ago) {

  ASSERT_EQ(Utilities::Ago(QDateTime::currentSecsSinceEpoch() - 604800, QLocale()), u"7 day(s) ago"_s);

}

// Regression test: a time on a later day gave negative days, like "-3 days ago".
TEST(UtilitiesTest, AgoInTheFutureGivesTheDate) {

  const QDateTime then = QDateTime::currentDateTime().addDays(3);
  ASSERT_EQ(Utilities::Ago(then.toSecsSinceEpoch(), QLocale()), QLocale().toString(then.date(), QLocale::ShortFormat));

}

// Regression test: the time and date were formatted with the C locale, only the format was from the given locale, so the AM/PM text, month names and digits were in English.
TEST(UtilitiesTest, AgoFormatsWithTheLocale) {

  const QDateTime now = QDateTime::currentDateTime();

  const QLocale korean(QLocale::Korean, QLocale::SouthKorea);
  const QString korean_time = korean.toString(now.time(), QLocale::ShortFormat);
  ASSERT_NE(now.time().toString(korean.timeFormat(QLocale::ShortFormat)), korean_time);
  EXPECT_EQ(u"Today "_s + korean_time, Utilities::Ago(now.toSecsSinceEpoch(), korean));

  const QLocale arabic(QLocale::Arabic, QLocale::Egypt);
  const QDateTime then = now.addDays(-30);
  const QString arabic_date = arabic.toString(then.date(), QLocale::ShortFormat);
  ASSERT_NE(then.date().toString(arabic.dateFormat(QLocale::ShortFormat)), arabic_date);
  EXPECT_EQ(arabic_date, Utilities::Ago(then.toSecsSinceEpoch(), arabic));

}

TEST(UtilitiesTest, PrettyFutureDate) {

  const QDate today = QDate::currentDate();
  EXPECT_EQ(QString(), Utilities::PrettyFutureDate(today.addDays(-1)));
  EXPECT_EQ(u"Today"_s, Utilities::PrettyFutureDate(today));
  EXPECT_EQ(u"Tomorrow"_s, Utilities::PrettyFutureDate(today.addDays(1)));
  EXPECT_EQ(u"In 3 day(s)"_s, Utilities::PrettyFutureDate(today.addDays(3)));
  EXPECT_EQ(u"Next week"_s, Utilities::PrettyFutureDate(today.addDays(10)));
  EXPECT_EQ(u"In 3 week(s)"_s, Utilities::PrettyFutureDate(today.addDays(21)));

}

TEST(UtilitiesTest, PrettySize) {

  ASSERT_EQ(Utilities::PrettySize(787200, QLocale::c()), u"787.2 KB"_s);

}

// Regression test: the sizes at the unit boundaries were shown with the smaller unit, like "1000 bytes" and "1000.0 KB", and sizes above 1000 GB were shown in GB.
TEST(UtilitiesTest, PrettySizeUnitBoundaries) {

  const QLocale locale = QLocale::c();
  // Zero has the unit too, so the callers don't need their own text for it.
  EXPECT_EQ(u"0 byte(s)"_s, Utilities::PrettySize(0, locale));
  // Without a translation, the plural form is the source text.
  EXPECT_EQ(u"1 byte(s)"_s, Utilities::PrettySize(1, locale));
  EXPECT_EQ(u"999 byte(s)"_s, Utilities::PrettySize(999, locale));
  EXPECT_EQ(u"1.0 KB"_s, Utilities::PrettySize(1000, locale));
  EXPECT_EQ(u"999.9 KB"_s, Utilities::PrettySize(999949, locale));
  // Sizes which round up to 1000 of a unit are shown with the next unit.
  EXPECT_EQ(u"1.0 MB"_s, Utilities::PrettySize(999999, locale));
  EXPECT_EQ(u"1.0 MB"_s, Utilities::PrettySize(1000000, locale));
  EXPECT_EQ(u"1.5 GB"_s, Utilities::PrettySize(1500000000ULL, locale));
  EXPECT_EQ(u"1.0 TB"_s, Utilities::PrettySize(1000000000000ULL, locale));
  EXPECT_EQ(u"5.0 TB"_s, Utilities::PrettySize(5000000000000ULL, locale));
  EXPECT_EQ(u"18.4 EB"_s, Utilities::PrettySize(std::numeric_limits<quint64>::max(), locale));

}

TEST(UtilitiesTest, ColorToRgba) {

  ASSERT_EQ(Utilities::ColorToRgba(QColor(33, 22, 128)), u"rgba(33, 22, 128, 255)"_s);

}

// GLib and GStreamer read the environment with the wide character API on Windows, so characters outside the ANSI code page must be kept, for example in user names in paths.
TEST(UtilitiesTest, SetEnvKeepsNonAsciiCharacters) {

  const EnvironmentVariableRestorer restorer(kTestEnvironmentVariable);
  const QString value = u"C:\\Users\\\u0141ukasz \u65E5\u672C\\gstreamer"_s;
  Utilities::SetEnv(kTestEnvironmentVariable, value);
  EXPECT_EQ(qEnvironmentVariable(kTestEnvironmentVariable), value);
  EXPECT_EQ(Utilities::GetEnv(QLatin1String(kTestEnvironmentVariable)), value);
  // GStreamer reads the environment through GLib.
  const char *glib_value = g_getenv(kTestEnvironmentVariable);
  ASSERT_NE(glib_value, nullptr);
  EXPECT_EQ(QString::fromUtf8(glib_value), value);

}

// GetEnv() returns the value as it was set, qEnvironmentVariable() normalizes decomposed characters on macOS.
TEST(UtilitiesTest, GetEnvKeepsDecomposedCharacters) {

  const EnvironmentVariableRestorer restorer(kTestEnvironmentVariable);
  const QString value = u"/Users/Rene\u0301/gstreamer"_s;
  Utilities::SetEnv(kTestEnvironmentVariable, value);
  EXPECT_EQ(Utilities::GetEnv(QLatin1String(kTestEnvironmentVariable)), value);

}

TEST(UtilitiesTest, SqlHelperValues) {

  // The values are converted like SQLite returns them, null values are returned as the values for no value.
  QSqlRecord record;
  const auto append = [&record](const QString &name, const QVariant &value) {
    QSqlField field(name, value.metaType());
    field.setValue(value);
    record.append(field);
  };
  append(u"string"_s, u"text"_s);
  append(u"null_string"_s, QVariant(QMetaType::fromType<QString>()));
  append(u"url"_s, u"file:///music/song.mp3"_s);
  append(u"int"_s, 42);
  append(u"negative_int"_s, -5);
  append(u"null_int"_s, QVariant(QMetaType::fromType<int>()));
  append(u"longlong"_s, Q_INT64_C(5000000000));
  append(u"float"_s, 0.5);
  append(u"bool"_s, 1);
  append(u"false_bool"_s, 2);

  EXPECT_EQ(u"text"_s, SqlHelper::ValueToString(record, 0));
  EXPECT_TRUE(SqlHelper::ValueToString(record, 1).isNull());
  EXPECT_EQ(QUrl(u"file:///music/song.mp3"_s), SqlHelper::ValueToUrl(record, 2));
  EXPECT_EQ(QUrl(), SqlHelper::ValueToUrl(record, 1));

  EXPECT_EQ(42, SqlHelper::ValueToInt(record, 3));
  EXPECT_EQ(-5, SqlHelper::ValueToInt(record, 4));
  EXPECT_EQ(-1, SqlHelper::ValueToInt(record, 5));

  // Negative and null values are 0 as unsigned values.
  EXPECT_EQ(42U, SqlHelper::ValueToUInt(record, 3));
  EXPECT_EQ(0U, SqlHelper::ValueToUInt(record, 4));
  EXPECT_EQ(0U, SqlHelper::ValueToUInt(record, 5));

  EXPECT_EQ(Q_INT64_C(5000000000), SqlHelper::ValueToLongLong(record, 6));
  EXPECT_EQ(-1, SqlHelper::ValueToLongLong(record, 5));

  EXPECT_EQ(0.5F, SqlHelper::ValueToFloat(record, 7));
  EXPECT_EQ(-1.0F, SqlHelper::ValueToFloat(record, 5));

  // Only 1 is true.
  EXPECT_TRUE(SqlHelper::ValueToBool(record, 8));
  EXPECT_FALSE(SqlHelper::ValueToBool(record, 9));
  EXPECT_FALSE(SqlHelper::ValueToBool(record, 5));

}

// Regression test: the size was always formatted with the C locale, so it had a decimal point also in languages which use a decimal comma.
TEST(UtilitiesTest, PrettySizeUsesLocale) {

  EXPECT_EQ(u"4,7 MB"_s, Utilities::PrettySize(4700000, QLocale(QLocale::German, QLocale::Germany)));
  EXPECT_EQ(u"4.7 MB"_s, Utilities::PrettySize(4700000, QLocale(QLocale::English, QLocale::UnitedStates)));

}

TEST(UtilitiesTest, CountTextIsEnglishWithoutTranslation) {

  EXPECT_EQ(u"0 songs"_s, Utilities::CountText("Test", "%n song(s)", 0, u"%1 song"_s, u"%1 songs"_s));
  EXPECT_EQ(u"1 song"_s, Utilities::CountText("Test", "%n song(s)", 1, u"%1 song"_s, u"%1 songs"_s));
  EXPECT_EQ(u"5 songs"_s, Utilities::CountText("Test", "%n song(s)", 5, u"%1 song"_s, u"%1 songs"_s));

}

TEST(UtilitiesTest, CountTextUsesPluralOfTranslation) {

  class PluralTranslator : public QTranslator {
   public:
    bool isEmpty() const override { return false; }
    QString translate(const char *context, const char *source_text, const char *disambiguation, int n) const override {
      Q_UNUSED(disambiguation)
      if (QLatin1String(context) != "Test"_L1 || QLatin1String(source_text) != "%n song(s)"_L1) return QString();
      return n == 1 ? u"%n Lied"_s : u"%n Lieder"_s;
    }
  };

  PluralTranslator translator;
  QCoreApplication::installTranslator(&translator);
  const QString singular = Utilities::CountText("Test", "%n song(s)", 1, u"%1 song"_s, u"%1 songs"_s);
  const QString plural = Utilities::CountText("Test", "%n song(s)", 5, u"%1 song"_s, u"%1 songs"_s);
  QCoreApplication::removeTranslator(&translator);

  EXPECT_EQ(u"1 Lied"_s, singular);
  EXPECT_EQ(u"5 Lieder"_s, plural);

}

TEST(UtilitiesTest, PrettySize2) {

  ASSERT_EQ(Utilities::PrettySize(QSize(22, 32)), u"22x32"_s);

}

TEST(UtilitiesTest, ParseRFC822DateTime) {

  QDateTime result_DateTime = Utilities::ParseRFC822DateTime(u"22 Feb 2008 00:16:17 GMT"_s);
  EXPECT_TRUE(result_DateTime.isValid());

  result_DateTime = Utilities::ParseRFC822DateTime(u"Thu, 13 Dec 2012 13:27:52 +0000"_s);
  EXPECT_TRUE(result_DateTime.isValid());

  result_DateTime = Utilities::ParseRFC822DateTime(u"Mon, 12 March 2012 20:00:00 +0100"_s);
  EXPECT_TRUE(result_DateTime.isValid());

}

TEST(UtilitiesTest, DecodeHtmlEntities) {

  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&amp;"_s), u"&"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#38;"_s), u"&"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&quot;"_s), u"\""_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#34;"_s), u"\""_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&apos;"_s), u"'"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#39;"_s), u"'"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&lt;"_s), u"<"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#60;"_s), u"<"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&gt;"_s), u">"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#62;"_s), u">"_s);
  // Escaped entities are decoded once only.
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&amp;lt;"_s), u"&lt;"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&amp;quot;"_s), u"&quot;"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#38;gt;"_s), u"&gt;"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&amp;#38;"_s), u"&#38;"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&amp;amp;"_s), u"&amp;"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#38;amp;"_s), u"&amp;"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#38;lt;"_s), u"&lt;"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#38;#60;"_s), u"&#60;"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#x27;&apos;&#39;"_s), u"'''"_s);
  // Unknown entities, and numbers which aren't a character, are kept.
  const QStringList unknown = QStringList() << u"Unknown &abcd; and &amp stay"_s << u"&;"_s << u"&#;"_s << u"&#x;"_s << u"&#0;"_s << u"&#7;"_s << u"&#55296;"_s << u"&#xDFFF;"_s << u"&#1114112;"_s << u"&#9999999;"_s << u"&#99999999;"_s << u"&EACUTE;"_s;
  for (const QString &text : unknown) {
    ASSERT_EQ(Utilities::DecodeHtmlEntities(text), text);
  }
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#0;&eacute;&abcd;&#233;"_s), u"&#0;é&abcd;é"_s);
  // Other named entities and numbers.
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&ldquo;Don&rsquo;t&rdquo; &ndash; &hellip;"_s), u"“Don’t” – …"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&Eacute;&eacute;&iexcl;&szlig;&yuml;&frac12;&sup2;"_s), u"Éé¡ßÿ½²"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#8217;&#x2019;&#X2019;&#0039;&#1055;"_s), u"’’’'П"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#127925;"_s), u"🎵"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&#146;&#x80;"_s), u"’€"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"a&nbsp;b&#160;c&#xA0;d"_s), u"a b c d"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"&amp;eacute;"_s), u"&eacute;"_s);
  ASSERT_EQ(Utilities::DecodeHtmlEntities(u"Tom &amp; Jerry &lt;3"_s), u"Tom & Jerry <3"_s);

}

TEST(UtilitiesTest, PathInDirectory) {

  EXPECT_TRUE(Utilities::PathInDirectory(u"/music"_s, u"/music"_s));
  EXPECT_TRUE(Utilities::PathInDirectory(u"/music/album"_s, u"/music"_s));
  EXPECT_FALSE(Utilities::PathInDirectory(u"/music2/album"_s, u"/music"_s));
  EXPECT_FALSE(Utilities::PathInDirectory(u"/"_s, u"/music"_s));
  // The root directory, and the root of a drive on Windows, end with a separator.
  EXPECT_TRUE(Utilities::PathInDirectory(u"/music"_s, u"/"_s));
  EXPECT_TRUE(Utilities::PathInDirectory(u"E:/music"_s, u"E:/"_s));

}

// Regression test: the path of a file on a network share was not encoded, so files with % or # in the path could not be opened.
TEST(UtilitiesTest, UrlForGStreamer) {

  // The hostname is part of the path for files on a network share.
  for (const QString &path : {u"/music/song.flac"_s, u"/music/50% off.flac"_s, u"/music/100%25.flac"_s, u"/music/a #1.flac"_s, u"/music/what?.flac"_s, u"/music/bl\u00e5b\u00e6r.flac"_s}) {
    QUrl url;
    url.setScheme(u"file"_s);
    url.setHost(u"server"_s);
    url.setPath(path, QUrl::DecodedMode);
    const QByteArray gst_url = Utilities::UrlForGStreamer(url);
    EXPECT_TRUE(gst_url.startsWith("file:////server/music/")) << gst_url.toStdString();
    EXPECT_EQ(u"//server"_s + path, QUrl::fromEncoded(gst_url).path(QUrl::FullyDecoded)) << gst_url.toStdString();
#ifndef Q_OS_WIN32
    // This is how GStreamer gets the filename.
    gchar *filename = g_filename_from_uri(gst_url.constData(), nullptr, nullptr);
    ASSERT_NE(nullptr, filename) << gst_url.toStdString();
    EXPECT_EQ(u"//server"_s + path, QString::fromUtf8(filename));
    g_free(filename);
#endif
  }

  // Other URLs are not changed.
  const QUrl local_url = QUrl::fromLocalFile(u"/music/50% #1.flac"_s);
  EXPECT_EQ(local_url.toEncoded(), Utilities::UrlForGStreamer(local_url));
  const QUrl stream_url(u"https://example.test/a%20b?c=%23"_s);
  EXPECT_EQ(stream_url.toEncoded(), Utilities::UrlForGStreamer(stream_url));

}

TEST(UtilitiesTest, PathWithoutFilenameExtension) {

  ASSERT_EQ(Utilities::PathWithoutFilenameExtension(u"/home/jonas/test/filename.txt"_s), u"/home/jonas/test/filename"_s);
  // A dot in a directory name is not an extension.
  EXPECT_EQ(u"/music.d/filename"_s, Utilities::PathWithoutFilenameExtension(u"/music.d/filename"_s));
  EXPECT_EQ(u"/music.d/filename"_s, Utilities::PathWithoutFilenameExtension(u"/music.d/filename.flac"_s));
  EXPECT_EQ(u"/music/file.name"_s, Utilities::PathWithoutFilenameExtension(u"/music/file.name.flac"_s));

}

TEST(UtilitiesTest, FiddleFileExtension) {

  ASSERT_EQ(Utilities::FiddleFileExtension(u"/home/jonas/test/filename.txt"_s, u"db"_s), u"/home/jonas/test/filename.db"_s);

}

namespace {

QStringList *sCapturedMessages = nullptr;

void CaptureMessage(const QtMsgType type, const QMessageLogContext &context, const QString &message) {

  Q_UNUSED(type)
  Q_UNUSED(context)

  if (sCapturedMessages) sCapturedMessages->append(message);

}

// Counts the buffers which are deleted with deleteLater().
class DeferredDeleteBufferCounter : public QObject {
 public:
  bool eventFilter(QObject *object, QEvent *event) override {
    if (event->type() == QEvent::DeferredDelete && qobject_cast<QBuffer*>(object)) ++count;
    return false;
  }

  int count = 0;
};

}  // namespace

// Regression test: the level of the GLib messages was compared with the flags, so fatal errors, which have G_LOG_FLAG_FATAL, were logged at debug level, and were hidden with the default levels before the application was aborted.
TEST(UtilitiesTest, GLibLogHandlerUsesTheLevelWithoutTheFlags) {

  // GLib aborts after a fatal message, so the handler is called directly, like GLib calls it, after getting it back from GLib.
  logging::InstallGLibLogHandler();
  const GLogFunc handler = g_log_set_default_handler(g_log_default_handler, nullptr);
  ASSERT_NE(nullptr, handler);

  // The messages are debug messages in the default category, which Qt drops before the message handler when debug messages are disabled by the logging rules of the system, like on Fedora.
  QLoggingCategory *default_category = QLoggingCategory::defaultCategory();
  ASSERT_NE(nullptr, default_category);
  const bool debug_enabled = default_category->isDebugEnabled();
  default_category->setEnabled(QtDebugMsg, true);

  QStringList messages;
  sCapturedMessages = &messages;
  const QtMessageHandler original_message_handler = qInstallMessageHandler(&CaptureMessage);
  handler("Probe", static_cast<GLogLevelFlags>(G_LOG_LEVEL_ERROR | G_LOG_FLAG_FATAL), "fatal error", nullptr);
  handler("Probe", static_cast<GLogLevelFlags>(G_LOG_LEVEL_WARNING | G_LOG_FLAG_FATAL), "fatal warning", nullptr);
  handler("Probe", static_cast<GLogLevelFlags>(G_LOG_LEVEL_CRITICAL | G_LOG_FLAG_RECURSION), "recursive critical", nullptr);
  handler("Probe", G_LOG_LEVEL_WARNING, "warning", nullptr);
  handler("Probe", G_LOG_LEVEL_MESSAGE, "message", nullptr);
  qInstallMessageHandler(original_message_handler);
  sCapturedMessages = nullptr;
  default_category->setEnabled(QtDebugMsg, debug_enabled);

  ASSERT_EQ(5, messages.count());
  EXPECT_TRUE(messages.at(0).contains(" ERROR "_L1) && messages.at(0).contains("fatal error"_L1)) << messages.at(0).toStdString();
  EXPECT_TRUE(messages.at(1).contains(" ERROR "_L1) && messages.at(1).contains("fatal warning"_L1)) << messages.at(1).toStdString();
  EXPECT_TRUE(messages.at(2).contains(" ERROR "_L1) && messages.at(2).contains("recursive critical"_L1)) << messages.at(2).toStdString();
  EXPECT_TRUE(messages.at(3).contains(" WARN "_L1) && messages.at(3).contains("warning"_L1)) << messages.at(3).toStdString();
  EXPECT_TRUE(messages.at(4).contains(" INFO "_L1) && messages.at(4).contains("message"_L1)) << messages.at(4).toStdString();

}

// Regression test: the buffer of each line of a Qt message was deleted with deleteLater(), so the buffers piled up in threads without an event loop, like the GStreamer threads.
TEST(UtilitiesTest, QtMessagesDoNotLeaveBuffersForTheEventLoop) {

  DeferredDeleteBufferCounter counter;
  QCoreApplication::instance()->installEventFilter(&counter);

  testing::internal::CaptureStdout();
  qWarning("first line\nsecond line");
  const std::string output = testing::internal::GetCapturedStdout();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

  EXPECT_EQ(0, counter.count);
  EXPECT_NE(std::string::npos, output.find("first line")) << output;
  EXPECT_NE(std::string::npos, output.find("second line")) << output;

}

// Regression test: info messages from Qt were logged as debug messages, so they were hidden when only debug messages should be.
TEST(UtilitiesTest, QtInfoMessagesAreLoggedAsInfo) {

  testing::internal::CaptureStdout();
  qInfo("info message");
  qWarning("warning message");
  std::string output = testing::internal::GetCapturedStdout();
  EXPECT_NE(std::string::npos, output.find(" INFO ")) << output;
  EXPECT_NE(std::string::npos, output.find("info message")) << output;
  EXPECT_NE(std::string::npos, output.find(" WARN ")) << output;
  EXPECT_EQ(std::string::npos, output.find(" DEBUG ")) << output;

  // Without debug messages, the info messages are still logged.
  logging::SetLevels(u"*:%1"_s.arg(static_cast<int>(logging::Level_Info)));
  testing::internal::CaptureStdout();
  qInfo("info message");
  output = testing::internal::GetCapturedStdout();
  logging::SetLevels(u"*:%1"_s.arg(static_cast<int>(logging::Level_Debug)));
  EXPECT_NE(std::string::npos, output.find("info message")) << output;

}

// Regression test: messages from Qt were converted to the local 8-bit encoding, but read as UTF-8, so other characters than ASCII were lost on Windows, where it's the ANSI code page.
TEST(UtilitiesTest, QtMessagesKeepNonAsciiCharacters) {

  const QString filename = u"Bl\u00e5b\u00e6r \u97f3\u697d.flac"_s;

  testing::internal::CaptureStdout();
  qWarning("Could not open %s", qUtf8Printable(filename));
  const std::string output = testing::internal::GetCapturedStdout();
  EXPECT_NE(std::string::npos, output.find(filename.toStdString())) << output;

}

// Regression test: each write changed the position of the device, which is shared by all threads for the filtered messages.
TEST(UtilitiesTest, WritingToNullDeviceDoesNotChangeIt) {

  logging::NullDevice device;
  ASSERT_TRUE(device.open(QIODevice::ReadWrite));
  EXPECT_EQ(4, device.write("test", 4));
  EXPECT_EQ(0, device.pos());

}

TEST(UtilitiesTest, SetEnvGetEnv) {

  QString var = u"STRAWBERRY_UNIT_TEST_"_s + Utilities::GetRandomStringWithCharsAndNumbers(20);
  QString value = u"STRAWBERRY_UNIT_TEST_"_s + Utilities::GetRandomStringWithCharsAndNumbers(20);

  Utilities::SetEnv(var.toUtf8().constData(), value);
  ASSERT_EQ(Utilities::GetEnv(var), value);
  Utilities::SetEnv(var.toUtf8().constData(), ""_L1);

}

// Regression test: an empty value removed the variable on Windows, but set it to an empty value on the other platforms.
TEST(UtilitiesTest, SetEnvWithEmptyValueRemovesVariable) {

  const EnvironmentVariableRestorer restorer(kTestEnvironmentVariable);
  Utilities::SetEnv(kTestEnvironmentVariable, u"value"_s);
  ASSERT_TRUE(qEnvironmentVariableIsSet(kTestEnvironmentVariable));

  Utilities::SetEnv(kTestEnvironmentVariable, QString());
  EXPECT_FALSE(qEnvironmentVariableIsSet(kTestEnvironmentVariable));
  EXPECT_EQ(nullptr, g_getenv(kTestEnvironmentVariable));

  Utilities::SetEnv(kTestEnvironmentVariable, u"value"_s);
  Utilities::SetEnv(kTestEnvironmentVariable, ""_L1);
  EXPECT_FALSE(qEnvironmentVariableIsSet(kTestEnvironmentVariable));
  EXPECT_EQ(nullptr, g_getenv(kTestEnvironmentVariable));

}

TEST(UtilitiesTest, Random) {

  EXPECT_FALSE(Utilities::GetRandomStringWithChars(20) == Utilities::GetRandomStringWithChars(20));

  EXPECT_FALSE(Utilities::GetRandomStringWithCharsAndNumbers(20) == Utilities::GetRandomStringWithCharsAndNumbers(20));

  EXPECT_FALSE(Utilities::CryptographicRandomString(20) == Utilities::CryptographicRandomString(20));

  EXPECT_FALSE(Utilities::GetRandomString(20, u"&%XVBGQ"_s) == Utilities::GetRandomString(20, u"&%XVBGQ"_s));

}

TEST(UtilitiesTest, Transliterate) {

  ASSERT_EQ(Utilities::Transliterate(u"ÆØÅ"_s), u"AEOA"_s);

  // Other scripts are converted to Latin, characters outside the Basic Multilingual Plane are kept, and so is an empty string.
  EXPECT_EQ(Utilities::Transliterate(u"Привет"_s), u"Privet"_s);
  EXPECT_EQ(Utilities::Transliterate(u"Ελληνικά"_s), u"Ellenika"_s);
  EXPECT_EQ(Utilities::Transliterate(u"Café \U0001F3B5 Naïve"_s), u"Cafe \U0001F3B5 Naive"_s);
  EXPECT_TRUE(Utilities::Transliterate(QString()).isEmpty());

}

// ASCII text is returned without transliterating it, which is only correct when transliterating doesn't change any ASCII character.
TEST(UtilitiesTest, TransliterateKeepsAscii) {

  QString ascii;
  for (char16_t c = 0; c < 0x80; ++c) {
    ascii.append(QChar(c));
  }
  EXPECT_EQ(ascii, Utilities::Transliterate(ascii));
  // Also when the ASCII is in text which is transliterated.
  EXPECT_EQ(ascii + u"AEOA"_s, Utilities::Transliterate(ascii + u"ÆØÅ"_s));

}

#ifdef Q_OS_LINUX
// Regression test: kernels before 5.15 return the class none with level 4 for the main thread when it never had its I/O priority set, which ioprio_set() rejects, so the streaming threads kept the idle I/O priority.
TEST(UtilitiesTest, ThreadIOPriorityToReset) {

  constexpr long kClassShift = 13;
  const long none_with_level = (static_cast<long>(Utilities::IoPriority::IOPRIO_CLASS_NONE) << kClassShift) | 4;
  const long best_effort_7 = (static_cast<long>(Utilities::IoPriority::IOPRIO_CLASS_BE) << kClassShift) | 7;
  const long best_effort_4 = (static_cast<long>(Utilities::IoPriority::IOPRIO_CLASS_BE) << kClassShift) | 4;
  const long idle = static_cast<long>(Utilities::IoPriority::IOPRIO_CLASS_IDLE) << kClassShift;

  // The class none is reset without a level, like kernels from 6.1 return it.
  EXPECT_EQ(0, Utilities::ThreadIOPriorityToReset(none_with_level));
  EXPECT_EQ(0, Utilities::ThreadIOPriorityToReset(0));

  // Other priorities are kept, like the default of kernels 5.15 to 6.0, or a priority set with ionice.
  EXPECT_EQ(best_effort_4, Utilities::ThreadIOPriorityToReset(best_effort_4));
  EXPECT_EQ(best_effort_7, Utilities::ThreadIOPriorityToReset(best_effort_7));
  EXPECT_EQ(idle, Utilities::ThreadIOPriorityToReset(idle));

  // The class none with level 4 is rejected by the kernel, the value which is returned for it is accepted.
  EXPECT_NE(0, syscall(SYS_ioprio_set, 1, 0, none_with_level));
  EXPECT_EQ(0, syscall(SYS_ioprio_set, 1, 0, Utilities::ThreadIOPriorityToReset(none_with_level)));

}
#endif

// Regression test: with another key, the padding of the decrypted text is right about 1 time in 256, then random bytes were returned as the API credential.
TEST(UtilitiesTest, DecryptApiCredentialWithOtherKeyFails) {

  // A sample value encrypted with "openssl enc -aes-256-cbc", like cmake/ApiCredentials.cmake does, with the SHA-256 of "strawberry-test-passphrase" as the key.
  const QString value = u"ENC:00112233445566778899aabbccddeeff:pB7bMqk6tpsmPTsWGnUaFAiMcOSj1DN5/Kl0KSww4Akzbfx8Mmd4ou0bLroWoEbP"_s;
  EXPECT_EQ(u"0123456789abcdef0123456789abcdef"_s, Utilities::DecryptApiCredential(value, QByteArrayLiteral("strawberry-test-passphrase")));

  // The padding is right with the key from this passphrase, the decrypted text is 47 random bytes.
  EXPECT_TRUE(Utilities::DecryptApiCredential(value, QByteArrayLiteral("wrong-passphrase-101")).isEmpty());
  // The padding is wrong with most other keys.
  EXPECT_TRUE(Utilities::DecryptApiCredential(value, QByteArrayLiteral("wrong-passphrase-0")).isEmpty());

  EXPECT_TRUE(Utilities::DecryptApiCredential(u"ENC:0011:abc"_s, QByteArrayLiteral("strawberry-test-passphrase")).isEmpty());

}

TEST(UtilitiesTest, TemporaryFile) {

  QString filename_pattern = u"/tmp/test-XXXX.jpg"_s;

  TemporaryFile temp_file(filename_pattern);

  EXPECT_FALSE(temp_file.filename().isEmpty());

  EXPECT_FALSE(temp_file.filename() == filename_pattern);

  static const QRegularExpression regex_temp_filename(u"^\\/tmp\\/test-....\\.jpg$"_s);

  EXPECT_TRUE(regex_temp_filename.match(temp_file.filename()).hasMatch());

}

// Regression test: a copy of a read-only file was writable when it was copied as root, since the permissions for the current user were set as the permissions of the owner.
TEST(UtilitiesTest, FilePermissionsLeavesOutPermissionsForCurrentUser) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  const QString filename = temp_dir.filePath(u"song.flac"_s);
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.close();

  ASSERT_TRUE(QFile::setPermissions(filename, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
  QFileDevice::Permissions permissions = Utilities::FilePermissions(filename).value_or(QFileDevice::Permissions());
  EXPECT_TRUE(permissions.testFlag(QFileDevice::ReadOwner));
  EXPECT_TRUE(permissions.testFlag(QFileDevice::WriteOwner));
  EXPECT_FALSE(permissions.testAnyFlags(QFileDevice::ReadUser | QFileDevice::WriteUser | QFileDevice::ExeUser));

  ASSERT_TRUE(QFile::setPermissions(filename, QFileDevice::ReadOwner));
  permissions = Utilities::FilePermissions(filename).value_or(QFileDevice::Permissions());
  EXPECT_TRUE(permissions.testFlag(QFileDevice::ReadOwner));
  EXPECT_FALSE(permissions.testFlag(QFileDevice::WriteOwner));
  EXPECT_FALSE(permissions.testAnyFlags(QFileDevice::ReadUser | QFileDevice::WriteUser | QFileDevice::ExeUser));

  // A copy gets the permissions of the read-only file.
  const QString copy_filename = temp_dir.filePath(u"copy.flac"_s);
  QFile copy_file(copy_filename);
  ASSERT_TRUE(copy_file.open(QIODevice::WriteOnly));
  copy_file.close();
  ASSERT_TRUE(QFile::setPermissions(copy_filename, permissions));
  EXPECT_FALSE(Utilities::FilePermissions(copy_filename).value_or(QFileDevice::Permissions()).testFlag(QFileDevice::WriteOwner));

  QFile::setPermissions(filename, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  QFile::setPermissions(copy_filename, QFileDevice::ReadOwner | QFileDevice::WriteOwner);

}

// Regression test: when the file couldn't be read, no permissions were returned, so a copy of a file which was removed while copying got no permissions.
TEST(UtilitiesTest, FilePermissionsOfRemovedFile) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  const QString filename = temp_dir.filePath(u"song.flac"_s);
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadWrite));
  ASSERT_TRUE(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadGroup));

  // A file which doesn't exist has no permissions to give a copy.
  EXPECT_FALSE(Utilities::FilePermissions(temp_dir.filePath(u"missing.flac"_s)).has_value());

  // A file which isn't open has no permissions to give a copy either.
  EXPECT_FALSE(Utilities::FilePermissions(QFile(filename)).has_value());

#ifdef Q_OS_UNIX
  // The permissions of the open file are read from the file itself, also after it's removed.
  ASSERT_TRUE(QFile::remove(filename));
  EXPECT_FALSE(Utilities::FilePermissions(filename).has_value());
  EXPECT_EQ(Utilities::FilePermissions(file), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadGroup);
#else
  EXPECT_TRUE(Utilities::FilePermissions(file).value_or(QFileDevice::Permissions()).testFlag(QFileDevice::ReadOwner));
#endif

}

#ifdef Q_OS_UNIX
// Regression test: the permissions of the open file were combined with those of the file at its path, so when it was replaced while copying, the copy got the permissions of both files.
TEST(UtilitiesTest, FilePermissionsOfReplacedFile) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  const QString filename = temp_dir.filePath(u"song.flac"_s);
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadWrite));
  ASSERT_TRUE(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadGroup));

  const QString replacement_filename = temp_dir.filePath(u"replacement.flac"_s);
  QFile replacement_file(replacement_filename);
  ASSERT_TRUE(replacement_file.open(QIODevice::WriteOnly));
  replacement_file.close();
  ASSERT_TRUE(replacement_file.setPermissions(QFileDevice::ReadOwner | QFileDevice::ExeOwner | QFileDevice::ReadOther | QFileDevice::ExeOther));
  // QFile::rename() doesn't replace an existing file.
  ASSERT_EQ(0, std::rename(QFile::encodeName(replacement_filename).constData(), QFile::encodeName(filename).constData()));

  EXPECT_EQ(Utilities::FilePermissions(file), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadGroup);

}
#endif

TEST(UtilitiesTest, UrlForLog) {

  EXPECT_EQ(Utilities::UrlForLog(QUrl(u"https://user:secret@example.com/Audio/1/stream?static=true&api_key=token"_s)), u"https://example.com/Audio/1/stream"_s);
  EXPECT_EQ(Utilities::UrlForLog(QByteArray("http://example.com/rest/stream.view?u=user&p=secret")), u"http://example.com/rest/stream.view"_s);
  EXPECT_EQ(Utilities::UrlForLog(QByteArray("file:///music/a%b#1.flac")), u"file:///music/a%b#1.flac"_s);
  // Regression test: the fragment was kept, which can have an access token from an OAuth redirect.
  EXPECT_EQ(Utilities::UrlForLog(QUrl(u"http://localhost:63111/callback#access_token=secret&token_type=Bearer"_s)), u"http://localhost:63111/callback"_s);
  EXPECT_EQ(Utilities::UrlForLog(QByteArray("https://example.com/auth?code=secret#access_token=secret")), u"https://example.com/auth"_s);

}

// Regression test: the URL in the error string of a network reply is decoded, so a value with a space ended the URL, and the rest of the query was kept.
TEST(UtilitiesTest, RedactUrlsWithReplyUrl) {

  const QUrl url(u"https://example.com/ws/token.get?app_id=secret_id&model=Pixel%206&signature=secret_signature"_s);
  const QString error_string = u"Error transferring %1 - server replied: Not Found"_s.arg(url.toDisplayString());
  EXPECT_EQ(Utilities::RedactUrls(error_string, url), u"Error transferring https://example.com/ws/token.get - server replied: Not Found"_s);
  // The URL in the error string is without the password.
  const QUrl url_with_password(u"https://user:password@example.com/rest/ping.view?u=John%20Doe&t=secret_token"_s);
  EXPECT_EQ(Utilities::RedactUrls(u"Error transferring %1 - server replied: Not Found"_s.arg(url_with_password.toDisplayString()), url_with_password), u"Error transferring https://example.com/rest/ping.view - server replied: Not Found"_s);
  EXPECT_EQ(Utilities::RedactUrls(u"Host example.com not found, see https://other.example.com/x?t=1"_s, url), u"Host example.com not found, see https://other.example.com/x"_s);
  EXPECT_EQ(Utilities::RedactUrls(u"https://user:pw@example.com/p?x=1"_s, QUrl()), u"https://example.com/p"_s);

}

TEST(UtilitiesTest, RedactUrls) {

  EXPECT_EQ(Utilities::RedactUrls(u"Unauthorized (401), URL: https://example.com/Audio/1/stream?api_key=token, Redirect to: (NULL)"_s), u"Unauthorized (401), URL: https://example.com/Audio/1/stream, Redirect to: (NULL)"_s);
  EXPECT_EQ(Utilities::RedactUrls(u"URL: https://example.com:8096, Redirect"_s), u"URL: https://example.com:8096, Redirect"_s);
  EXPECT_EQ(Utilities::RedactUrls(u"(https://example.com/x?t=1)."_s), u"(https://example.com/x)."_s);
  EXPECT_EQ(Utilities::RedactUrls(u"https://user:pw@a.example.com/p?x=1;https://b.example.com/q?y=2"_s), u"https://a.example.com/p;https://b.example.com/q"_s);
  EXPECT_EQ(Utilities::RedactUrls(u"http://user:pw@host:abc/p?k=secret"_s), u"http://host:abc/p"_s);
  EXPECT_EQ(Utilities::RedactUrls(u"Could not open file:///music/100%.flac for reading."_s), u"Could not open file:///music/100%.flac for reading."_s);
  EXPECT_EQ(Utilities::RedactUrls(u"First http://a.example.com/x?t=1 and second https://user:pw@b.example.com/y"_s), u"First http://a.example.com/x and second https://b.example.com/y"_s);
  EXPECT_EQ(Utilities::RedactUrls(u"No URL here."_s), u"No URL here."_s);
  EXPECT_EQ(Utilities::RedactUrls(u"Redirect to http://localhost:63111/callback#access_token=secret failed"_s), u"Redirect to http://localhost:63111/callback failed"_s);
  // A URL which can't be parsed has its fragment removed too.
  EXPECT_EQ(Utilities::RedactUrls(u"http://host:abc/p#access_token=secret"_s), u"http://host:abc/p"_s);
  // Subsonic and Qobuz send the credentials in the query, and QNetworkReply::errorString() includes the URL for HTTP errors.
  EXPECT_EQ(Utilities::RedactUrls(u"Error transferring https://example.com/rest/getCoverArt?u=user&p=enc:736563726574&v=1.13.0&c=Strawberry&f=json&id=al-1 - server replied: Not Found"_s), u"Error transferring https://example.com/rest/getCoverArt - server replied: Not Found"_s);
  EXPECT_EQ(Utilities::RedactUrls(u"Error transferring https://example.com/rest/ping?u=user&t=26719a1196d2a940705a59634eb18eab&s=c19b2d - server replied: Unauthorized"_s), u"Error transferring https://example.com/rest/ping - server replied: Unauthorized"_s);

}

// Regression test: the strings were not escaped, so an error message from a server with markup or a link was shown as HTML.
TEST(UtilitiesTest, StringListToHTML) {

  EXPECT_EQ(Utilities::StringListToHTML(QStringList() << u"Not found (404)"_s << u"<a href=\"https://example.com\">Log in</a> & retry"_s), u"Not found (404)<br />&lt;a href=&quot;https://example.com&quot;&gt;Log in&lt;/a&gt; &amp; retry<br />"_s);
  EXPECT_TRUE(Utilities::StringListToHTML(QStringList()).isEmpty());

}

// Regression test: only the names in the document were lowercased, so a name not given in lowercase was never found.
TEST(UtilitiesTest, ParseUntilElementCI) {

  const QString xml = u"<ASX version=\"3.0\"><Title>Radio</Title><Entry><Ref href=\"http://example.com/1\"/></Entry><ENTRY/></ASX>"_s;

  QXmlStreamReader reader(xml);
  ASSERT_TRUE(Utilities::ParseUntilElementCI(&reader, u"asx"_s));
  ASSERT_TRUE(Utilities::ParseUntilElementCI(&reader, u"Entry"_s));
  EXPECT_EQ(u"Entry"_s, reader.name().toString());
  ASSERT_TRUE(Utilities::ParseUntilElementCI(&reader, u"REF"_s));
  EXPECT_EQ(u"http://example.com/1"_s, reader.attributes().value(u"href"_s).toString());
  ASSERT_TRUE(Utilities::ParseUntilElementCI(&reader, u"entry"_s));
  EXPECT_EQ(u"ENTRY"_s, reader.name().toString());
  EXPECT_FALSE(Utilities::ParseUntilElementCI(&reader, u"entry"_s));

  // ParseUntilElement() is not case-insensitive.
  QXmlStreamReader reader_case_sensitive(xml);
  EXPECT_FALSE(Utilities::ParseUntilElement(&reader_case_sensitive, u"entry"_s));

}

TEST(UtilitiesTest, TextFromData) {

  // Cyrillic text in windows-1251.
  const QString windows1251_text = Utilities::TextFromData(QByteArray("REM GENRE Punk\r\nREM DATE 2007\r\nPERFORMER \"\xc3\xf0\xe0\xe6\xe4\xe0\xed\xf1\xea\xe0\xff \xce\xe1\xee\xf0\xee\xed\xe0\"\r\nTITLE \"\xc7\xe0\xf7\xe5\xec \xf1\xed\xff\xf2\xf1\xff \xf1\xed\xfb\"\r\nFILE \"\xc3\xf0\xe0\xe6\xe4\xe0\xed\xf1\xea\xe0\xff \xce\xe1\xee\xf0\xee\xed\xe0 - \xc7\xe0\xf7\xe5\xec \xf1\xed\xff\xf2\xf1\xff \xf1\xed\xfb.flac\" WAVE\r\n  TRACK 01 AUDIO\r\n    TITLE \"\xcc\xfb \xe8\xe4\xb8\xec\"\r\n    INDEX 01 00:00:00\r\n"));
  EXPECT_TRUE(windows1251_text.contains(u"PERFORMER \"Гражданская Оборона\""_s));
  EXPECT_TRUE(windows1251_text.contains(u"FILE \"Гражданская Оборона - Зачем снятся сны.flac\" WAVE"_s));
  EXPECT_TRUE(windows1251_text.contains(u"TITLE \"Мы идём\""_s));

  // German text in ISO-8859-1.
  const QString latin1_text = Utilities::TextFromData(QByteArray("PERFORMER \"Die \xc4rzte\"\r\nTITLE \"Ger\xe4usch\"\r\nFILE \"Die \xc4rzte - Ger\xe4usch.flac\" WAVE\r\n  TRACK 01 AUDIO\r\n    TITLE \"Unrockbar\"\r\n  TRACK 02 AUDIO\r\n    TITLE \"Nichts in der Welt\"\r\n  TRACK 03 AUDIO\r\n    TITLE \"Dein Vampyr\"\r\n"));
  EXPECT_TRUE(latin1_text.contains(u"PERFORMER \"Die Ärzte\""_s));
  EXPECT_TRUE(latin1_text.contains(u"TITLE \"Geräusch\""_s));

  // UTF-8 with and without a byte order mark.
  EXPECT_EQ(Utilities::TextFromData(u"TITLE \"Мы идём\""_s.toUtf8()), u"TITLE \"Мы идём\""_s);
  EXPECT_EQ(Utilities::TextFromData(QByteArray("\xef\xbb\xbf") + u"TITLE \"Мы идём\""_s.toUtf8()), u"TITLE \"Мы идём\""_s);

  // UTF-16 without a byte order mark.
  const QString utf16_text = u"PERFORMER \"Гражданская Оборона\"\r\nTITLE \"Мы идём\"\r\n"_s;
  QStringEncoder utf16le_encoder(QStringConverter::Encoding::Utf16LE);
  QStringEncoder utf16be_encoder(QStringConverter::Encoding::Utf16BE);
  const QByteArray utf16le_data = utf16le_encoder.encode(utf16_text);
  const QByteArray utf16be_data = utf16be_encoder.encode(utf16_text);
  EXPECT_EQ(Utilities::TextFromData(utf16le_data), utf16_text);
  EXPECT_EQ(Utilities::TextFromData(utf16be_data), utf16_text);

}

TEST(UtilitiesTest, ParseLRC) {

  { // Empty input clears the lyrics
    const std::optional<Utilities::LRCLines> lrc_lines = Utilities::ParseLRC(QString());
    ASSERT_TRUE(lrc_lines.has_value());
    ASSERT_TRUE(lrc_lines->isEmpty());
  }

  { // Metadata and blank lines are skipped, multiple timestamps are expanded and sorted, fraction widths
    const std::optional<Utilities::LRCLines> lrc_lines = Utilities::ParseLRC(u"[ar:strawberry artist]\r\n[00:01.00]Line one\r\n\n[00:02.50][00:10.25]Chorus\n[00:03.123]Precise\n[00:04.5]Tenths\n[00:05]No fraction"_s);
    ASSERT_TRUE(lrc_lines.has_value());
    ASSERT_EQ(lrc_lines->count(), 6);
    ASSERT_EQ(lrc_lines->at(0).time, 1000U);
    ASSERT_EQ(lrc_lines->at(0).text, u"Line one"_s);
    ASSERT_EQ(lrc_lines->at(1).time, 2500U);
    ASSERT_EQ(lrc_lines->at(1).text, u"Chorus"_s);
    ASSERT_EQ(lrc_lines->at(2).time, 3123U);
    ASSERT_EQ(lrc_lines->at(3).time, 4500U);
    ASSERT_EQ(lrc_lines->at(4).time, 5000U);
    ASSERT_EQ(lrc_lines->at(5).time, 10250U);
    ASSERT_EQ(lrc_lines->at(5).text, u"Chorus"_s);
  }

  { // Whitespace between the timestamps and the text, and at the end of the text, is not part of the text
    const std::optional<Utilities::LRCLines> lrc_lines = Utilities::ParseLRC(u"[00:01.00] Line one \n[00:02.00][00:03.00]\tLine two\n[00:04.00] "_s);
    ASSERT_TRUE(lrc_lines.has_value());
    ASSERT_EQ(lrc_lines->count(), 4);
    ASSERT_EQ(lrc_lines->at(0).text, u"Line one"_s);
    ASSERT_EQ(lrc_lines->at(1).text, u"Line two"_s);
    ASSERT_EQ(lrc_lines->at(2).text, u"Line two"_s);
    ASSERT_TRUE(lrc_lines->at(3).text.isEmpty());
  }

  { // Timestamps separated by whitespace are all parsed, and not kept in the text
    const std::optional<Utilities::LRCLines> lrc_lines = Utilities::ParseLRC(u"[00:01.00] [00:02.00]\t[00:03.00] Chorus"_s);
    ASSERT_TRUE(lrc_lines.has_value());
    ASSERT_EQ(lrc_lines->count(), 3);
    ASSERT_EQ(lrc_lines->at(0).time, 1000u);
    ASSERT_EQ(lrc_lines->at(1).time, 2000u);
    ASSERT_EQ(lrc_lines->at(2).time, 3000u);
    for (const Utilities::LRCLine &lrc_line : *lrc_lines) {
      ASSERT_EQ(lrc_line.text, u"Chorus"_s);
    }
  }

  { // Whitespace and a byte order mark before the timestamps or the metadata are skipped
    const std::optional<Utilities::LRCLines> lrc_lines = Utilities::ParseLRC(u"\uFEFF[ar:strawberry artist]\n  [00:01.00]Indented\n\t[00:02.00]Tab\n\uFEFF[00:03.00]Byte order mark\n  [offset:+0]"_s);
    ASSERT_TRUE(lrc_lines.has_value());
    ASSERT_EQ(lrc_lines->count(), 3);
    ASSERT_EQ(lrc_lines->at(0).time, 1000U);
    ASSERT_EQ(lrc_lines->at(0).text, u"Indented"_s);
    ASSERT_EQ(lrc_lines->at(1).time, 2000U);
    ASSERT_EQ(lrc_lines->at(1).text, u"Tab"_s);
    ASSERT_EQ(lrc_lines->at(2).time, 3000U);
    ASSERT_EQ(lrc_lines->at(2).text, u"Byte order mark"_s);
  }

  { // Lines ending with only CR (classic Mac OS)
    const std::optional<Utilities::LRCLines> lrc_lines = Utilities::ParseLRC(u"[00:01.00]Line one\r[00:02.00]Line two"_s);
    ASSERT_TRUE(lrc_lines.has_value());
    ASSERT_EQ(lrc_lines->count(), 2);
    ASSERT_EQ(lrc_lines->at(0).text, u"Line one"_s);
    ASSERT_EQ(lrc_lines->at(1).time, 2000U);
  }

  { // Offset, lines shifted before the start are clamped to zero
    const std::optional<Utilities::LRCLines> lrc_lines = Utilities::ParseLRC(u"[offset:+500]\n[00:01.00]Line one\n[00:00.20]Line zero"_s);
    ASSERT_TRUE(lrc_lines.has_value());
    ASSERT_EQ(lrc_lines->count(), 2);
    ASSERT_EQ(lrc_lines->at(0).time, 0U);
    ASSERT_EQ(lrc_lines->at(1).time, 500U);
  }

  { // Invalid
    ASSERT_FALSE(Utilities::ParseLRC(u"[00:01.00]Line one\nLine without timestamp"_s).has_value());
    ASSERT_FALSE(Utilities::ParseLRC(u"[00:01.00]Line one\n[Verse 1]"_s).has_value());
    ASSERT_FALSE(Utilities::ParseLRC(u"Just plain lyrics"_s).has_value());
    ASSERT_FALSE(Utilities::ParseLRC(u"[ar:strawberry artist]"_s).has_value());
    ASSERT_FALSE(Utilities::ParseLRC(u"[00:75.00]Invalid seconds"_s).has_value());
    ASSERT_FALSE(Utilities::ParseLRC(u"[99999999:00.00]Too large"_s).has_value());
    ASSERT_FALSE(Utilities::ParseLRC(u"[offset:abc]\n[00:01.00]Invalid offset"_s).has_value());
  }

  { // Expansion of lines with many timestamps is limited
    QString lrc;
    for (int i = 0; i < 1000; ++i) lrc += u"[00:00.00]"_s;
    lrc += QString(2000, u'x');
    ASSERT_FALSE(Utilities::ParseLRC(lrc).has_value());
  }

}

TEST(UtilitiesTest, LRCFilename) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  const QString media_filename = temp_dir.filePath(u"strawberry.song.flac"_s);

  // Without an existing LRC file, the name is the media filename with the extension replaced.
  EXPECT_EQ(temp_dir.filePath(u"strawberry.song.lrc"_s), Utilities::LRCFilename(media_filename));

  // LRC files for other media files are not used.
  {
    QFile other_file(temp_dir.filePath(u"strawberry.lrc"_s));
    ASSERT_TRUE(other_file.open(QIODevice::WriteOnly));
    other_file.close();
  }
  EXPECT_EQ(temp_dir.filePath(u"strawberry.song.lrc"_s), Utilities::LRCFilename(media_filename));

  // An existing LRC file with the extension in any case is reused, so a second LRC file is not created next to it.
  {
    QFile lrc_file(temp_dir.filePath(u"strawberry.song.LrC"_s));
    ASSERT_TRUE(lrc_file.open(QIODevice::WriteOnly));
    lrc_file.close();
  }
  EXPECT_EQ(temp_dir.filePath(u"strawberry.song.LrC"_s), Utilities::LRCFilename(media_filename));

}

// Regression test: the filename for saving a cover kept the "/" of artists like "AC/DC", so the file was in a subdirectory, and the letters which are not ASCII were removed instead of transliterated.
TEST(UtilitiesTest, AlbumCoverFilename) {

  EXPECT_EQ(u"acdc-back-in-black.jpg"_s, CoverUtils::AlbumCoverFilename(u"AC/DC"_s, u"Back in Black"_s, u"jpg"_s));
  EXPECT_EQ(u"ab-cd.jpg"_s, CoverUtils::AlbumCoverFilename(u"A\\B"_s, u"C/D"_s, u"jpg"_s));
  EXPECT_EQ(u"bjork-homogenic.jpg"_s, CoverUtils::AlbumCoverFilename(u"Bj\u00F6rk"_s, u"Homogenic"_s, u"jpg"_s));
  EXPECT_EQ(u"artist-album"_s, CoverUtils::AlbumCoverFilename(u"Artist"_s, u"Album"_s, QString()));
  // Transliterating can make path separators, which are removed too.
  const QString filename = CoverUtils::AlbumCoverFilename(u"Artist"_s, u"Album \u00BD"_s, u"jpg"_s);
  EXPECT_FALSE(filename.contains(u'/')) << filename.toStdString();
  EXPECT_FALSE(filename.contains(u'\\')) << filename.toStdString();

}

// Regression test: IDs from streaming servers must not be able to make the cover cache filename write outside the cache directory.
TEST(UtilitiesTest, CoverFilenameFromId) {

  // IDs used by the servers are kept, so existing cached covers are still found.
  EXPECT_EQ(u"12345"_s, CoverUtils::FilenameFromId(u"12345"_s));
  EXPECT_EQ(u"al-123"_s, CoverUtils::FilenameFromId(u"al-123"_s));
  EXPECT_EQ(u"4uLU6hMCjMI75M1A2tKUQC"_s, CoverUtils::FilenameFromId(u"4uLU6hMCjMI75M1A2tKUQC"_s));
  EXPECT_EQ(u"1280x1280.jpg"_s, CoverUtils::FilenameFromId(u"1280x1280.jpg"_s));
  EXPECT_EQ(QString(), CoverUtils::FilenameFromId(QString()));
  // Only the exact Windows device names are reserved, not names starting with them.
  EXPECT_EQ(u"CONSOLE"_s, CoverUtils::FilenameFromId(u"CONSOLE"_s));
  EXPECT_EQ(u"COM10"_s, CoverUtils::FilenameFromId(u"COM10"_s));
  EXPECT_EQ(u"al-NUL"_s, CoverUtils::FilenameFromId(u"al-NUL"_s));
  // IDs up to 64 characters are kept, longer IDs are hashed, so filenames combining several IDs can't exceed the filename length limit.
  EXPECT_EQ(QString(64, u'a'), CoverUtils::FilenameFromId(QString(64, u'a')));
  EXPECT_EQ(41, CoverUtils::FilenameFromId(QString(65, u'a')).length());
  EXPECT_EQ(41, CoverUtils::FilenameFromId(QString(256, u'a')).length());

  // Anything with path separators, a leading or trailing dot, a newline, or a Windows device name is replaced by a hash, which is the same for the same ID.
  const QStringList unsafe_ids = QStringList() << u"../../../Pictures/x"_s << u".."_s << u".hidden"_s << u"a/b"_s << u"a\\b"_s << u"a b"_s << u"CON"_s << u"nul"_s << u"NUL.jpg"_s << u"com1"_s << u"LPT9.tar.gz"_s << u"abc."_s << u"abc\n"_s;
  for (const QString &id : unsafe_ids) {
    const QString filename = CoverUtils::FilenameFromId(id);
    EXPECT_FALSE(filename.contains(u'/')) << id.toStdString();
    EXPECT_FALSE(filename.contains(u'\\')) << id.toStdString();
    EXPECT_FALSE(filename.startsWith(u'.')) << id.toStdString();
    EXPECT_EQ(41, filename.length()) << id.toStdString();
    EXPECT_TRUE(filename.startsWith(u'+')) << id.toStdString();
    EXPECT_EQ(filename, CoverUtils::FilenameFromId(id));
  }
  EXPECT_NE(CoverUtils::FilenameFromId(u"a/b"_s), CoverUtils::FilenameFromId(u"a\\b"_s));

  // A hash can't be the same as an ID that is used as it is, even when the server uses the hash as an ID.
  const QString hashed_filename = CoverUtils::FilenameFromId(u"a/b"_s);
  const QString hash_as_id = hashed_filename.mid(1);
  EXPECT_EQ(hash_as_id, CoverUtils::FilenameFromId(hash_as_id));
  EXPECT_NE(hashed_filename, CoverUtils::FilenameFromId(hash_as_id));
  EXPECT_NE(hashed_filename, CoverUtils::FilenameFromId(hashed_filename));

  const QString subsonic_filename = CoverUtils::CoverFilenameFromSource(Song::Source::Subsonic, QUrl(), u"Artist"_s, u"Album"_s, -1, u"../../x"_s, u"jpg"_s);
  EXPECT_FALSE(subsonic_filename.contains(u'/'));
  EXPECT_TRUE(subsonic_filename.endsWith(u".jpg"_s));

  EXPECT_EQ(u"12345-1280x1280.jpg"_s, CoverUtils::CoverFilenameFromSource(Song::Source::Tidal, QUrl(u"https://resources.tidal.com/images/a/b/c/1280x1280.jpg"_s), u"Artist"_s, u"Album"_s, -1, u"12345"_s, QString()));
  const QString tidal_filename = CoverUtils::CoverFilenameFromSource(Song::Source::Tidal, QUrl(u"https://example.com/images/..%5C..%5Cx"_s), u"Artist"_s, u"Album"_s, -1, u"12345"_s, u"jpg"_s);
  EXPECT_FALSE(tidal_filename.contains(u'\\'));
  EXPECT_FALSE(tidal_filename.contains(u'/'));

  const QString long_id(256, u'a');
  const QString jellyfin_filename = CoverUtils::CoverFilenameFromSource(Song::Source::Jellyfin, QUrl(u"https://example.com/Items/"_s + long_id + u"/Images/"_s + long_id + u"?tag="_s + long_id), u"Artist"_s, u"Album"_s, -1, long_id, u"jpg"_s);
  EXPECT_LT(jellyfin_filename.length(), 255);

}

// Regression test: the artist and album were hashed without a separator, so artist "AB" with album "C" had the same cover file as artist "A" with album "BC".
TEST(UtilitiesTest, Sha1CoverHashSeparatesArtistAndAlbum) {

  EXPECT_NE(CoverUtils::Sha1CoverHash(u"AB"_s, u"C"_s, -1), CoverUtils::Sha1CoverHash(u"A"_s, u"BC"_s, -1));
  // The case doesn't matter.
  EXPECT_EQ(CoverUtils::Sha1CoverHash(u"Artist"_s, u"Album"_s, -1), CoverUtils::Sha1CoverHash(u"ARTIST"_s, u"album"_s, -1));
  EXPECT_EQ(QByteArray::fromHex("f1a9e0e9b1deb673780ac739d7bdef81a28c6f12"), CoverUtils::Sha1CoverHash(u"Artist"_s, u"Album"_s, -1));

}

TEST(UtilitiesTest, Sha1CoverHashUsesDisc) {

  const QByteArray hash_without_disc = CoverUtils::Sha1CoverHash(u"Artist"_s, u"Album"_s, -1);
  EXPECT_EQ(hash_without_disc, CoverUtils::Sha1CoverHash(u"Artist"_s, u"Album"_s, 0));
  EXPECT_NE(hash_without_disc, CoverUtils::Sha1CoverHash(u"Artist"_s, u"Album"_s, 1));
  EXPECT_NE(CoverUtils::Sha1CoverHash(u"Artist"_s, u"Album"_s, 1), CoverUtils::Sha1CoverHash(u"Artist"_s, u"Album"_s, 2));
  // The disc is separated from the album.
  EXPECT_NE(CoverUtils::Sha1CoverHash(u"Artist"_s, u"Album1"_s, -1), CoverUtils::Sha1CoverHash(u"Artist"_s, u"Album"_s, 1));
  EXPECT_NE(CoverUtils::Sha1CoverHash(u"Artist"_s, u"Album1"_s, 2), CoverUtils::Sha1CoverHash(u"Artist"_s, u"Album"_s, 12));

}

// Regression test: the cover filename from the pattern removed all characters that are not ASCII, so Japanese or Cyrillic names left only "-.jpg", which was the same file for other albums.
// Regression test: the cover was saved in the temporary directory when the directory couldn't be created, and the cover of the song was later removed with it.
TEST(UtilitiesTest, CoverFilePathIsEmptyWhenDirectoryCantBeCreated) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // A directory can't be created below a file.
  const QString filename = temp_dir.filePath(u"file"_s);
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  CoverOptions options;
  options.cover_type = CoverOptions::CoverType::Album;
  options.cover_filename = CoverOptions::CoverFilename::Pattern;
  options.cover_pattern = u"%albumartist-%album"_s;
  options.cover_lowercase = true;

  EXPECT_TRUE(CoverUtils::CoverFilePath(options, Song::Source::Collection, u"Artist"_s, u"Album"_s, -1, QString(), filename + u"/album"_s, QUrl(), u"jpg"_s).isEmpty());
  EXPECT_EQ(temp_dir.filePath(u"album/artist-album.jpg"_s), CoverUtils::CoverFilePath(options, Song::Source::Collection, u"Artist"_s, u"Album"_s, -1, QString(), temp_dir.filePath(u"album"_s), QUrl(), u"jpg"_s));

}

// Regression test: the variables were replaced one after the other, so an artist named "%album" got the album in the cover filename.
TEST(UtilitiesTest, CoverFilePathDoesNotReplaceVariablesInTags) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  CoverOptions options;
  options.cover_type = CoverOptions::CoverType::Album;
  options.cover_filename = CoverOptions::CoverFilename::Pattern;
  options.cover_pattern = u"%albumartist_%album_%artist"_s;
  options.cover_lowercase = false;

  EXPECT_EQ(temp_dir.filePath(u"%album_Title_%album.jpg"_s), CoverUtils::CoverFilePath(options, Song::Source::Collection, u"%album"_s, u"Title"_s, -1, QString(), temp_dir.path(), QUrl(), u"jpg"_s));
  EXPECT_EQ(temp_dir.filePath(u"Artist_%artist_Artist.jpg"_s), CoverUtils::CoverFilePath(options, Song::Source::Collection, u"Artist"_s, u"%artist"_s, -1, QString(), temp_dir.path(), QUrl(), u"jpg"_s));

}

// Regression test: a name starting with a dot gave a hidden cover file, which the collection scan doesn't find, and names reserved on Windows were used.
TEST(UtilitiesTest, CoverFilePathFromPatternIsNotHiddenOrReserved) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  CoverOptions options;
  options.cover_type = CoverOptions::CoverType::Album;
  options.cover_filename = CoverOptions::CoverFilename::Pattern;
  options.cover_lowercase = false;
  options.cover_replace_spaces = false;

  const auto cover_filename = [&options, &temp_dir](const QString &pattern, const QString &artist, const QString &album) {
    options.cover_pattern = pattern;
    return QFileInfo(CoverUtils::CoverFilePath(options, Song::Source::Collection, artist, album, -1, QString(), temp_dir.path(), QUrl(), u"jpg"_s)).fileName();
  };

  EXPECT_EQ(u"And You Will Know Us by the Trail of Dead-Album.jpg"_s, cover_filename(u"%albumartist-%album"_s, u"...And You Will Know Us by the Trail of Dead"_s, u"Album"_s));
  EXPECT_EQ(u"5 The Gray Chapter.jpg"_s, cover_filename(u"%album"_s, u"Slipknot"_s, u" .5: The Gray Chapter"_s));

  // Names reserved on Windows, also in lowercase or with a dot, give the filename from the source instead.
  for (const QString &album : {u"Con"_s, u"aux"_s, u"COM1"_s, u"Nul.Live"_s}) {
    EXPECT_EQ(CoverUtils::CoverFilenameFromSource(Song::Source::Collection, QUrl(), u"Artist"_s, album, -1, QString(), u"jpg"_s), cover_filename(u"%album"_s, u"Artist"_s, album)) << album.toStdString();
  }
  EXPECT_EQ(u"Console.jpg"_s, cover_filename(u"%album"_s, u"Artist"_s, u"Console"_s));

}

// Regression test: the filename could be longer than the 255 bytes most file systems allow, so the cover wasn't saved.
TEST(UtilitiesTest, CoverFilePathFromPatternIsNotTooLong) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  CoverOptions options;
  options.cover_type = CoverOptions::CoverType::Album;
  options.cover_filename = CoverOptions::CoverFilename::Pattern;
  options.cover_pattern = u"%albumartist-%album"_s;
  options.cover_lowercase = true;
  options.cover_replace_spaces = true;

  const auto cover_filename = [&options, &temp_dir](const QString &artist, const QString &album) {
    return QFileInfo(CoverUtils::CoverFilePath(options, Song::Source::Collection, artist, album, -1, QString(), temp_dir.path(), QUrl(), u"jpg"_s)).fileName();
  };

  // The longest filename which is kept as it is.
  const QString artist(130, u'a');
  EXPECT_EQ(artist + u'-' + QString(105, u'b') + u".jpg"_s, cover_filename(artist, QString(105, u'b')));

  const QString filename1 = cover_filename(artist, QString(106, u'b'));
  EXPECT_EQ(240, filename1.length());
  EXPECT_TRUE(filename1.startsWith(artist + u"-bbb"_s)) << filename1.toStdString();
  EXPECT_TRUE(filename1.endsWith(u".jpg"_s)) << filename1.toStdString();
  EXPECT_EQ(filename1, cover_filename(artist, QString(106, u'b')));

  // Albums where only the end of the name is different don't get the same filename.
  const QString filename2 = cover_filename(artist, QString(200, u'b') + u" 1"_s);
  const QString filename3 = cover_filename(artist, QString(200, u'b') + u" 2"_s);
  EXPECT_NE(filename2, filename3);

  // Transliterating makes these names longer.
  const QString filename4 = cover_filename(QString(40, u'中'), QString(40, u'中'));
  EXPECT_EQ(240, filename4.length());

  // The files can be written, also with a zero in front, which is added when the file exists.
  for (const QString &filename : {filename1, filename2, filename3, filename4, QString(u"0"_s + filename1)}) {
    QSaveFile file(temp_dir.filePath(filename));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly)) << file.errorString().toStdString();
    EXPECT_EQ(5, file.write("cover"));
    EXPECT_TRUE(file.commit()) << file.errorString().toStdString();
  }

}

TEST(UtilitiesTest, CoverFilePathFromPatternTransliteratesNames) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  CoverOptions options;
  options.cover_type = CoverOptions::CoverType::Album;
  options.cover_filename = CoverOptions::CoverFilename::Pattern;
  options.cover_pattern = u"%albumartist-%album"_s;
  options.cover_lowercase = true;
  options.cover_replace_spaces = true;

  const auto cover_filename = [&options, &temp_dir](const QString &artist, const QString &album) {
    return QFileInfo(CoverUtils::CoverFilePath(options, Song::Source::Collection, artist, album, -1, QString(), temp_dir.path(), QUrl(), u"jpg"_s)).fileName();
  };

  // ASCII names are kept as they are.
  EXPECT_EQ(u"artist-album.jpg"_s, cover_filename(u"Artist"_s, u"Album"_s));

  // Accented, Cyrillic and Japanese names are transliterated, and not removed.
  EXPECT_EQ(u"bjork-homogenic.jpg"_s, cover_filename(u"Björk"_s, u"Homogénic"_s));
  EXPECT_EQ(u"kino-gruppa-krovi.jpg"_s, cover_filename(u"Кино"_s, u"Группа крови"_s));
  const QString japanese_filename = cover_filename(u"スピッツ"_s, u"ハチミツ"_s);
  EXPECT_NE(u"-.jpg"_s, japanese_filename);
  EXPECT_NE(cover_filename(u"スピッツ"_s, u"インディゴ地平線"_s), japanese_filename);

  // When nothing but the separator is left, the filename from the source is used, so it's not the same for other albums, and it's not a hidden file.
  const QString hash_filename = QString::fromLatin1(CoverUtils::Sha1CoverHash(u"🎵"_s, u"🎶"_s, -1).toHex()) + u".jpg"_s;
  EXPECT_EQ(hash_filename, cover_filename(u"🎵"_s, u"🎶"_s));
  options.cover_pattern = u"%album"_s;
  EXPECT_EQ(QString::fromLatin1(CoverUtils::Sha1CoverHash(u"Artist"_s, u"🎶"_s, -1).toHex()) + u".jpg"_s, cover_filename(u"Artist"_s, u"🎶"_s));

}

TEST(UtilitiesTest, FileMtimeMsec) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  const QString filename = temp_dir.filePath(u"song.lrc"_s);
  // A time with milliseconds, in another time zone than UTC and the local time zone, the milliseconds since the epoch are the same.
  const QDateTime mtime = QDateTime(QDate(2024, 2, 29), QTime(13, 14, 15, 678), QTimeZone(3600 * 5));
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_TRUE(file.setFileTime(mtime, QFileDevice::FileModificationTime));
  }

  EXPECT_EQ(mtime.toMSecsSinceEpoch(), Utilities::FileMtimeMsec(filename));
  EXPECT_EQ(mtime.toMSecsSinceEpoch(), Utilities::FileMtimeMsec(QFileInfo(filename)));

  EXPECT_EQ(0, Utilities::FileMtimeMsec(temp_dir.filePath(u"missing.lrc"_s)));
  EXPECT_EQ(0, Utilities::FileMtimeMsec(QFileInfo(temp_dir.filePath(u"missing.lrc"_s))));
  EXPECT_EQ(0, Utilities::FileMtimeMsec(QString()));

}

TEST(UtilitiesTest, ReadDataFromFile) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  QByteArray data;
  for (int i = 0; i < 100 * 1024; ++i) data.append(static_cast<char>(i % 251));
  const QString filename = temp_dir.filePath(u"file"_s);
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(data.size(), file.write(data));
  }

  EXPECT_EQ(data, Utilities::ReadDataFromFile(filename));
  EXPECT_TRUE(Utilities::ReadDataFromFile(temp_dir.filePath(u"missing"_s)).isEmpty());

#ifdef Q_OS_LINUX
  // A file which can be opened, but not read.
  EXPECT_TRUE(Utilities::ReadDataFromFile(u"/proc/self/mem"_s).isEmpty());
#endif

}

TEST(UtilitiesTest, CopyFileData) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // More than one chunk, and not a whole number of chunks.
  QByteArray data;
  for (int i = 0; i < 200 * 1024; ++i) data.append(static_cast<char>(i % 251));
  const QString source_filename = temp_dir.filePath(u"source"_s);
  {
    QFile source_file(source_filename);
    ASSERT_TRUE(source_file.open(QIODevice::WriteOnly));
    ASSERT_EQ(data.size(), source_file.write(data));
  }

  // The rest of the source is copied, from where it is read, to any file device.
  {
    QFile source_file(source_filename);
    ASSERT_TRUE(source_file.open(QIODevice::ReadOnly));
    ASSERT_TRUE(source_file.seek(10));
    QSaveFile destination_file(temp_dir.filePath(u"destination"_s));
    ASSERT_TRUE(destination_file.open(QIODevice::WriteOnly));
    EXPECT_TRUE(Utilities::CopyFileData(&source_file, &destination_file));
    ASSERT_TRUE(destination_file.commit());
  }
  {
    QFile destination_file(temp_dir.filePath(u"destination"_s));
    ASSERT_TRUE(destination_file.open(QIODevice::ReadOnly));
    EXPECT_EQ(data.mid(10), destination_file.readAll());
  }

  // Writing to a file which is not open for writing fails.
  {
    QFile source_file(source_filename);
    ASSERT_TRUE(source_file.open(QIODevice::ReadOnly));
    QFile destination_file(temp_dir.filePath(u"destination"_s));
    ASSERT_TRUE(destination_file.open(QIODevice::ReadOnly));
    EXPECT_FALSE(Utilities::CopyFileData(&source_file, &destination_file));
  }

}

TEST(UtilitiesTest, IsWindowsReservedFilename) {

  for (const QString &filename : {u"CON"_s, u"prn"_s, u"Aux.txt"_s, u"NUL.tar.gz"_s, u"COM1"_s, u"com9.flac"_s, u"LPT1"_s, u"COM\u00B9"_s, u"lpt\u00B3.m3u"_s}) {
    EXPECT_TRUE(Utilities::IsWindowsReservedFilename(filename)) << filename.toStdString();
  }
  for (const QString &filename : {QString(), u"CONSOLE"_s, u"CON_"_s, u"COM10"_s, u"LPT"_s, u"xCON"_s, u"Nul Live"_s}) {
    EXPECT_FALSE(Utilities::IsWindowsReservedFilename(filename)) << filename.toStdString();
  }

}

TEST(UtilitiesTest, RemoveInvalidFilenamePrefix) {

  EXPECT_EQ(u"hidden"_s, Utilities::RemoveInvalidFilenamePrefix(u".hidden"_s));
  EXPECT_EQ(u"name . "_s, Utilities::RemoveInvalidFilenamePrefix(u" . .. name . "_s));
  EXPECT_EQ(QString(), Utilities::RemoveInvalidFilenamePrefix(u".."_s));
  EXPECT_EQ(u"a.b"_s, Utilities::RemoveInvalidFilenamePrefix(u"a.b"_s));

}

#ifdef Q_OS_WIN32
// Regression test: paths longer than MAX_PATH were opened without the long path prefix, so an existing file was missing, and a directory had no key.
TEST(UtilitiesTest, LongPathsOnWindows) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  QString directory = temp_dir.path();
  while (directory.length() <= 300) {
    directory += u'/' + QString(50, u'a');
  }
  ASSERT_TRUE(QDir().mkpath(directory));
  const QString filename = directory + u"/song.flac"_s;
  const QString other_filename = directory + u"/other.flac"_s;
  for (const QString &path : {filename, other_filename}) {
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  EXPECT_EQ(Utilities::FileIdentity::Same, Utilities::CompareFiles(filename, filename));
  EXPECT_EQ(Utilities::FileIdentity::Different, Utilities::CompareFiles(filename, other_filename));
  EXPECT_FALSE(Utilities::DirectoryKey(directory).isEmpty());
  EXPECT_TRUE(Utilities::IsSameDirectory(directory, directory + u"/."_s));
  EXPECT_TRUE(Utilities::PathIsInsideDirectory(filename, temp_dir.path()));

}
#endif

TEST(UtilitiesTest, PathIsSameOrInsideDirectory) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QDir root(temp_dir.path());
  ASSERT_TRUE(root.mkpath(u"music/artist/album"_s));
  ASSERT_TRUE(root.mkpath(u"other"_s));
  const QString music = root.filePath(u"music"_s);
  const QString album = root.filePath(u"music/artist/album"_s);
  const QString song = root.filePath(u"music/artist/album/song.mp3"_s);
  {
    QFile file(song);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  // Like IsSameDirectory() or PathIsInsideDirectory().
  EXPECT_TRUE(Utilities::PathIsSameOrInsideDirectory(music, music));
  EXPECT_TRUE(Utilities::PathIsSameOrInsideDirectory(root.filePath(u"other/../music/"_s), music));
  EXPECT_TRUE(Utilities::PathIsSameOrInsideDirectory(album, music));
  EXPECT_TRUE(Utilities::PathIsSameOrInsideDirectory(song, music));
  EXPECT_FALSE(Utilities::PathIsSameOrInsideDirectory(music, album));
  EXPECT_FALSE(Utilities::PathIsSameOrInsideDirectory(music, root.filePath(u"other"_s)));
  EXPECT_FALSE(Utilities::PathIsSameOrInsideDirectory(root.filePath(u"music/missing"_s), music));
  EXPECT_FALSE(Utilities::PathIsSameOrInsideDirectory(music, root.filePath(u"missing"_s)));
  // A file is not the same directory as itself.
  EXPECT_FALSE(Utilities::PathIsSameOrInsideDirectory(song, song));

#ifndef Q_OS_WIN32
  // A link to the directory is the directory, a link inside the directory to a directory outside it is not inside it.
  ASSERT_TRUE(QFile::link(music, root.filePath(u"link_to_music"_s)));
  ASSERT_TRUE(QFile::link(root.filePath(u"other"_s), root.filePath(u"music/link_to_other"_s)));
  EXPECT_TRUE(Utilities::PathIsSameOrInsideDirectory(root.filePath(u"link_to_music"_s), music));
  EXPECT_FALSE(Utilities::PathIsSameOrInsideDirectory(root.filePath(u"music/link_to_other"_s), music));
#endif

  // The same as the two functions together.
  for (const QString &path : {music, album, song, root.filePath(u"other"_s), temp_dir.path()}) {
    EXPECT_EQ(Utilities::IsSameDirectory(path, music) || Utilities::PathIsInsideDirectory(path, music), Utilities::PathIsSameOrInsideDirectory(path, music)) << path.toStdString();
  }

}

TEST(UtilitiesTest, PathIsInsideDirectory) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QDir root(temp_dir.path());
  ASSERT_TRUE(root.mkpath(u"music/artist/album"_s));
  ASSERT_TRUE(root.mkpath(u"other"_s));
  const QString music = root.filePath(u"music"_s);
  const QString album = root.filePath(u"music/artist/album"_s);
  const QString song = root.filePath(u"music/artist/album/song.mp3"_s);
  {
    QFile file(song);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  // Files and directories at any depth below the directory are inside it, the directory itself is not.
  EXPECT_TRUE(Utilities::PathIsInsideDirectory(song, music));
  EXPECT_TRUE(Utilities::PathIsInsideDirectory(album, music));
  EXPECT_TRUE(Utilities::PathIsInsideDirectory(song, album));
  EXPECT_TRUE(Utilities::PathIsInsideDirectory(song, temp_dir.path()));
  EXPECT_FALSE(Utilities::PathIsInsideDirectory(music, music));
  EXPECT_FALSE(Utilities::PathIsInsideDirectory(music, album));
  EXPECT_FALSE(Utilities::PathIsInsideDirectory(song, root.filePath(u"other"_s)));
  // The directory is compared as a directory, not by its path.
  EXPECT_TRUE(Utilities::PathIsInsideDirectory(song, root.filePath(u"other/../music/"_s)));

  // Paths or directories which don't exist, and files as the directory, are not inside.
  EXPECT_FALSE(Utilities::PathIsInsideDirectory(root.filePath(u"music/missing.mp3"_s), music));
  EXPECT_FALSE(Utilities::PathIsInsideDirectory(song, root.filePath(u"missing"_s)));
  EXPECT_FALSE(Utilities::PathIsInsideDirectory(song, song));

#ifndef Q_OS_WIN32
  // A link inside the directory to a directory outside it is not inside it, a link outside the directory to a directory inside it is.
  ASSERT_TRUE(QFile::link(root.filePath(u"other"_s), root.filePath(u"music/link_to_other"_s)));
  ASSERT_TRUE(QFile::link(album, root.filePath(u"other/link_to_album"_s)));
  EXPECT_FALSE(Utilities::PathIsInsideDirectory(root.filePath(u"music/link_to_other"_s), music));
  EXPECT_TRUE(Utilities::PathIsInsideDirectory(root.filePath(u"other/link_to_album/song.mp3"_s), music));
  EXPECT_FALSE(Utilities::PathIsInsideDirectory(root.filePath(u"other/link_to_album/song.mp3"_s), root.filePath(u"other"_s)));
  // A link to the directory is the directory.
  ASSERT_TRUE(QFile::link(music, root.filePath(u"link_to_music"_s)));
  EXPECT_TRUE(Utilities::PathIsInsideDirectory(song, root.filePath(u"link_to_music"_s)));
#endif

}

#ifndef Q_OS_WIN32
// Regression test: removing a directory followed the links to directories in it, so the files in the directories they link to were removed too.
// Regression test: on Windows, a read-only file couldn't be removed, so the directory was left with only some of its files removed.
TEST(UtilitiesTest, RemoveRecursiveRemovesReadOnlyFiles) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  const QString directory = temp_dir.filePath(u"album"_s);
  ASSERT_TRUE(QDir().mkpath(directory + u"/cd1"_s));
  for (const QString &filename : {u"/1.flac"_s, u"/cd1/2.flac"_s, u"/cd1/3.flac"_s}) {
    QFile file(directory + filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.close();
  }
  ASSERT_TRUE(QFile::setPermissions(directory + u"/cd1/2.flac"_s, QFileDevice::ReadOwner | QFileDevice::ReadUser));

  QString error;
  EXPECT_TRUE(Utilities::RemoveRecursive(directory, error)) << error.toStdString();
  EXPECT_FALSE(QFileInfo::exists(directory));

}

TEST(UtilitiesTest, RemoveRecursiveDoesNotFollowLinks) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QDir root(temp_dir.path());

  // A directory outside the directory being removed, which a link points to.
  ASSERT_TRUE(root.mkpath(u"outside/subdir"_s));
  const QString outside_file = root.filePath(u"outside/file.txt"_s);
  const QString outside_subdir_file = root.filePath(u"outside/subdir/file.txt"_s);
  for (const QString &filename : {outside_file, outside_subdir_file}) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write("data");
  }

  // The directory being removed, with a file, a subdirectory, a link to the outside directory and a broken link.
  ASSERT_TRUE(root.mkpath(u"remove/subdir"_s));
  {
    QFile file(root.filePath(u"remove/subdir/file.txt"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write("data");
  }
  ASSERT_TRUE(QFile::link(root.filePath(u"outside"_s), root.filePath(u"remove/link"_s)));
  ASSERT_TRUE(QFile::link(root.filePath(u"missing"_s), root.filePath(u"remove/broken_link"_s)));

  QString error;
  EXPECT_TRUE(Utilities::RemoveRecursive(root.filePath(u"remove"_s), error)) << error.toStdString();
  EXPECT_FALSE(QFileInfo::exists(root.filePath(u"remove"_s)));
  EXPECT_TRUE(QFile::exists(outside_file));
  EXPECT_TRUE(QFile::exists(outside_subdir_file));

  // Removing a link to a directory only removes the link.
  ASSERT_TRUE(QFile::link(root.filePath(u"outside"_s), root.filePath(u"link"_s)));
  EXPECT_TRUE(Utilities::RemoveRecursive(root.filePath(u"link"_s), error)) << error.toStdString();
  EXPECT_FALSE(QFileInfo(root.filePath(u"link"_s)).isSymLink());
  EXPECT_TRUE(QFile::exists(outside_file));
  EXPECT_TRUE(QFile::exists(outside_subdir_file));

}

// Regression test: the directory was removed with a path relative to itself, so with a relative path, everything in it was removed, but not the directory.
TEST(UtilitiesTest, RemoveRecursiveWithRelativePath) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"album/cd1"_s)));
  {
    QFile file(temp_dir.filePath(u"album/cd1/1.flac"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  const QString current_path = QDir::currentPath();
  ASSERT_TRUE(QDir::setCurrent(temp_dir.path()));
  const auto restore_current_path = qScopeGuard([&current_path]() { QDir::setCurrent(current_path); });

  QString error;
  EXPECT_TRUE(Utilities::RemoveRecursive(u"album"_s, error)) << error.toStdString();
  EXPECT_FALSE(QFileInfo::exists(temp_dir.filePath(u"album"_s)));

}

// Regression test: when a file in the directory couldn't be removed, only the directory was reported, without the file and the reason.
TEST(UtilitiesTest, RemoveRecursiveReportsTheEntryWhichCouldNotBeRemoved) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  const QString directory = temp_dir.filePath(u"album"_s);
  const QString locked_directory = directory + u"/cd1"_s;
  ASSERT_TRUE(QDir().mkpath(locked_directory));
  const QString filename = locked_directory + u"/1.flac"_s;
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  // A file can't be removed from a directory which isn't writable.
  const QFileDevice::Permissions permissions = QFile::permissions(locked_directory);
  ASSERT_TRUE(QFile::setPermissions(locked_directory, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
  const auto restore_permissions = qScopeGuard([&locked_directory, permissions]() { QFile::setPermissions(locked_directory, permissions); });
  if (QFileInfo(locked_directory).isWritable()) {
    GTEST_SKIP() << "The directory is still writable, for example when running as root.";
  }

  QString reason;
  EXPECT_FALSE(Utilities::RemoveFileAlsoReadOnly(filename, reason));
  EXPECT_FALSE(reason.isEmpty());

  QString error;
  EXPECT_FALSE(Utilities::RemoveRecursive(directory, error));
  EXPECT_TRUE(error.startsWith(QDir::toNativeSeparators(filename) + u": "_s)) << error.toStdString();
  EXPECT_GT(error.size(), filename.size() + 2) << error.toStdString();
  EXPECT_TRUE(QFile::exists(filename));

}

// Regression test: when the file couldn't be removed and it couldn't be checked whether it still exists, like when its directory can't be searched, it was reported as removed.
TEST(UtilitiesTest, RemoveFileAlsoReadOnlyFailsWhenTheFileCantBeChecked) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString locked_directory = temp_dir.filePath(u"locked"_s);
  ASSERT_TRUE(QDir().mkpath(locked_directory));
  const QString filename = locked_directory + u"/1.flac"_s;
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  {
    // Without search permission, the file can't be removed, and lstat() fails with another error than that it doesn't exist.
    const QFileDevice::Permissions permissions = QFile::permissions(locked_directory);
    ASSERT_TRUE(QFile::setPermissions(locked_directory, QFileDevice::ReadOwner));
    const auto restore_permissions = qScopeGuard([&locked_directory, permissions]() { QFile::setPermissions(locked_directory, permissions); });
    if (QFileInfo(locked_directory).isWritable()) {
      GTEST_SKIP() << "The directory is still writable, for example when running as root.";
    }

    QString error;
    EXPECT_FALSE(Utilities::RemoveFileAlsoReadOnly(filename, error));
    EXPECT_FALSE(error.isEmpty());
  }
  EXPECT_TRUE(QFile::exists(filename));

  // Files which don't exist, also in a directory which doesn't exist, or below a file, are gone.
  EXPECT_TRUE(Utilities::RemoveFileAlsoReadOnly(temp_dir.filePath(u"missing.flac"_s)));
  EXPECT_TRUE(Utilities::RemoveFileAlsoReadOnly(temp_dir.filePath(u"missing/1.flac"_s)));
  EXPECT_TRUE(Utilities::RemoveFileAlsoReadOnly(filename + u"/1.flac"_s));

}
#endif

#ifdef Q_OS_LINUX
namespace {

// Locks or unlocks the file or directory like "chattr +i", which needs the CAP_LINUX_IMMUTABLE capability, and a filesystem which supports it.
bool SetImmutable(const QString &filename, const bool immutable) {

  const int fd = ::open(QFile::encodeName(filename).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd == -1) return false;
  int flags = 0;
  bool success = ::ioctl(fd, FS_IOC_GETFLAGS, &flags) == 0;
  if (success) {
    flags = immutable ? (flags | FS_IMMUTABLE_FL) : (flags & ~FS_IMMUTABLE_FL);
    success = ::ioctl(fd, FS_IOC_SETFLAGS, &flags) == 0;
  }
  ::close(fd);
  return success;

}

}  // namespace

// Regression test: a locked file stopped removing the directory with only "Operation not permitted", which doesn't say why, since the permissions allow removing it.
TEST(UtilitiesTest, RemoveRecursiveSaysWhenAFileIsLocked) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QDir root(temp_dir.path());
  ASSERT_TRUE(root.mkpath(u"album/locked"_s));
  const QString filename = root.filePath(u"album/1.flac"_s);
  const QString locked_directory = root.filePath(u"album/locked"_s);
  const QString file_in_locked_directory = root.filePath(u"album/locked/2.flac"_s);
  for (const QString &file : {filename, file_in_locked_directory}) {
    QFile f(file);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
  }

  if (!SetImmutable(filename, true)) {
    GTEST_SKIP() << "Files can't be locked, it needs the CAP_LINUX_IMMUTABLE capability.";
  }
  const QScopeGuard unlock_file([&filename]() { SetImmutable(filename, false); });

  // The locked file is not unlocked, it's kept, and the error says it's locked.
  QString error;
  EXPECT_FALSE(Utilities::RemoveFileAlsoReadOnly(filename, error));
  EXPECT_TRUE(QFile::exists(filename));
  EXPECT_EQ(u"It is locked."_s, error);

  error.clear();
  EXPECT_FALSE(Utilities::RemoveRecursive(root.filePath(u"album"_s), error));
  EXPECT_TRUE(QFile::exists(filename));
  EXPECT_EQ(QDir::toNativeSeparators(filename) + u": It is locked."_s, error);

  // A file in a locked directory can't be removed either, the error says which directory is locked.
  ASSERT_TRUE(SetImmutable(filename, false));
  ASSERT_TRUE(SetImmutable(locked_directory, true));
  const QScopeGuard unlock_directory([&locked_directory]() { SetImmutable(locked_directory, false); });
  error.clear();
  EXPECT_FALSE(Utilities::RemoveFileAlsoReadOnly(file_in_locked_directory, error));
  EXPECT_TRUE(QFile::exists(file_in_locked_directory));
  EXPECT_EQ(u"The directory %1 is locked."_s.arg(QDir::toNativeSeparators(locked_directory)), error);

  // Without the locks, everything is removed.
  ASSERT_TRUE(SetImmutable(locked_directory, false));
  error.clear();
  EXPECT_TRUE(Utilities::RemoveRecursive(root.filePath(u"album"_s), error)) << error.toStdString();

}
#endif

#ifdef Q_OS_WIN32
// Regression test: a read-only file which couldn't be removed, like when another program has it open, was left writable.
TEST(UtilitiesTest, RemoveFileAlsoReadOnlyKeepsReadOnlyFileWhichCouldNotBeRemoved) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.flac"_s);
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }
  const QFileDevice::Permissions read_only_permissions = QFile::permissions(filename) & ~(QFileDevice::WriteOwner | QFileDevice::WriteUser | QFileDevice::WriteGroup | QFileDevice::WriteOther);
  ASSERT_TRUE(QFile::setPermissions(filename, read_only_permissions));
  ASSERT_FALSE(QFileInfo(filename).isWritable());

  {
    // Qt opens files without sharing the deletion, so the file can't be removed while it's open.
    QFile open_file(filename);
    ASSERT_TRUE(open_file.open(QIODevice::ReadOnly));
    QString error;
    EXPECT_FALSE(Utilities::RemoveFileAlsoReadOnly(filename, error));
    EXPECT_FALSE(error.isEmpty());
    EXPECT_TRUE(QFile::exists(filename));
    EXPECT_FALSE(QFileInfo(filename).isWritable());
  }

  // When it's closed, the read-only file is removed.
  EXPECT_TRUE(Utilities::RemoveFileAlsoReadOnly(filename));
  EXPECT_FALSE(QFile::exists(filename));

}

// Regression test: only files were made writable, so a read-only directory, which Explorer makes of a directory with a custom icon, was left after the files in it were removed.
TEST(UtilitiesTest, RemoveRecursiveRemovesReadOnlyDirectories) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QDir root(temp_dir.path());
  ASSERT_TRUE(root.mkpath(u"album/artwork"_s));
  const QString desktop_ini = root.filePath(u"album/artwork/desktop.ini"_s);
  {
    QFile file(desktop_ini);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write("[.ShellClassInfo]\r\n");
  }

  // Like Explorer does for a custom icon, the directory is read-only, and desktop.ini is hidden and a system file.
  const std::wstring native_desktop_ini = QDir::toNativeSeparators(desktop_ini).toStdWString();
  ASSERT_TRUE(::SetFileAttributesW(native_desktop_ini.c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM));
  for (const QString &directory : {root.filePath(u"album/artwork"_s), root.filePath(u"album"_s)}) {
    const std::wstring native_directory = QDir::toNativeSeparators(directory).toStdWString();
    const DWORD attributes = ::GetFileAttributesW(native_directory.c_str());
    ASSERT_NE(INVALID_FILE_ATTRIBUTES, attributes);
    ASSERT_TRUE(::SetFileAttributesW(native_directory.c_str(), attributes | FILE_ATTRIBUTE_READONLY));
  }

  QString error;
  EXPECT_TRUE(Utilities::RemoveRecursive(root.filePath(u"album"_s), error)) << error.toStdString();
  EXPECT_FALSE(QFileInfo::exists(root.filePath(u"album"_s)));

}

// Regression test: shortcuts were removed as links, which doesn't make them writable, so a read-only shortcut stopped removing the directory.
TEST(UtilitiesTest, RemoveRecursiveRemovesReadOnlyShortcuts) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QDir root(temp_dir.path());
  ASSERT_TRUE(root.mkpath(u"album"_s));
  ASSERT_TRUE(root.mkpath(u"other"_s));
  const QString other_filename = root.filePath(u"other/1.flac"_s);
  {
    QFile file(other_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  // On Windows, QFile::link() creates shortcuts, QFileInfo has the type of their targets, so the shortcut to the directory is a directory.
  const QString directory_shortcut = root.filePath(u"album/other.lnk"_s);
  const QString file_shortcut = root.filePath(u"album/1.flac.lnk"_s);
  ASSERT_TRUE(QFile::link(root.filePath(u"other"_s), directory_shortcut));
  ASSERT_TRUE(QFile::link(other_filename, file_shortcut));
  ASSERT_TRUE(QFileInfo(directory_shortcut).isShortcut());
  ASSERT_TRUE(QFileInfo(directory_shortcut).isDir());
  for (const QString &shortcut : {directory_shortcut, file_shortcut}) {
    const std::wstring native_shortcut = QDir::toNativeSeparators(shortcut).toStdWString();
    const DWORD attributes = ::GetFileAttributesW(native_shortcut.c_str());
    ASSERT_NE(INVALID_FILE_ATTRIBUTES, attributes);
    ASSERT_TRUE(::SetFileAttributesW(native_shortcut.c_str(), attributes | FILE_ATTRIBUTE_READONLY));
  }

  QString error;
  EXPECT_TRUE(Utilities::RemoveRecursive(root.filePath(u"album"_s), error)) << error.toStdString();
  EXPECT_FALSE(QFileInfo::exists(root.filePath(u"album"_s)));

  // The shortcuts are not followed, the directory and the file they link to are kept.
  EXPECT_TRUE(QFile::exists(other_filename));

}
#endif

TEST(UtilitiesTest, CDDAUrlFromUnixDevice) {

  const QUrl url = Utilities::CDDAUrlFromDevice(u"/dev/sr0"_s);
  EXPECT_TRUE(url.isValid());
  EXPECT_EQ(u"cdda:///dev/sr0"_s, url.toString());
  EXPECT_EQ(u"/dev/sr0"_s, Utilities::CDDADeviceFromUrlPath(url.path()));
  // Only a path which is a drive is a Windows drive.
  EXPECT_EQ(u"/D:/cdrom"_s, Utilities::CDDADeviceFromUrlPath(u"/D:/cdrom"_s));

}

// Regression test: the Windows device was the host of the URL, which made the URL invalid, with an empty path, so the default drive was used for all drives.
TEST(UtilitiesTest, CDDAUrlFromWindowsDevice) {

  const QUrl url_d = Utilities::CDDAUrlFromDevice(u"\\\\.\\D:"_s);
  EXPECT_TRUE(url_d.isValid());
  EXPECT_EQ(u"cdda:///D:"_s, url_d.toString());
  EXPECT_EQ(u"D:"_s, Utilities::CDDADeviceFromUrlPath(url_d.path()));

  const QUrl url_e = Utilities::CDDAUrlFromDevice(u"\\\\.\\E:"_s);
  EXPECT_NE(url_d, url_e);
  EXPECT_EQ(u"E:"_s, Utilities::CDDADeviceFromUrlPath(url_e.path()));

  EXPECT_EQ(url_d, Utilities::CDDAUrlFromDevice(u"D:"_s));

}

// The URL of a track is the URL of the device with the track number, the device is the path without it, like GstEngine gets it.
TEST(UtilitiesTest, CDDADeviceFromTrackUrl) {

  for (const QString &device : {u"/dev/sr0"_s, u"\\\\.\\D:"_s}) {
    const QUrl device_url = Utilities::CDDAUrlFromDevice(device);
    const QUrl track_url(u"cdda://%1/%2"_s.arg(device_url.path(), QString::number(3)));
    ASSERT_TRUE(track_url.isValid()) << device.toStdString();
    QStringList path = track_url.path().split(u'/');
    EXPECT_EQ(u"3"_s, path.takeLast());
    EXPECT_EQ(Utilities::CDDADeviceFromUrlPath(device_url.path()), Utilities::CDDADeviceFromUrlPath(path.join(u'/')));
  }

}
