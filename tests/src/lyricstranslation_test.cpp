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

#include <optional>

#include <QBuffer>
#include <QByteArray>
#include <QColor>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFont>
#include <QFontComboBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QList>
#include <QMetaObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QSignalSpy>
#include <QTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QScopeGuard>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QUrl>
#include <QUrlQuery>

#include "includes/shared_ptr.h"
#include "constants/contextsettings.h"
#include "constants/lyricssettings.h"
#include "network/networkaccessmanager.h"
#include "settings/settings.h"
#include "core/song.h"
#include "collection/collectionview.h"
#include "context/contextview.h"
#include "covermanager/albumcoverchoicecontroller.h"
#include "lyrics/lyricsproviders.h"
#include "lyrics/lyricstranslationclient.h"
#include "lyrics/lyricstranslationstorage.h"
#include "tagger/taggerclient.h"
#include "utilities/lrcutils.h"
#include "utilities/colorutils.h"
#include "settings/contextsettingspage.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

// Returns the replies in order, and records the requests.
class FakeReply : public QNetworkReply {
 public:
  explicit FakeReply(const QNetworkRequest &network_request, const int http_status_code, const QByteArray &data) {
    setRequest(network_request);
    setUrl(network_request.url());
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, http_status_code);
    if (http_status_code != 200) setError(QNetworkReply::UnknownContentError, u"error"_s);
    buffer_.setData(data);
    buffer_.open(QIODevice::ReadOnly);
    open(QIODevice::ReadOnly);
    QMetaObject::invokeMethod(this, [this]() { setFinished(true); Q_EMIT finished(); }, Qt::QueuedConnection);
  }
  void abort() override {}
  qint64 bytesAvailable() const override { return buffer_.bytesAvailable() + QNetworkReply::bytesAvailable(); }

 protected:
  qint64 readData(char *data, qint64 size) override { return buffer_.read(data, size); }

 private:
  QBuffer buffer_;
};

class FakeNetworkAccessManager : public NetworkAccessManager {
 public:
  struct Request {
    QNetworkRequest network_request;
    QByteArray body;
  };
  QList<Request> requests_;
  QList<QPair<int, QByteArray>> replies_;

 protected:
  QNetworkReply *createRequest(Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    Q_UNUSED(op)
    requests_ << Request{network_request, outgoing_data ? outgoing_data->readAll() : QByteArray()};
    const QPair<int, QByteArray> reply = replies_.isEmpty() ? qMakePair(500, QByteArray()) : replies_.takeFirst();
    return new FakeReply(network_request, reply.first, reply.second);
  }
};

class LyricsTranslationTest : public ::testing::Test {
 protected:
  void SetUp() override {
    RemoveSettings();
    SetTranslation(QLatin1String(LyricsSettings::kTranslationServiceGoogle), u"ru"_s);
  }
  void TearDown() override { RemoveSettings(); }

  static void RemoveSettings() {
    Settings s;
    s.remove(QLatin1String(ContextSettings::kSettingsGroup));
    s.remove(QLatin1String(LyricsSettings::kSettingsGroup));
    LyricsTranslationStorage::ClearCache();
  }

  static void SetTranslation(const QString &service, const QString &language, const QString &deepl_api_key = QString()) {
    Settings s;
    s.beginGroup(LyricsSettings::kSettingsGroup);
    s.setValue(LyricsSettings::kTranslation, true);
    s.setValue(LyricsSettings::kTranslationService, service);
    s.setValue(LyricsSettings::kTranslationLanguage, language);
    s.setValue(LyricsSettings::kTranslationDeepLApiKey, deepl_api_key);
    s.endGroup();
  }

  static void SetStorage(const char *storage) {
    Settings s;
    s.beginGroup(LyricsSettings::kSettingsGroup);
    s.setValue(LyricsSettings::kTranslationStorage, QLatin1String(storage));
    s.endGroup();
  }

  static void SetContextSetting(const char *key, const QVariant &value) {
    Settings s;
    s.beginGroup(ContextSettings::kSettingsGroup);
    s.setValue(key, value);
    s.endGroup();
  }

  // Translates the lines and returns the arguments of the finished signal.
  static QList<QVariant> Translate(LyricsTranslationClient &client, const QStringList &lines) {
    LyricsTranslationStorage::Lyrics lyrics;
    lyrics.lines = lines;
    return Translate(client, lyrics);
  }

  static QList<QVariant> Translate(LyricsTranslationClient &client, const LyricsTranslationStorage::Lyrics &lyrics) {
    QSignalSpy spy(&client, &LyricsTranslationClient::TranslationFinished);
    const quint64 id = client.Translate(lyrics);
    if (spy.isEmpty()) spy.wait(5000);
    if (spy.count() != 1) return QList<QVariant>() << id << QStringList() << u"No signal"_s;
    EXPECT_EQ(id, spy.first().first().toULongLong());
    return spy.first();
  }

  SharedPtr<FakeNetworkAccessManager> network_ = make_shared<FakeNetworkAccessManager>();
};

// The translations are matched to the lines, repeated lines are only sent once, and lines without text or already in the language have no translation.
TEST_F(LyricsTranslationTest, GoogleTranslatesLines) {

  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет & пока","en"],["Да","ru"]])"));
  LyricsTranslationClient client(network_);
  const QStringList lines = {u"Hello & bye"_s, QString(), u"\u266a"_s, u"Да"_s, u"Hello & bye"_s};
  const QList<QVariant> result = Translate(client, lines);
  EXPECT_EQ(QString(), result.at(2).toString());
  EXPECT_EQ(QStringList() << u"Привет & пока"_s << QString() << QString() << QString() << u"Привет & пока"_s, result.at(1).toStringList());

  ASSERT_EQ(1, network_->requests_.size());
  const QUrl url = network_->requests_.first().network_request.url();
  EXPECT_EQ(u"translate.googleapis.com"_s, url.host());
  EXPECT_EQ(u"ru"_s, QUrlQuery(url).queryItemValue(u"tl"_s));
  EXPECT_FALSE(network_->requests_.first().network_request.hasRawHeader("Authorization"));
  EXPECT_EQ(QStringList() << u"Hello & bye"_s << u"Да"_s, QUrlQuery(QString::fromUtf8(network_->requests_.first().body)).allQueryItemValues(u"q"_s, QUrl::FullyDecoded));

  // The same lyrics are not requested again.
  EXPECT_EQ(result.at(1), Translate(client, lines).at(1));
  EXPECT_EQ(1, network_->requests_.size());

}

