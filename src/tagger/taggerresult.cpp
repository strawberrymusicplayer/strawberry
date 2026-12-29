/*
 * Strawberry Music Player
 * Copyright 2024-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QObject>

#include "taggerresult.h"

QString TaggerResult::error_string() const {

  QString error_string;
  switch (error_code) {
    case ErrorCode::Success:
      return QObject::tr("Success");
    case ErrorCode::Unsupported:
      error_string = QObject::tr("File is unsupported");
      break;
    case ErrorCode::FilenameMissing:
      error_string = QObject::tr("Filename is missing");
      break;
    case ErrorCode::FileDoesNotExist:
      error_string = QObject::tr("File does not exist");
      break;
    case ErrorCode::FileOpenError:
      error_string = QObject::tr("File could not be opened");
      break;
    case ErrorCode::FileParseError:
      error_string = QObject::tr("Could not parse file");
      break;
    case ErrorCode::FileSaveError:
      error_string = QObject::tr("Could not save file");
      break;
    case ErrorCode::Canceled:
      error_string = QObject::tr("Canceled");
      break;
    case ErrorCode::CustomError:
      return error_text;
  }

  if (error_string.isEmpty()) {
    error_string = QObject::tr("Unknown error");
  }

  if (!error_text.isEmpty()) {
    error_string = QObject::tr("%1: %2").arg(error_string, error_text);
  }

  return error_string;

}
