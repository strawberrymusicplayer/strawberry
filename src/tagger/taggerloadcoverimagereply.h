/*
 * Strawberry Music Player
 * Copyright 2024, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef TAGGERLOADCOVERIMAGEREPLY_H
#define TAGGERLOADCOVERIMAGEREPLY_H

#include <QString>
#include <QImage>
#include <QSharedPointer>

#include "taggerreply.h"
#include "taggerresult.h"

class TaggerLoadCoverImageReply : public TaggerReply {
  Q_OBJECT

 public:
  explicit TaggerLoadCoverImageReply(const QString &_filename, QObject *parent = nullptr);

  void Finish() override;

  QImage image() const { return image_; }
  void set_image(const QImage &image) { image_ = image; }

 Q_SIGNALS:
  void Finished(const QString &filename, const QImage &image, const TaggerResult &result);

 private Q_SLOTS:
  void EmitFinished() override;

 private:
  QImage image_;
};

using TaggerLoadCoverImageReplyPtr = QSharedPointer<TaggerLoadCoverImageReply>;

#endif  // TAGGERLOADCOVERIMAGEREPLY_H