TEST_F(LyricsTranslationTest, DeepLUsesApiKeyAndSplitsRequests) {

  SetTranslation(QLatin1String(LyricsSettings::kTranslationServiceDeepL), u"en-US"_s, u"test:fx"_s);

  QStringList lines;
  QJsonArray first_translations;
  for (int i = 0; i < 51; ++i) {
    lines << u"Zeile %1"_s.arg(i);
    if (i < 50) first_translations << QJsonObject{{u"detected_source_language"_s, u"DE"_s}, {u"text"_s, u"Line %1"_s.arg(i)}};
  }
  network_->replies_ << qMakePair(200, QJsonDocument(QJsonObject{{u"translations"_s, first_translations}}).toJson());
  // The last line is already English.
  network_->replies_ << qMakePair(200, QByteArray(R"({"translations":[{"detected_source_language":"EN","text":"Rephrased"}]})"));

  LyricsTranslationClient client(network_);
  const QList<QVariant> result = Translate(client, lines);
  EXPECT_EQ(QString(), result.at(2).toString());
  const QStringList translated_lines = result.at(1).toStringList();
  ASSERT_EQ(51, translated_lines.size());
  EXPECT_EQ(u"Line 49"_s, translated_lines.at(49));
  EXPECT_EQ(QString(), translated_lines.at(50));

  ASSERT_EQ(2, network_->requests_.size());
  EXPECT_EQ(u"api-free.deepl.com"_s, network_->requests_.first().network_request.url().host());
  EXPECT_EQ(QByteArray("DeepL-Auth-Key test:fx"), network_->requests_.first().network_request.rawHeader("Authorization"));
  const QJsonObject json_object = QJsonDocument::fromJson(network_->requests_.first().body).object();
  EXPECT_EQ(u"EN-US"_s, json_object[u"target_lang"_s].toString());
  EXPECT_EQ(50, json_object[u"text"_s].toArray().size());
  EXPECT_EQ(u"api.deepl.com"_s, LyricsTranslationClient::DeepLUrl(u"test"_s).host());

}

TEST_F(LyricsTranslationTest, Errors) {

  SetTranslation(QLatin1String(LyricsSettings::kTranslationServiceDeepL), u"ru"_s);
  LyricsTranslationClient client(network_);
  EXPECT_EQ(u"The DeepL API key is missing"_s, Translate(client, QStringList() << u"Hello"_s).at(2).toString());
  EXPECT_TRUE(network_->requests_.isEmpty());

  SetTranslation(QLatin1String(LyricsSettings::kTranslationServiceDeepL), u"ru"_s, u"test"_s);
  EXPECT_TRUE(client.ReloadSettings());
  EXPECT_FALSE(client.ReloadSettings());
  network_->replies_ << qMakePair(403, QByteArray()) << qMakePair(456, QByteArray()) << qMakePair(200, QByteArray("{}"));
  EXPECT_EQ(u"The DeepL API key is invalid"_s, Translate(client, QStringList() << u"Hello"_s).at(2).toString());
  EXPECT_EQ(u"The DeepL character limit has been reached"_s, Translate(client, QStringList() << u"Hello"_s).at(2).toString());
  EXPECT_EQ(u"Received an invalid reply"_s, Translate(client, QStringList() << u"Hello"_s).at(2).toString());

}

TEST_F(LyricsTranslationTest, TextOfTranslation) {

  LyricsTranslationStorage::Lyrics lyrics;
  lyrics.lines = QStringList() << u"Hello"_s << QString() << u"[Chorus]"_s << u"Мир"_s << QString();
  LyricsTranslationStorage::Translation translation;
  translation.service = u"google"_s;
  translation.language = u"ru"_s;
  translation.source_language = u"en"_s;
  translation.lines = QStringList() << u"Привет"_s << QString() << u"[Припев]"_s << QString() << QString();

  for (const bool synced : {false, true}) {
    if (synced) lyrics.times = QList<uint>() << 1230 << 2000 << 3000 << 61500 << 6000000;
    const QString text = LyricsTranslationStorage::ToText(lyrics, translation);
    // Other players read it as synchronized lyrics.
    const std::optional<Utilities::LRCLines> lrc_lines = Utilities::ParseLRC(text);
    EXPECT_EQ(synced, lrc_lines.has_value());
    if (synced) {
      EXPECT_EQ(5, lrc_lines->size());
      EXPECT_EQ(61500U, lrc_lines->at(3).time);
      EXPECT_EQ(u"Мир"_s, lrc_lines->at(3).text);
    }
    // Line endings can be changed by an editor, and tags can remove empty lines at the end.
    for (QString changed_text : {text, QString(text).replace(u"\n"_s, u"\r\n"_s), text.trimmed()}) {
      const std::optional<LyricsTranslationStorage::Translation> result = LyricsTranslationStorage::FromText(changed_text, lyrics, u"google"_s, u"ru"_s);
      ASSERT_TRUE(result.has_value());
      EXPECT_EQ(translation.lines, result->lines);
      EXPECT_EQ(u"en"_s, result->source_language);
    }
    EXPECT_FALSE(LyricsTranslationStorage::FromText(text, lyrics, u"deepl"_s, u"ru"_s));
    EXPECT_FALSE(LyricsTranslationStorage::FromText(text, lyrics, u"google"_s, u"de"_s));
    LyricsTranslationStorage::Lyrics other_lyrics = lyrics;
    other_lyrics.lines[0] = u"Changed"_s;
    EXPECT_FALSE(LyricsTranslationStorage::FromText(text, other_lyrics, u"google"_s, u"ru"_s));
  }

}

