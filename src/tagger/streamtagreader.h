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

#ifndef STREAMTAGREADER_H
#define STREAMTAGREADER_H

#include <taglib/tiostream.h>
#include <google/sparsetable>

#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QThread>

#include "includes/scoped_ptr.h"
#include "core/networkaccessmanager.h"
#include "taglibstreamtypes.h"

class StreamTagReader : public TagLib::IOStream {

 public:
  explicit StreamTagReader(const QUrl &url,
                           const QString &filename,
                           const quint64 length,
                           const QString &token_type,
                           const QString &access_token);
  ~StreamTagReader() override;

  virtual TagLib::FileName name() const override;
  virtual TagLib::ByteVector readBlock(const TagLibLengthType length) override;
  virtual void writeBlock(const TagLib::ByteVector &data) override;
  virtual void insert(const TagLib::ByteVector &data, const TagLibUOffsetType start, const TagLibLengthType replace) override;
  virtual void removeBlock(const TagLibUOffsetType start, const TagLibLengthType length) override;
  virtual bool readOnly() const override;
  virtual bool isOpen() const override;
  virtual void seek(const TagLibOffsetType offset, const TagLib::IOStream::Position position) override;
  virtual void clear() override;
  virtual TagLibOffsetType tell() const override;
  virtual TagLibOffsetType length() override;
  virtual void truncate(const TagLibOffsetType length) override;

  google::sparsetable<char>::size_type cached_bytes() const {
    return cache_.num_nonempty();
  }

  int num_requests() const { return num_requests_; }

  bool has_error() const { return has_error_; }
  const QString &error_string() const { return error_string_; }

  void PreCache();

 private:
  void SetError(const QString &error_string);
  bool CheckCache(const TagLibLengthType start, const TagLibLengthType end);
  void FillCache(const TagLibLengthType start, const TagLib::ByteVector &data);
  TagLib::ByteVector GetCache(const TagLibLengthType start, const TagLibLengthType end);

 private:
  const QUrl url_;
  const QString filename_;
  const QByteArray encoded_filename_;
  const TagLibLengthType length_;
  const QString token_type_;
  const QString access_token_;

  // The requests are made in their own thread, so the events of the tagger thread are not processed while waiting for a reply, which would make the tagger client re-entrant.
  ScopedPtr<QThread> network_thread_;
  NetworkAccessManager *network_;

  TagLibLengthType cursor_;
  google::sparsetable<char> cache_;
  int num_requests_;
  bool has_error_;
  QString error_string_;
};

#endif  // STREAMTAGREADER_H
