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

#include <algorithm>
#include <limits>
#include <string>

#include <taglib/tbytevector.h>
#include <taglib/tiostream.h>

#include <QtGlobal>
#include <QByteArray>
#include <QString>
#include <QFile>

#include "core/logging.h"
#include "taggerfilestream.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// The size of the blocks the data after an inserted or removed block is moved in.
constexpr qint64 kBufferSize = 65536;

}  // namespace

TaggerFileStream::TaggerFileStream(const QString &filename, const bool open_read_only)
    : filename_(filename),
#ifdef Q_OS_WIN32
      wide_filename_(filename.toStdWString()),
#else
      encoded_filename_(QFile::encodeName(filename)),
#endif
      file_(filename),
      read_only_(true),
      has_error_(false) {

  // Like TagLib::FileStream, the file is opened read-only when it can't be opened for writing, TagLib then doesn't save the file.
  if (!open_read_only && file_.open(QIODevice::ReadWrite | QIODevice::ExistingOnly | QIODevice::Unbuffered)) {
    read_only_ = false;
  }
  else if (!file_.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) {
    qLog(Error) << "Could not open file" << filename_ << file_.errorString();
  }
  file_.unsetError();

}

TaggerFileStream::~TaggerFileStream() {

  file_.close();

}

TagLib::FileName TaggerFileStream::name() const {

#ifdef Q_OS_WIN32
  return TagLib::FileName(wide_filename_.c_str());
#else
  return encoded_filename_.constData();
#endif

}

TagLib::ByteVector TaggerFileStream::readBlock(const TagLibLengthType length) {

  if (!file_.isOpen() || length == 0) {
    return TagLib::ByteVector();
  }

  // The length is limited to the rest of the file, TagLib can ask for more than the file has.
  const qint64 available = std::min(std::max(static_cast<qint64>(0), file_.size() - file_.pos()), static_cast<qint64>(std::numeric_limits<uint>::max()));
  const qint64 read_length = static_cast<quint64>(length) > static_cast<quint64>(available) ? available : static_cast<qint64>(length);
  if (read_length <= 0) {
    return TagLib::ByteVector();
  }

  TagLib::ByteVector data(static_cast<uint>(read_length));
  const qint64 bytes_read = file_.read(data.data(), read_length);
  if (bytes_read < 0) {
    SetError(file_.errorString());
    return TagLib::ByteVector();
  }
  data.resize(static_cast<uint>(bytes_read));

  return data;

}

void TaggerFileStream::writeBlock(const TagLib::ByteVector &data) {

  if (!file_.isOpen() || read_only_) {
    SetError(u"The file is not open for writing"_s);
    return;
  }

  if (data.isEmpty()) return;

  const qint64 bytes_written = file_.write(data.data(), static_cast<qint64>(data.size()));
  if (bytes_written != static_cast<qint64>(data.size())) {
    SetError(file_.errorString());
  }

}

void TaggerFileStream::insert(const TagLib::ByteVector &data, const TagLibUOffsetType start, const TagLibLengthType replace) {

  if (!file_.isOpen() || read_only_) {
    SetError(u"The file is not open for writing"_s);
    return;
  }

  const qint64 insert_start = static_cast<qint64>(start);
  const qint64 replace_length = static_cast<qint64>(replace);
  const qint64 data_length = static_cast<qint64>(data.size());

  if (data_length < replace_length) {
    if (WriteData(insert_start, data)) {
      removeBlock(static_cast<TagLibUOffsetType>(insert_start + data_length), static_cast<TagLibLengthType>(replace_length - data_length));
    }
    return;
  }

  if (data_length > replace_length) {
    // The data after the replaced block is moved towards the end of the file, starting with the last block, so no data is overwritten before it's moved.
    const qint64 grow_length = data_length - replace_length;
    const qint64 tail_start = insert_start + replace_length;
    qint64 position = file_.size();
    TagLib::ByteVector buffer;
    while (position > tail_start) {
      const qint64 block_length = std::min(kBufferSize, position - tail_start);
      position -= block_length;
      if (!ReadData(position, block_length, buffer) || !WriteData(position + grow_length, buffer)) {
        return;
      }
    }
  }

  WriteData(insert_start, data);

}