// The translation is still there after a restart, also when the language is ignored and not ignored again.
TEST_F(LyricsTranslationTest, SavedInCache) {

  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"]])"));
  EXPECT_EQ(QStringList() << u"Привет"_s, Translate(*make_shared<LyricsTranslationClient>(network_), QStringList() << u"Hello"_s).at(1).toStringList());
  EXPECT_GT(LyricsTranslationStorage::CacheSize(), 0);

  LyricsTranslationClient client(network_);
  EXPECT_EQ(QStringList() << u"Привет"_s, Translate(client, QStringList() << u"Hello"_s).at(1).toStringList());
  {
    Settings s;
    s.beginGroup(LyricsSettings::kSettingsGroup);
    s.setValue(LyricsSettings::kTranslationIgnoredLanguages, QStringList() << u"en"_s);
    s.endGroup();
  }
  client.ReloadSettings();
  EXPECT_EQ(QStringList() << QString(), Translate(client, QStringList() << u"Hello"_s).at(1).toStringList());
  EXPECT_EQ(1, network_->requests_.size());

  // Errors are not saved.
  EXPECT_FALSE(Translate(client, QStringList() << u"World"_s).at(2).toString().isEmpty());
  EXPECT_FALSE(Translate(client, QStringList() << u"World"_s).at(2).toString().isEmpty());
  EXPECT_EQ(3, network_->requests_.size());

}

TEST_F(LyricsTranslationTest, NotSaved) {

  SetStorage(LyricsSettings::kTranslationStorageNone);
  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"]])"));
  (void)Translate(*make_shared<LyricsTranslationClient>(network_), QStringList() << u"Hello"_s);
  EXPECT_EQ(0, LyricsTranslationStorage::CacheSize());

}

TEST_F(LyricsTranslationTest, CacheSizeIsLimited) {

  LyricsTranslationStorage storage(SharedPtr<TaggerClient>{});
  storage.SetType(LyricsTranslationStorage::Type::Cache, 1000);
  for (int i = 0; i < 20; ++i) {
    LyricsTranslationStorage::Lyrics lyrics;
    lyrics.lines << u"Hello %1"_s.arg(i);
    storage.Save(lyrics, LyricsTranslationStorage::Translation{u"google"_s, u"ru"_s, u"en"_s, QStringList() << u"Привет"_s}, false);
  }
  EXPECT_GT(LyricsTranslationStorage::CacheSize(), 0);
  EXPECT_LE(LyricsTranslationStorage::CacheSize(), 1000);

}

TEST_F(LyricsTranslationTest, SavedInLrcFile) {

  QTemporaryDir dir;
  LyricsTranslationStorage::Lyrics lyrics;
  lyrics.lines << u"Hello"_s;
  lyrics.times << 1000;
  lyrics.filename = dir.filePath(u"My. Song.flac"_s);
  const QString lrc_filename = dir.filePath(u"My. Song.ru.lrc"_s);

  // The translation in the cache is moved when the setting is changed.
  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"]])"));
  LyricsTranslationClient client(network_);
  (void)Translate(client, lyrics);
  EXPECT_FALSE(QFile::exists(lrc_filename));
  SetStorage(LyricsSettings::kTranslationStorageLrc);
  client.ReloadSettings();
  EXPECT_EQ(QStringList() << u"Привет"_s, Translate(client, lyrics).at(1).toStringList());
  EXPECT_TRUE(QFile::exists(lrc_filename));

  // It's read from the file.
  LyricsTranslationStorage::ClearCache();
  EXPECT_EQ(QStringList() << u"Привет"_s, Translate(*make_shared<LyricsTranslationClient>(network_), lyrics).at(1).toStringList());
  EXPECT_EQ(1, network_->requests_.size());
  EXPECT_EQ(0, LyricsTranslationStorage::CacheSize());

  // A file from somewhere else is not replaced, the translation is saved in the cache then.
  QFile file(lrc_filename);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.write("[00:01.00]Mine");
  file.close();
  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"]])"));
  (void)Translate(*make_shared<LyricsTranslationClient>(network_), lyrics);
  EXPECT_EQ(2, network_->requests_.size());
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  EXPECT_EQ(QByteArray("[00:01.00]Mine"), file.readAll());
  EXPECT_GT(LyricsTranslationStorage::CacheSize(), 0);

}

