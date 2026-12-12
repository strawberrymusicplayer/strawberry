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

#include <QString>

#include "core/logging.h"

#include "taggerreply.h"

TaggerReply::TaggerReply(const QString &filename, QObject *parent)
    : QObject(parent),
      filename_(filename),
      finished_(false) {

  qLog(Debug) << "New tagger reply for" << filename_;

}

TaggerReply::~TaggerReply() {

  qLog(Debug) << "Tagger reply for" << filename_ << "deleted";

}

void TaggerReply::Finish() {

  qLog(Debug) << "Finishing tagger reply for" << filename_;

  finished_ = true;

  // The reply is kept until it has emitted Finished, otherwise the reply can be deleted before that, when the tagger releases the last reference when it's done with the request, and the deferred delete is sent before the queued call, like when the deferred deletes are sent separately.
  // The reference is kept in the reply, not in the queued call, when the call is still queued at exit, Qt before 6.12 deletes it while holding the lock of the event queue, and releasing the reply there would post its deferred delete, which waits for that lock forever.
  // EmitFinished() is virtual, so the replies with other results emit their own Finished signals too.
  self_ = sharedFromThis();
  QMetaObject::invokeMethod(this, [this]() {
    QSharedPointer<TaggerReply> reply;
    reply.swap(self_);
    EmitFinished();
  }, Qt::QueuedConnection);

}

void TaggerReply::EmitFinished() {

  Q_EMIT TaggerReply::Finished(filename_, result_);

}
