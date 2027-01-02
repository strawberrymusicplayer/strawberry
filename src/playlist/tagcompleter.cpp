/*
 * Strawberry Music Player
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QtConcurrentRun>
#include <QApplication>
#include <QThread>
#include <QFuture>
#include <QFutureWatcher>
#include <QCompleter>
#include <QLineEdit>
#include <QString>
#include <QStringList>
#include <QStringListModel>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "collection/collectionbackend.h"
#include "playlist.h"
#include "tagcompleter.h"

using namespace Qt::Literals::StringLiterals;

// Returns the values of the tag in the collection.
QStringList TagCompleter::Values(SharedPtr<CollectionBackend> backend, const Playlist::Column column) {

  QStringList values;
  const QString database_column = DatabaseColumn(column);
  if (!database_column.isEmpty()) {
    values = backend->GetAll(database_column);
  }

  if (QThread::currentThread() != backend->thread() && QThread::currentThread() != qApp->thread()) {
    backend->Close();
  }

  return values;

}

QString TagCompleter::DatabaseColumn(const Playlist::Column column) {

  switch (column) {
    case Playlist::Column::Artist:          return u"artist"_s;
    case Playlist::Column::ArtistSort:      return u"artistsort"_s;
    case Playlist::Column::Album:           return u"album"_s;
    case Playlist::Column::AlbumSort:       return u"albumsort"_s;
    case Playlist::Column::AlbumArtist:     return u"albumartist"_s;
    case Playlist::Column::AlbumArtistSort: return u"albumartistsort"_s;
    case Playlist::Column::Composer:        return u"composer"_s;
    case Playlist::Column::ComposerSort:    return u"composersort"_s;
    case Playlist::Column::Performer:       return u"performer"_s;
    case Playlist::Column::PerformerSort:   return u"performersort"_s;
    case Playlist::Column::Grouping:        return u"grouping"_s;
    case Playlist::Column::Genre:           return u"genre"_s;
    case Playlist::Column::Mood:            return u"mood"_s;
    case Playlist::Column::TitleSort:       return u"titlesort"_s;
    default:
      qLog(Warning) << "Unknown column" << static_cast<int>(column);
      return QString();
  }

}

TagCompleter::TagCompleter(SharedPtr<CollectionBackend> backend, const Playlist::Column column, QLineEdit *editor) : QCompleter(editor), editor_(editor) {

  // Only the values are read in the other thread, the model is created here, owned by the completer, so it's not lost when the completer is deleted before the values are read, and it's in the thread of the completer.
  QFuture<QStringList> future = QtConcurrent::run(&TagCompleter::Values, backend, column);
  QFutureWatcher<QStringList> *watcher = new QFutureWatcher<QStringList>(this);
  QObject::connect(watcher, &QFutureWatcher<QStringList>::finished, this, [this, watcher]() {
    const QStringList values = watcher->result();
    watcher->deleteLater();
    ValuesReady(values);
  });
  watcher->setFuture(future);

}

void TagCompleter::ValuesReady(const QStringList &values) {

  setModel(new QStringListModel(values, this));
  setCaseSensitivity(Qt::CaseInsensitive);
  editor_->setCompleter(this);

}