// The translation is written to each file type, but not while the file is playing, and the lyrics and the other tags are kept.
TEST_F(LyricsTranslationTest, SavedInTags) {

  SetStorage(LyricsSettings::kTranslationStorageTags);
  QThread thread;
  SharedPtr<TaggerClient> tagger_client = make_shared<TaggerClient>();
  tagger_client->moveToThread(&thread);
  thread.start();
  const QScopeGuard stop_thread([&thread]() { thread.quit(); thread.wait(); });

  QTemporaryDir dir;
  QStringList files = QDir(u":/audio"_s).entryList(QStringList() << u"strawberry.*"_s);
#ifndef HAVE_TAGLIB_DSFFILE
  files.removeAll(u"strawberry.dsf"_s);
#endif
#ifndef HAVE_TAGLIB_DSDIFFFILE
  files.removeAll(u"strawberry.dff"_s);
#endif
  ASSERT_GE(files.size(), 10);
  for (const QString &name : files) {
    SCOPED_TRACE(name.toStdString());
    const QString filename = dir.filePath(name);
    ASSERT_TRUE(QFile::copy(u":/audio/"_s + name, filename));
    QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner);
    Song song;
    ASSERT_TRUE(tagger_client->ReadFileBlocking(filename, song).success());
    song.set_title(u"Title"_s);
    song.set_lyrics(u"Hello\nWorld"_s);
    song.set_lyrics_storage_type(Song::StorageType::Tag);
    ASSERT_TRUE(tagger_client->WriteFileBlocking(filename, song).success());
    Song song_before;
    ASSERT_TRUE(tagger_client->ReadFileBlocking(filename, song_before).success());

    LyricsTranslationStorage::Lyrics lyrics;
    lyrics.lines << u"Hello"_s << u"World"_s;
    lyrics.filename = filename;
    LyricsTranslationStorage::ClearCache();
    network_->requests_.clear();
    network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"],["Мир","en"]])"));
    LyricsTranslationClient client(network_, tagger_client);
    client.SetPlayingFile(filename);
    (void)Translate(client, lyrics);
    QTest::qWait(20);
    QString text;
    ASSERT_TRUE(tagger_client->LoadSongLyricsTranslationBlocking(filename, text).success());
    EXPECT_TRUE(text.isEmpty());

    // The file can still be fading out when it's not the playing file anymore, only tested for one file since it's tried again later.
    bool in_use = name == files.first();
    client.SetFileInUseCallback([&in_use](const QString &) { return in_use; });
    client.SetPlayingFile(QString());
    if (in_use) {
      QTest::qWait(20);
      ASSERT_TRUE(tagger_client->LoadSongLyricsTranslationBlocking(filename, text).success());
      EXPECT_TRUE(text.isEmpty());
      in_use = false;
    }
    EXPECT_TRUE(QTest::qWaitFor([&tagger_client, &filename, &text]() { (void)tagger_client->LoadSongLyricsTranslationBlocking(filename, text); return !text.isEmpty(); }));

    // It's read from the tags without the cache.
    LyricsTranslationStorage::ClearCache();
    EXPECT_EQ(QStringList() << u"Привет"_s << u"Мир"_s, Translate(*make_shared<LyricsTranslationClient>(network_, tagger_client), lyrics).at(1).toStringList());
    EXPECT_EQ(1, network_->requests_.size());

    Song song_after;
    ASSERT_TRUE(tagger_client->ReadFileBlocking(filename, song_after).success());
    EXPECT_EQ(u"Title"_s, song_after.title());
    EXPECT_EQ(song_before.lyrics(), song_after.lyrics());
    EXPECT_EQ(song_before.synced_lyrics(), song_after.synced_lyrics());
    EXPECT_EQ(song_before.length_nanosec(), song_after.length_nanosec());

    // Saving other tags keeps the translation.
    song_after.set_title(u"New title"_s);
    ASSERT_TRUE(tagger_client->WriteFileBlocking(filename, song_after).success());
    QString text_after;
    ASSERT_TRUE(tagger_client->LoadSongLyricsTranslationBlocking(filename, text_after).success());
    EXPECT_EQ(text, text_after);
  }

}

// Songs with the same lyrics are only translated once, but the translation is saved for each of them.
TEST_F(LyricsTranslationTest, ReusedTranslationIsSavedForEachSong) {

  SetStorage(LyricsSettings::kTranslationStorageLrc);
  QTemporaryDir dir;
  LyricsTranslationStorage::Lyrics lyrics;
  lyrics.lines << u"Hello"_s;
  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"]])"));
  LyricsTranslationClient client(network_);
  for (const QString &name : {u"First"_s, u"Second"_s}) {
    lyrics.filename = dir.filePath(name + u".flac"_s);
    EXPECT_EQ(QStringList() << u"Привет"_s, Translate(client, lyrics).at(1).toStringList());
    EXPECT_TRUE(QFile::exists(dir.filePath(name + u".ru.lrc"_s)));
  }
  EXPECT_EQ(1, network_->requests_.size());

}

// Tags which are not written yet are dropped when the translation is turned off.
TEST_F(LyricsTranslationTest, TurnedOffBeforeTagsAreWritten) {

  SetStorage(LyricsSettings::kTranslationStorageTags);
  QTemporaryDir dir;
  LyricsTranslationStorage::Lyrics lyrics;
  lyrics.lines << u"Hello"_s;
  lyrics.filename = dir.filePath(u"strawberry.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, lyrics.filename));
  QFile::setPermissions(lyrics.filename, QFile::ReadOwner | QFile::WriteOwner);

  QThread thread;
  SharedPtr<TaggerClient> tagger_client = make_shared<TaggerClient>();
  tagger_client->moveToThread(&thread);
  thread.start();
  const QScopeGuard stop_thread([&thread]() { thread.quit(); thread.wait(); });

  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"]])"));
  LyricsTranslationClient client(network_, tagger_client);
  client.SetPlayingFile(lyrics.filename);
  (void)Translate(client, lyrics);
  {
    Settings s;
    s.beginGroup(LyricsSettings::kSettingsGroup);
    s.setValue(LyricsSettings::kTranslation, false);
    s.endGroup();
  }
  client.ReloadSettings();
  client.SetPlayingFile(QString());
  QTest::qWait(100);
  QString text;
  ASSERT_TRUE(tagger_client->LoadSongLyricsTranslationBlocking(lyrics.filename, text).success());
  EXPECT_TRUE(text.isEmpty());

}

// A file which is played again before its queued tags are written is written later.
TEST_F(LyricsTranslationTest, PlayedAgainBeforeTagsAreWritten) {

  SetStorage(LyricsSettings::kTranslationStorageTags);
  QTemporaryDir dir;
  LyricsTranslationStorage::Lyrics lyrics;
  lyrics.lines << u"Hello"_s;
  lyrics.filename = dir.filePath(u"strawberry.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, lyrics.filename));
  QFile::setPermissions(lyrics.filename, QFile::ReadOwner | QFile::WriteOwner);

  // The requests are processed when the thread is started.
  QThread thread;
  SharedPtr<TaggerClient> tagger_client = make_shared<TaggerClient>();
  tagger_client->moveToThread(&thread);
  const QScopeGuard stop_thread([&thread]() { thread.quit(); thread.wait(); });

  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"]])"));
  LyricsTranslationClient client(network_, tagger_client);
  client.SetPlayingFile(lyrics.filename);
  (void)Translate(client, lyrics);
  client.SetPlayingFile(QString());
  client.SetPlayingFile(lyrics.filename);
  thread.start();
  QTest::qWait(100);
  QString text;
  ASSERT_TRUE(tagger_client->LoadSongLyricsTranslationBlocking(lyrics.filename, text).success());
  EXPECT_TRUE(text.isEmpty());

  client.SetPlayingFile(QString());
  EXPECT_TRUE(QTest::qWaitFor([&tagger_client, &lyrics, &text]() { (void)tagger_client->LoadSongLyricsTranslationBlocking(lyrics.filename, text); return !text.isEmpty(); }));

}