void TaggerFileStream::removeBlock(const TagLibUOffsetType start, const TagLibLengthType length) {

  if (!file_.isOpen() || read_only_) {
    SetError(u"The file is not open for writing"_s);
    return;
  }

  // The data after the removed block is moved towards the start of the file, starting with the first block.
  const qint64 file_length = file_.size();
  qint64 read_position = static_cast<qint64>(start) + static_cast<qint64>(length);
  qint64 write_position = static_cast<qint64>(start);
  TagLib::ByteVector buffer;
  while (read_position < file_length) {
    const qint64 block_length = std::min(kBufferSize, file_length - read_position);
    if (!ReadData(read_position, block_length, buffer) || !WriteData(write_position, buffer)) {
      return;
    }
    read_position += block_length;
    write_position += block_length;
  }

  truncate(static_cast<TagLibOffsetType>(write_position));

}

bool TaggerFileStream::readOnly() const {

  return read_only_;

}

bool TaggerFileStream::isOpen() const {

  return file_.isOpen();

}

void TaggerFileStream::seek(const TagLibOffsetType offset, const TagLib::IOStream::Position position) {

  if (!file_.isOpen()) return;

  qint64 file_position = 0;
  switch (position) {
    case TagLib::IOStream::Beginning:
      file_position = static_cast<qint64>(offset);
      break;
    case TagLib::IOStream::Current:
      file_position = file_.pos() + static_cast<qint64>(offset);
      break;
    case TagLib::IOStream::End:
      file_position = file_.size() + static_cast<qint64>(offset);
      break;
  }

  // TagLib can seek before the start of the file when reading a small file, which is ignored like with TagLib::FileStream, it's not an error writing the file.
  if (file_position < 0) return;

  SeekTo(file_position);

}

void TaggerFileStream::clear() {}

TagLibOffsetType TaggerFileStream::tell() const {

  return static_cast<TagLibOffsetType>(file_.pos());

}

TagLibOffsetType TaggerFileStream::length() {

  return file_.isOpen() ? static_cast<TagLibOffsetType>(file_.size()) : 0;

}

void TaggerFileStream::truncate(const TagLibOffsetType length) {

  if (!file_.isOpen() || read_only_) {
    SetError(u"The file is not open for writing"_s);
    return;
  }

  if (!file_.resize(static_cast<qint64>(length))) {
    SetError(file_.errorString());
  }

}

// Closes the file, returns false when reading, writing or closing the file failed.
bool TaggerFileStream::Close() {

  if (file_.isOpen()) {
    // QFile sets the error when closing the file fails, like when the data could not be written to a network filesystem.
    file_.close();
    if (file_.error() != QFileDevice::NoError) {
      SetError(file_.errorString());
    }
  }

  return !has_error_;

}

void TaggerFileStream::SetError(const QString &error_string) {

  if (has_error_) return;

  has_error_ = true;
  error_string_ = error_string;
  qLog(Error) << "Error accessing file" << filename_ << error_string;

}

bool TaggerFileStream::SeekTo(const qint64 position) {

  if (!file_.seek(position)) {
    SetError(file_.errorString());
    return false;
  }

  return true;

}

// Reads the block of data at the position, it's an error when the whole block can't be read, the data would be lost when it's moved.
bool TaggerFileStream::ReadData(const qint64 position, const qint64 length, TagLib::ByteVector &data) {

  if (!SeekTo(position)) return false;

  data.resize(static_cast<uint>(length));
  const qint64 bytes_read = file_.read(data.data(), length);
  if (bytes_read != length) {
    SetError(bytes_read < 0 ? file_.errorString() : u"Unexpected end of file"_s);
    return false;
  }

  return true;

}

bool TaggerFileStream::WriteData(const qint64 position, const TagLib::ByteVector &data) {

  if (!SeekTo(position)) return false;

  writeBlock(data);

  return !has_error_;

}
