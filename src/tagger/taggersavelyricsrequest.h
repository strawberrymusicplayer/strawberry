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

#ifndef TAGGERSAVELYRICSREQUEST_H
#define TAGGERSAVELYRICSREQUEST_H

#include <functional>

#include <QString>

#include "includes/shared_ptr.h"
#include "taggerrequest.h"

using std::make_shared;

class TaggerSaveLyricsRequest : public TaggerRequest {
 public:
  explicit TaggerSaveLyricsRequest(const QString &_filename);
  static SharedPtr<TaggerSaveLyricsRequest> Create(const QString &filename) { return make_shared<TaggerSaveLyricsRequest>(filename); }
  QString lyrics;
  bool synced;  // Whether the lyrics are synchronized lyrics in LRC format.
  bool translation;  // Whether the lyrics are the translation, which has its own tag.
  std::function<bool()> can_save;  // Called in the tagger thread before writing the file, which is not written if it returns false.
};

using TaggerSaveLyricsRequestPtr = SharedPtr<TaggerSaveLyricsRequest>;

#endif  // TAGGERSAVELYRICSREQUEST_H