// A file which is played again, and is fading out when it's the turn of its queued tags, is written later.
TEST_F(LyricsTranslationTest, FadingOutWhenQueuedTagsAreWritten) {

  SetStorage(LyricsSettings::kTranslationStorageTags);
  QTemporaryDir dir;
  LyricsTranslationStorage::Lyrics lyrics;
  lyrics.lines << u"Hello"_s;
  lyrics.filename = dir.filePath(u"strawberry.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, lyrics.filename));
  QFile::setPermissions(lyrics.filename, QFile::ReadOwner | QFile::WriteOwner);

  // The requests are processed when the thread is started.
  QThread thread;
  SharedPtr<TaggerClient> tagger_client = make_shared<TaggerClient>();
  tagger_client->moveToThread(&thread);
  const QScopeGuard stop_thread([&thread]() { thread.quit(); thread.wait(); });

  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"]])"));
  LyricsTranslationClient client(network_, tagger_client);
  bool in_use = false;
  client.SetFileInUseCallback([&in_use, &lyrics](const QString &filename) { return in_use && filename == lyrics.filename; });
  client.SetPlayingFile(lyrics.filename);
  (void)Translate(client, lyrics);
  client.SetPlayingFile(QString());
  client.SetPlayingFile(lyrics.filename);
  in_use = true;
  client.SetPlayingFile(dir.filePath(u"other.flac"_s));
  thread.start();
  QTest::qWait(100);
  QString text;
  ASSERT_TRUE(tagger_client->LoadSongLyricsTranslationBlocking(lyrics.filename, text).success());
  EXPECT_TRUE(text.isEmpty());

  in_use = false;
  EXPECT_TRUE(QTest::qWaitFor([&tagger_client, &lyrics, &text]() { (void)tagger_client->LoadSongLyricsTranslationBlocking(lyrics.filename, text); return !text.isEmpty(); }));

}

class ContextViewTranslationTest : public LyricsTranslationTest {
 protected:
  void CreateView() {
    context_view_ = make_shared<ContextView>();
    context_view_->Init(&collectionview_, &album_cover_choice_controller_, SharedPtr<Player>(), make_shared<LyricsProviders>(), network_, SharedPtr<TaggerClient>());
    context_view_->resize(400, 600);
    context_view_->show();
  }

  static Song SongWithLyrics(const QString &lyrics, const QString &synced_lyrics) {
    Song song(Song::Source::LocalFile);
    song.set_url(QUrl(u"file:///song.flac"_s));
    song.set_valid(true);
    song.set_lyrics(lyrics);
    song.set_synced_lyrics(synced_lyrics);
    return song;
  }

  QTextEdit *LyricsEdit() const {
    const QList<QTextEdit*> textedits = context_view_->findChildren<QTextEdit*>();
    for (QTextEdit *textedit : textedits) {
      if (textedit->toPlainText().contains(u"Hello"_s)) return textedit;
    }
    return nullptr;
  }

  QString LyricsText() const {
    const QTextEdit *textedit = LyricsEdit();
    return textedit ? textedit->toPlainText() : QString();
  }

  // The format of the first character of the text in the lyrics.
  QTextCharFormat FormatOf(const QString &text) const {
    QTextCursor cursor = LyricsEdit()->document()->find(text);
    EXPECT_FALSE(cursor.isNull());
    cursor.setPosition(cursor.selectionStart() + 1);
    return cursor.charFormat();
  }

  CollectionView collectionview_;
  AlbumCoverChoiceController album_cover_choice_controller_;
  SharedPtr<ContextView> context_view_;
};

TEST_F(ContextViewTranslationTest, TranslationIsBelowEachPlainLine) {

  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"],["Мир","en"]])"));
  CreateView();
  context_view_->SongChanged(SongWithLyrics(u"Hello\r\n\r\nWorld"_s, QString()));
  EXPECT_EQ(u"Hello\n\nWorld"_s, LyricsText());
  EXPECT_TRUE(QTest::qWaitFor([this]() { return LyricsText() == u"Hello\nПривет\n\nWorld\nМир"_s; }));

  // Reloading unchanged settings keeps the translation without requesting it again.
  context_view_->ReloadSettings();
  EXPECT_EQ(u"Hello\nПривет\n\nWorld\nМир"_s, LyricsText());
  EXPECT_EQ(1, network_->requests_.size());

  Settings s;
  s.beginGroup(LyricsSettings::kSettingsGroup);
  s.setValue(LyricsSettings::kTranslation, false);
  s.endGroup();
  context_view_->ReloadSettings();
  EXPECT_EQ(u"Hello\n\nWorld"_s, LyricsText());

}

