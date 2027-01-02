/*
 * Strawberry Music Player
 * Copyright 2012, David Sansome <me@davidsansome.com>
 * Copyright 2025-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QObject>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QVariant>
#include <QEventLoop>
#include <QThread>
#include <QMetaObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslError>
#include <QRegularExpression>
#include <QRegularExpressionMatch>

#include "core/logging.h"
#include "network/networkaccessmanager.h"

#include "streamtagreader.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr TagLibLengthType kTagLibPrefixCacheBytes = 64UL * 1024UL;
constexpr TagLibLengthType kTagLibSuffixCacheBytes = 8UL * 1024UL;
}  // namespace

StreamTagReader::StreamTagReader(const QUrl &url,
                                 const QString &filename,
                                 const quint64 length,
                                 const QString &token_type,
                                 const QString &access_token)
    : url_(url),
      filename_(filename),
      encoded_filename_(filename_.toUtf8()),
      length_(static_cast<TagLibLengthType>(length)),
      token_type_(token_type),
      access_token_(access_token),
      network_thread_(new QThread),
      network_(new NetworkAccessManager),
      cursor_(0),
      cache_(length),
      num_requests_(0),
      has_error_(false) {

  network_thread_->setObjectName(u"StreamTagReader"_s);
  network_->moveToThread(&*network_thread_);
  network_thread_->start();

}

StreamTagReader::~StreamTagReader() {

  // The network access manager is deleted in its own thread, the thread then exits.
  QObject::connect(network_, &QObject::destroyed, &*network_thread_, &QThread::quit, Qt::DirectConnection);
  network_->deleteLater();
  network_thread_->wait();

}

TagLib::FileName StreamTagReader::name() const { return encoded_filename_.data(); }

TagLib::ByteVector StreamTagReader::readBlock(const TagLibLengthType length) {

  if (length == 0 || cursor_ >= length_ || has_error_) {
    return TagLib::ByteVector();
  }

  const TagLibLengthType start = cursor_;
  const TagLibLengthType end = std::min(cursor_ + length - 1, length_ - 1);

  if (end < start) {
    return TagLib::ByteVector();
  }

  if (CheckCache(start, end)) {
    const TagLib::ByteVector cached = GetCache(start, end);
    cursor_ += static_cast<TagLibLengthType>(cached.size());
    return cached;
  }

  // Without a token redirects to other servers are followed, since file servers commonly redirect downloads.
  const bool has_token = !token_type_.isEmpty() && !access_token_.isEmpty();

  QNetworkRequest network_request(url_);
  if (has_token) {
    network_request.setRawHeader("Authorization", token_type_.toUtf8() + " " + access_token_.toUtf8());
  }
  network_request.setRawHeader("Range", QStringLiteral("bytes=%1-%2").arg(start).arg(end).toUtf8());
  network_request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, has_token ? QNetworkRequest::UserVerifiedRedirectPolicy : QNetworkRequest::NoLessSafeRedirectPolicy);

  ++num_requests_;

  // The request is made in the network thread, which is blocked on here, the event loop only processes the events of the network thread.
  QNetworkReply::NetworkError error = QNetworkReply::NoError;
  QString error_string;
  int http_status_code = 0;
  QByteArray content_range;
  QByteArray data;
  QMetaObject::invokeMethod(network_, [this, has_token, &network_request, &error, &error_string, &http_status_code, &content_range, &data]() {
    QNetworkReply *reply = network_->get(network_request);
    if (has_token) {
      NetworkAccessManager::HandleRedirects(reply);
    }
    QEventLoop event_loop;
    QObject::connect(reply, &QNetworkReply::finished, &event_loop, &QEventLoop::quit);
    event_loop.exec();
    error = reply->error();
    error_string = NetworkAccessManager::NetworkErrorString(reply);
    const QVariant http_status_code_attribute = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    http_status_code = http_status_code_attribute.isValid() ? http_status_code_attribute.toInt() : 0;
    content_range = reply->rawHeader("Content-Range");
    data = reply->readAll();
    delete reply;
  }, Qt::BlockingQueuedConnection);

  if (error != QNetworkReply::NoError) {
    SetError(error_string);
    return TagLib::ByteVector();
  }

  // The reply is the requested range, or the whole file from a server which doesn't support ranges.
  if (http_status_code != 200 && http_status_code != 206) {
    SetError(QObject::tr("Received HTTP code %1").arg(http_status_code));
    return TagLib::ByteVector();
  }

  // The data is cached by its position, so the range in the reply has to start at the requested position.
  if (http_status_code == 206) {
    static const QRegularExpression content_range_regex(u"^bytes (\\d+)-"_s);
    const QRegularExpressionMatch match = content_range_regex.match(QString::fromLatin1(content_range));
    if (!match.hasMatch() || match.captured(1).toULongLong() != static_cast<qulonglong>(start)) {
      SetError(QObject::tr("Received range %1, requested range %2-%3").arg(QString::fromLatin1(content_range)).arg(start).arg(end));
      return TagLib::ByteVector();
    }
  }

  // Only the requested range is used, the data is cached by its position, which can't be past the length.
  // A server which doesn't support ranges replies with the whole file, then the requested range is taken from it, otherwise more data than requested is ignored.
  const qsizetype requested_size = static_cast<qsizetype>(end - start + 1);
  if (http_status_code == 200) {
    data = data.mid(static_cast<qsizetype>(start), requested_size);
  }
  else if (data.size() > requested_size) {
    data.truncate(requested_size);
  }

  if (data.size() < requested_size) {
    SetError(QObject::tr("Received %1 bytes, requested %2 bytes").arg(data.size()).arg(requested_size));
  }
  const TagLib::ByteVector bytes(data.data(), static_cast<uint>(data.size()));
  cursor_ += static_cast<TagLibLengthType>(data.size());

  FillCache(start, bytes);

  return bytes;

}

void StreamTagReader::writeBlock(const TagLib::ByteVector &data) {
  Q_UNUSED(data);
}

void StreamTagReader::insert(const TagLib::ByteVector &data, const TagLibUOffsetType start, const TagLibLengthType replace) {
  Q_UNUSED(data)
  Q_UNUSED(start)
  Q_UNUSED(replace)
}

void StreamTagReader::removeBlock(const TagLibUOffsetType start, const TagLibLengthType length) {
  Q_UNUSED(start)
  Q_UNUSED(length)
}

bool StreamTagReader::readOnly() const { return true; }

bool StreamTagReader::isOpen() const { return true; }

void StreamTagReader::seek(const TagLibOffsetType offset, const TagLib::IOStream::Position position) {

  switch (position) {
    case TagLib::IOStream::Beginning:
      cursor_ = static_cast<TagLibLengthType>(offset);
      break;

    case TagLib::IOStream::Current:
      cursor_ = std::min(cursor_ + static_cast<TagLibLengthType>(offset), length_);
      break;

    case TagLib::IOStream::End: {
      // This should really not take the absolute value, but OGG reading needs it.
      // Compute |offset| on the signed type first - casting a negative offset to the unsigned
      // TagLibLengthType would wrap to a huge value before qAbs (a no-op on unsigned) ran.
      const TagLibLengthType abs_offset = offset < 0 ? static_cast<TagLibLengthType>(-offset) : static_cast<TagLibLengthType>(offset);
      cursor_ = abs_offset >= length_ ? 0 : length_ - abs_offset;
      break;
    }
  }

}

void StreamTagReader::clear() { cursor_ = 0; }

TagLibOffsetType StreamTagReader::tell() const { return static_cast<TagLibOffsetType>(cursor_); }

TagLibOffsetType StreamTagReader::length() { return static_cast<TagLibOffsetType>(length_); }

void StreamTagReader::truncate(const TagLibOffsetType length) {
  Q_UNUSED(length)
}

void StreamTagReader::SetError(const QString &error_string) {

  qLog(Error) << "Unable to get tags from stream for" << url_ << error_string;

  if (has_error_) return;

  has_error_ = true;
  error_string_ = error_string;

}

bool StreamTagReader::CheckCache(const TagLibLengthType start, const TagLibLengthType end) {

  for (TagLibLengthType i = start; i <= end; ++i) {
    if (!cache_.test(i)) {
      return false;
    }
  }

  return true;

}

void StreamTagReader::FillCache(const TagLibLengthType start, const TagLib::ByteVector &data) {

  for (TagLibLengthType i = 0; i < data.size(); ++i) {
    cache_.set(start + i, data[static_cast<int>(i)]);
  }

}

TagLib::ByteVector StreamTagReader::GetCache(const TagLibLengthType start, const TagLibLengthType end) {

  const TagLibLengthType size = end - start + 1U;
  TagLib::ByteVector data(static_cast<uint>(size));
  for (TagLibLengthType i = 0; i < size; ++i) {
    data[static_cast<int>(i)] = cache_.get(start + i);
  }

  return data;

}

void StreamTagReader::PreCache() {

  // For reading the tags of an MP3, TagLib tends to request:
  // 1. The first 1024 bytes
  // 2. Somewhere between the first 2KB and first 60KB
  // 3. The last KB or two.
  // 4. Somewhere in the first 64KB again
  //
  // OGG Vorbis may read the last 4KB.
  //
  // So, if we precache the first 64KB and the last 8KB we should be sorted :-)
  // Ideally, we would use bytes=0-655364,-8096 but Google Drive does not seem
  // to support multipart byte ranges yet so we have to make do with two requests.

  seek(0, TagLib::IOStream::Beginning);
  readBlock(kTagLibPrefixCacheBytes);
  seek(kTagLibSuffixCacheBytes, TagLib::IOStream::End);
  readBlock(kTagLibSuffixCacheBytes);
  clear();

}
