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

#ifndef TAGGERFILESTREAM_H
#define TAGGERFILESTREAM_H

#include <string>

#include <taglib/tbytevector.h>
#include <taglib/tiostream.h>

#include <QtGlobal>
#include <QByteArray>
#include <QString>
#include <QFile>

#include "taglibstreamtypes.h"

// A TagLib stream for a local file, which records when reading or writing the file failed.
// TagLib::FileStream doesn't check the writes, and TagLib returns success when saving even when writing the file failed, like when the disk is full, so the file is left damaged without an error.
// The file is unbuffered, so a write which fails is reported right away, not later when the buffer is flushed.
class TaggerFileStream : public TagLib::IOStream {
 public:
  explicit TaggerFileStream(const QString &filename, const bool open_read_only);
  ~TaggerFileStream() override;

  TagLib::FileName name() const override;
  TagLib::ByteVector readBlock(const TagLibLengthType length) override;
  void writeBlock(const TagLib::ByteVector &data) override;
  void insert(const TagLib::ByteVector &data, const TagLibUOffsetType start, const TagLibLengthType replace) override;
  void removeBlock(const TagLibUOffsetType start, const TagLibLengthType length) override;
  bool readOnly() const override;
  bool isOpen() const override;
  void seek(const TagLibOffsetType offset, const TagLib::IOStream::Position position) override;
  void clear() override;
  TagLibOffsetType tell() const override;
  TagLibOffsetType length() override;
  void truncate(const TagLibOffsetType length) override;

  // Whether reading or writing the file failed.
  bool has_error() const { return has_error_; }
  const QString &error_string() const { return error_string_; }

  // Closes the file, returns false when reading, writing or closing the file failed.
  bool Close();

 private:
  void SetError(const QString &error_string);
  bool SeekTo(const qint64 position);
  bool ReadData(const qint64 position, const qint64 length, TagLib::ByteVector &data);
  bool WriteData(const qint64 position, const TagLib::ByteVector &data);

 private:
  const QString filename_;
#ifdef Q_OS_WIN32
  const std::wstring wide_filename_;
#else
  const QByteArray encoded_filename_;
#endif
  QFile file_;
  bool read_only_;
  bool has_error_;
  QString error_string_;

  Q_DISABLE_COPY(TaggerFileStream)
};

#endif  // TAGGERFILESTREAM_H