// The currently playing line and the translation have their own styles, and the other lines have the style of the lyrics.
TEST_F(ContextViewTranslationTest, StylesOfSyncedLyrics) {

  SetContextSetting(ContextSettings::kSyncedLyricsCustomFont, true);
  SetContextSetting(ContextSettings::kSyncedLyricsFont, u"Monospace"_s);
  SetContextSetting(ContextSettings::kSyncedLyricsFontSize, 20.0);
  SetContextSetting(ContextSettings::kSyncedLyricsUnderline, true);
  SetContextSetting(ContextSettings::kTranslatedLyricsCustomFont, true);
  SetContextSetting(ContextSettings::kTranslatedLyricsFont, u"Serif"_s);
  SetContextSetting(ContextSettings::kTranslatedLyricsFontSize, 7.0);
  SetContextSetting(ContextSettings::kTranslatedLyricsSystemColor, false);
  SetContextSetting(ContextSettings::kTranslatedLyricsColor, QColor(Qt::red));

  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"],["Мир","en"]])"));
  CreateView();
  // Without a player the position is 0, so the first line is playing.
  context_view_->SongChanged(SongWithLyrics(QString(), u"[00:00.00]Hello\n[00:10.00]World"_s));
  ASSERT_TRUE(QTest::qWaitFor([this]() { return LyricsText() == u"Hello\nПривет\nWorld\nМир"_s; }));
  // The translation is in the block of its line.
  EXPECT_EQ(2, LyricsEdit()->document()->blockCount());

  const auto expect_translation_style = [this](const QString &text) {
    const QTextCharFormat char_format = FormatOf(text);
    EXPECT_EQ(QStringList() << u"Serif"_s, char_format.fontFamilies().toStringList());
    EXPECT_EQ(7.0, char_format.fontPointSize());
    EXPECT_TRUE(char_format.fontItalic());
    EXPECT_EQ(QColor(Qt::red), char_format.foreground().color());
  };
  const auto expect_playing_style = [this](const QString &text, const bool playing) {
    const QTextCharFormat char_format = FormatOf(text);
    EXPECT_EQ(playing ? 20.0 : 0.0, char_format.fontPointSize());
    EXPECT_EQ(playing, char_format.fontUnderline());
    EXPECT_EQ(playing, char_format.fontWeight() == QFont::Bold);
    EXPECT_FALSE(char_format.hasProperty(QTextFormat::ForegroundBrush));
  };
  expect_playing_style(u"Hello"_s, true);
  expect_playing_style(u"World"_s, false);
  expect_translation_style(u"Привет"_s);
  expect_translation_style(u"Мир"_s);

  context_view_->Seeked(11000000);
  expect_playing_style(u"Hello"_s, false);
  expect_playing_style(u"World"_s, true);
  expect_translation_style(u"Привет"_s);
  expect_translation_style(u"Мир"_s);

  // Changing the style applies to the shown translation.
  SetContextSetting(ContextSettings::kTranslatedLyricsFontSize, 9.0);
  context_view_->ReloadSettings();
  EXPECT_EQ(9.0, FormatOf(u"Мир"_s).fontPointSize());
  EXPECT_EQ(1, network_->requests_.size());

}

// A translation which is turned on while the lyrics are shown is added to them.
TEST_F(ContextViewTranslationTest, TurnedOnWhileSyncedLyricsAreShown) {

  SetContextSetting(ContextSettings::kSyncedLyrics, true);
  {
    Settings s;
    s.remove(QLatin1String(LyricsSettings::kSettingsGroup));
  }
  CreateView();
  context_view_->SongChanged(SongWithLyrics(QString(), u"[00:00.00]Hello"_s));
  EXPECT_EQ(u"Hello"_s, LyricsText());
  EXPECT_TRUE(network_->requests_.isEmpty());

  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"]])"));
  SetTranslation(QLatin1String(LyricsSettings::kTranslationServiceGoogle), u"ru"_s);
  context_view_->ReloadSettings();
  EXPECT_TRUE(QTest::qWaitFor([this]() { return LyricsText() == u"Hello\nПривет"_s; }));

}

// The translation of the previous song is not added to the lyrics of the next song.
TEST_F(ContextViewTranslationTest, SongChangedWhileTranslating) {

  network_->replies_ << qMakePair(200, QByteArray(R"([["Первая","en"]])")) << qMakePair(200, QByteArray(R"([["Вторая","en"]])"));
  CreateView();
  context_view_->SongChanged(SongWithLyrics(u"Hello first"_s, QString()));
  context_view_->SongChanged(SongWithLyrics(u"Hello second"_s, QString()));
  EXPECT_TRUE(QTest::qWaitFor([this]() { return LyricsText() == u"Hello second\nВторая"_s; }));

}

// The translation is saved for each song, also when the next song has the same lyrics.
TEST_F(ContextViewTranslationTest, NextSongHasSameLyrics) {

  SetContextSetting(ContextSettings::kSyncedLyrics, true);
  SetStorage(LyricsSettings::kTranslationStorageLrc);
  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"]])"));
  CreateView();
  QTemporaryDir dir;
  for (const QString &name : {u"First"_s, u"Second"_s}) {
    Song song = SongWithLyrics(QString(), u"[00:00.00]Hello"_s);
    song.set_url(QUrl::fromLocalFile(dir.filePath(name + u".flac"_s)));
    context_view_->SongChanged(song);
    EXPECT_TRUE(QTest::qWaitFor([&dir, &name]() { return QFile::exists(dir.filePath(name + u".ru.lrc"_s)); }));
    EXPECT_TRUE(QTest::qWaitFor([this]() { return LyricsText() == u"Hello\nПривет"_s; }));
  }
  EXPECT_EQ(1, network_->requests_.size());

}

TEST_F(ContextViewTranslationTest, NotTranslatedWhileHiddenAndErrorIsShown) {

  CreateView();
  context_view_->hide();
  context_view_->SongChanged(SongWithLyrics(u"Hello"_s, QString()));
  EXPECT_TRUE(network_->requests_.isEmpty());

  network_->replies_ << qMakePair(429, QByteArray());
  context_view_->show();
  EXPECT_TRUE(QTest::qWaitFor([this]() { return LyricsText() == u"Hello\n(Translation failed: Too many requests, try again later)"_s; }));
  EXPECT_EQ(1, network_->requests_.size());

}

TEST_F(ContextViewTranslationTest, TranslationReplacesLyrics) {

  {
    Settings s;
    s.beginGroup(LyricsSettings::kSettingsGroup);
    s.setValue(LyricsSettings::kTranslationReplace, true);
    s.endGroup();
  }
  // The second line is already in the language.
  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"],["Hello Мир","ru"]])"));
  CreateView();
  context_view_->SongChanged(SongWithLyrics(QString(), u"[00:00.00]Hello\n[00:10.00]Hello Мир"_s));
  EXPECT_TRUE(QTest::qWaitFor([this]() { return LyricsText() == u"Привет\nHello Мир"_s; }));
  // The translated line has the style of the lyrics.
  EXPECT_EQ(static_cast<int>(QFont::Bold), FormatOf(u"Привет"_s).fontWeight());
  EXPECT_FALSE(FormatOf(u"Привет"_s).fontItalic());
  context_view_->Seeked(11000000);
  EXPECT_NE(static_cast<int>(QFont::Bold), FormatOf(u"Привет"_s).fontWeight());

}

TEST_F(ContextViewTranslationTest, StyleOfCurrentTranslatedLine) {

  SetContextSetting(ContextSettings::kCurrentTranslatedLyricsCustomStyle, true);
  SetContextSetting(ContextSettings::kCurrentTranslatedLyricsUnderline, true);
  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"],["Мир","en"]])"));
  CreateView();
  context_view_->SongChanged(SongWithLyrics(QString(), u"[00:00.00]Hello\n[00:10.00]World"_s));
  ASSERT_TRUE(QTest::qWaitFor([this]() { return LyricsText() == u"Hello\nПривет\nWorld\nМир"_s; }));
  EXPECT_TRUE(FormatOf(u"Привет"_s).fontUnderline());
  EXPECT_FALSE(FormatOf(u"Hello"_s).fontUnderline());
  EXPECT_FALSE(FormatOf(u"Мир"_s).fontUnderline());
  context_view_->Seeked(11000000);
  EXPECT_FALSE(FormatOf(u"Привет"_s).fontUnderline());
  EXPECT_TRUE(FormatOf(u"Мир"_s).fontUnderline());

}

// The language is the one of most of the text, so a wrongly detected short line does not matter.
TEST_F(LyricsTranslationTest, LyricsInIgnoredLanguagesAreNotTranslated) {

  {
    Settings s;
    s.beginGroup(LyricsSettings::kSettingsGroup);
    s.setValue(LyricsSettings::kTranslationIgnoredLanguages, QStringList() << u"en"_s << u"he"_s);
    s.endGroup();
  }
  LyricsTranslationClient client(network_);
  network_->replies_ << qMakePair(200, QByteArray(R"([["Нет","es"],["Доброе утро, мир","en"]])")) << qMakePair(200, QByteArray(R"([["Да","en"],["Доброе утро, мир","de"]])")) << qMakePair(200, QByteArray(R"([["Привет","iw"]])"));
  QList<QVariant> result = Translate(client, QStringList() << u"No"_s << u"Good morning world"_s);
  EXPECT_EQ(QString(), result.at(2).toString());
  EXPECT_EQ(QStringList() << QString() << QString(), result.at(1).toStringList());
  EXPECT_EQ(QStringList() << u"Да"_s << u"Доброе утро, мир"_s, Translate(client, QStringList() << u"Yes"_s << u"Guten Morgen Welt"_s).at(1).toStringList());
  EXPECT_EQ(QStringList() << QString(), Translate(client, QStringList() << u"שלום"_s).at(1).toStringList());

}

// Repeated lines count each time for the language of the lyrics.
TEST_F(LyricsTranslationTest, MainLanguageCountsRepeatedLines) {

  const LyricsTranslationClient::Translations translations = {{QString(), u"es"_s}, {QString(), u"en"_s}};
  const QStringList texts = {u"Hola mundo"_s, u"Hello world forever"_s};
  EXPECT_EQ(u"en"_s, LyricsTranslationClient::MainLanguage(texts, texts, translations));
  EXPECT_EQ(u"es"_s, LyricsTranslationClient::MainLanguage(QStringList() << texts << u" Hola mundo"_s << u"Hola mundo"_s, texts, translations));

}

TEST_F(ContextViewTranslationTest, ScrollsToCurrentLine) {

  {
    Settings s;
    s.remove(QLatin1String(LyricsSettings::kSettingsGroup));
  }
  CreateView();
  QString synced_lyrics;
  for (int i = 0; i < 60; ++i) synced_lyrics += u"[%1:%2.00]Hello %3\n"_s.arg(i / 60, 2, 10, u'0').arg(i % 60, 2, 10, u'0').arg(i);
  context_view_->SongChanged(SongWithLyrics(QString(), synced_lyrics));
  const QScrollArea *scrollarea = context_view_->findChild<QScrollArea*>();
  ASSERT_NE(nullptr, scrollarea);
  QScrollBar *scrollbar = scrollarea->verticalScrollBar();
  ASSERT_TRUE(QTest::qWaitFor([scrollbar]() { return scrollbar->maximum() > 0; }));

  // Returns whether the line is in the middle of the visible area.
  const auto centered = [this, scrollarea](const int line) {
    QTextCursor cursor(LyricsEdit()->document()->findBlockByNumber(line));
    const int y = LyricsEdit()->viewport()->mapTo(scrollarea->viewport(), LyricsEdit()->cursorRect(cursor).center()).y();
    return qAbs(y - scrollarea->viewport()->height() / 2) < 20;
  };
  context_view_->Seeked(30500000);
  EXPECT_TRUE(QTest::qWaitFor([&centered]() { return centered(30); }));

  // Scrolling manually pauses scrolling to the line.
  scrollbar->triggerAction(QAbstractSlider::SliderToMinimum);
  context_view_->Seeked(32500000);
  QTest::qWait(600);
  EXPECT_EQ(scrollbar->minimum(), scrollbar->value());
  // After the pause it scrolls back, also when the line did not change.
  EXPECT_TRUE(QTest::qWaitFor([&centered]() { return centered(32); }, 8000));

  // Let the scrolling finish, it's stopped when the lyrics change.
  QTest::qWait(600);

  // The current line is scrolled to again when the view is shown again, also when the line did not change.
  // Without a player the position is 0 when the view is shown.
  context_view_->Seeked(500000);
  QTest::qWait(600);
  const int first_line_value = scrollbar->value();
  scrollbar->setValue(scrollbar->maximum());
  ASSERT_NE(first_line_value, scrollbar->value());
  context_view_->hide();
  context_view_->show();
  EXPECT_TRUE(QTest::qWaitFor([scrollbar, first_line_value]() { return scrollbar->value() == first_line_value; }));

  // Scrolling is stopped when the lyrics change to plain lyrics.
  scrollbar->setValue(scrollbar->minimum());
  context_view_->Seeked(50500000);
  ASSERT_TRUE(QTest::qWaitFor([scrollbar]() { return scrollbar->value() > scrollbar->minimum(); }));
  Song plain_song = SongWithLyrics(u"Hello\n"_s.repeated(60), QString());
  plain_song.set_url(QUrl(u"file:///plain.flac"_s));
  context_view_->SongChanged(plain_song);
  const int value = scrollbar->value();
  QTest::qWait(600);
  EXPECT_LE(scrollbar->value(), value);

  // Turning off the option stops the scrolling which was already scheduled.
  context_view_->SongChanged(SongWithLyrics(QString(), synced_lyrics));
  context_view_->Seeked(500000);
  QTest::qWait(600);
  // Another place than the line, so scrolling to it is noticed.
  scrollbar->setValue(scrollbar->maximum());
  context_view_->Seeked(1500000);
  SetContextSetting(ContextSettings::kSyncedLyricsScroll, false);
  context_view_->ReloadSettings();
  QTest::qWait(600);
  EXPECT_EQ(scrollbar->maximum(), scrollbar->value());

  // Without the option it does not scroll.
  scrollbar->setValue(scrollbar->minimum());
  context_view_->SongChanged(SongWithLyrics(QString(), synced_lyrics + u"[01:10.00]Hello"_s));
  context_view_->Seeked(30500000);
  QTest::qWait(600);
  EXPECT_FALSE(centered(30));

}

TEST_F(LyricsTranslationTest, StyleSettingsAreSaved) {

  {
    ContextSettingsPage page(nullptr);
    page.Load();
    EXPECT_FALSE(page.findChild<QDoubleSpinBox*>(u"font_size_translated_lyrics"_s)->isEnabled());
    page.findChild<QCheckBox*>(u"checkbox_translated_lyrics_custom_font"_s)->setChecked(true);
    EXPECT_TRUE(page.findChild<QDoubleSpinBox*>(u"font_size_translated_lyrics"_s)->isEnabled());
    page.findChild<QDoubleSpinBox*>(u"font_size_translated_lyrics"_s)->setValue(8.5);
    page.findChild<QCheckBox*>(u"checkbox_synced_lyrics_underline"_s)->setChecked(true);
    QCheckBox *checkbox_custom_style = page.findChild<QCheckBox*>(u"checkbox_current_translated_lyrics_custom_style"_s);
    EXPECT_FALSE(checkbox_custom_style->isChecked());
    checkbox_custom_style->setChecked(true);
    page.findChild<QCheckBox*>(u"checkbox_current_translated_lyrics_italic"_s)->setChecked(false);
    page.Save();
  }

  ContextSettingsPage page(nullptr);
  page.Load();
  EXPECT_TRUE(page.findChild<QCheckBox*>(u"checkbox_translated_lyrics_custom_font"_s)->isChecked());
  EXPECT_TRUE(page.findChild<QCheckBox*>(u"checkbox_current_translated_lyrics_custom_style"_s)->isChecked());
  EXPECT_FALSE(page.findChild<QCheckBox*>(u"checkbox_current_translated_lyrics_italic"_s)->isChecked());
  EXPECT_TRUE(page.findChild<QCheckBox*>(u"checkbox_translated_lyrics_italic"_s)->isChecked());
  EXPECT_EQ(8.5, page.findChild<QDoubleSpinBox*>(u"font_size_translated_lyrics"_s)->value());
  EXPECT_TRUE(page.findChild<QCheckBox*>(u"checkbox_synced_lyrics_underline"_s)->isChecked());
  EXPECT_FALSE(page.findChild<QCheckBox*>(u"checkbox_synced_lyrics_custom_font"_s)->isChecked());

}

TEST_F(ContextViewTranslationTest, AlbumCoverColor) {

  SetContextSetting(ContextSettings::kSyncedLyricsAlbumCoverColor, true);
  SetContextSetting(ContextSettings::kTranslatedLyricsAlbumCoverColor, true);
  SetContextSetting(ContextSettings::kTranslatedLyricsSystemColor, false);
  SetContextSetting(ContextSettings::kTranslatedLyricsColor, QColor(Qt::red));

  network_->replies_ << qMakePair(200, QByteArray(R"([["Привет","en"],["Мир","en"]])"));
  CreateView();
  context_view_->SongChanged(SongWithLyrics(QString(), u"[00:00.00]Hello\n[00:10.00]World"_s));
  ASSERT_TRUE(QTest::qWaitFor([this]() { return LyricsText() == u"Hello\nПривет\nWorld\nМир"_s; }));

  const auto expect_other_colors = [this]() {
    EXPECT_FALSE(FormatOf(u"Hello"_s).hasProperty(QTextFormat::ForegroundBrush));
    EXPECT_EQ(QColor(Qt::red), FormatOf(u"Мир"_s).foreground().color());
  };
  expect_other_colors();

  const QColor background = LyricsEdit()->palette().color(LyricsEdit()->viewport()->backgroundRole());
  for (const QColor &color : {QColor(20, 90, 60), QColor(250, 240, 120)}) {
    context_view_->SetAlbumCoverColor(color);
    const QColor text_color = Utilities::ColorWithContrast(color, background, 4.5F);
    EXPECT_EQ(text_color, FormatOf(u"Hello"_s).foreground().color());
    EXPECT_EQ(text_color, FormatOf(u"Привет"_s).foreground().color());
    EXPECT_EQ(text_color, FormatOf(u"Мир"_s).foreground().color());
    EXPECT_FALSE(FormatOf(u"World"_s).hasProperty(QTextFormat::ForegroundBrush));
  }
  EXPECT_EQ(u"Hello\nПривет\nWorld\nМир"_s, LyricsText());

  context_view_->SetAlbumCoverColor(QColor());
  expect_other_colors();
  EXPECT_EQ(1, network_->requests_.size());

}

}  // namespace
