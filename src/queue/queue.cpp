/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>
#include <functional>
#include <numeric>
#include <utility>

#include <QObject>
#include <QIODevice>
#include <QDataStream>
#include <QBuffer>
#include <QList>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QMimeData>
#include <QTimer>
#include <QAbstractItemModel>
#include <QAbstractProxyModel>

#include "utilities/timeutils.h"
#include "playlist/playlist.h"
#include "playlist/playlistrowsmimedata.h"
#include "queue.h"
#include "queuerowsmimedata.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char kRowsMimetype[] = "application/x-strawberry-queue-rows";
constexpr int kUpdateTotalLengthDelayMs = 100;
}

Queue::Queue(Playlist *playlist, QObject *parent) : QAbstractProxyModel(parent), proxy_rows_valid_(false), playlist_(playlist), timer_update_total_length_(new QTimer(this)), total_length_ns_(0) {

  timer_update_total_length_->setSingleShot(true);
  timer_update_total_length_->setInterval(kUpdateTotalLengthDelayMs);

  QObject::connect(timer_update_total_length_, &QTimer::timeout, this, &Queue::UpdateTotalLength);
  QObject::connect(this, &Queue::ItemCountChanged, this, &Queue::UpdateTotalLength);
  QObject::connect(this, &Queue::TotalLengthChanged, this, &Queue::UpdateSummaryText);

  UpdateSummaryText();

}

int Queue::ProxyRow(const int source_row) const {

  if (source_indexes_.isEmpty()) return -1;

  if (!proxy_rows_valid_) {
    proxy_rows_.clear();
    proxy_rows_.reserve(source_indexes_.count());
    for (int i = 0; i < source_indexes_.count(); ++i) {
      const QPersistentModelIndex &source_index = source_indexes_[i];
      if (!source_index.isValid()) continue;
      const QPersistentModelIndex key(source_index.sibling(source_index.row(), 0));
      if (!proxy_rows_.contains(key)) proxy_rows_.insert(key, i);
    }
    proxy_rows_valid_ = true;
  }

  const QModelIndex source_index = sourceModel()->index(source_row, 0);
  if (!source_index.isValid()) return -1;

  return proxy_rows_.value(QPersistentModelIndex(source_index), -1);

}

QModelIndex Queue::mapFromSource(const QModelIndex &source_index) const {

  if (!source_index.isValid()) return QModelIndex();

  const int proxy_row = ProxyRow(source_index.row());
  if (proxy_row == -1) return QModelIndex();

  return index(proxy_row, source_index.column());

}

bool Queue::ContainsSourceRow(const int source_row) const {

  return ProxyRow(source_row) != -1;

}

QModelIndex Queue::mapToSource(const QModelIndex &proxy_index) const {

  if (!proxy_index.isValid() || proxy_index.row() < 0 || proxy_index.row() >= source_indexes_.count()) return QModelIndex();

  return source_indexes_[proxy_index.row()];

}

void Queue::setSourceModel(QAbstractItemModel *source_model) {

  if (sourceModel()) {
    QObject::disconnect(sourceModel(), &QAbstractItemModel::dataChanged, this, &Queue::SourceDataChanged);
    QObject::disconnect(sourceModel(), &QAbstractItemModel::rowsRemoved, this, &Queue::SourceLayoutChanged);
    QObject::disconnect(sourceModel(), &QAbstractItemModel::layoutChanged, this, &Queue::SourceLayoutChanged);
  }

  QAbstractProxyModel::setSourceModel(source_model);

  QObject::connect(sourceModel(), &QAbstractItemModel::dataChanged, this, &Queue::SourceDataChanged);
  QObject::connect(sourceModel(), &QAbstractItemModel::rowsRemoved, this, &Queue::SourceLayoutChanged);
  QObject::connect(sourceModel(), &QAbstractItemModel::layoutChanged, this, &Queue::SourceLayoutChanged);

}

// The playlist updates many tracks one at a time, and the total length is calculated from all tracks in the queue, so it's updated once shortly after the tracks.
void Queue::SourceDataChanged(const QModelIndex &top_left, const QModelIndex &bottom_right, const QList<int> &roles) {

  // The playlist updates the queue positions shown for the tracks when the queue changes, that doesn't change the tracks.
  if (roles.count() == 1 && roles.first() == Playlist::Role_QueuePosition) return;

  bool changed = false;
  for (int row = top_left.row(); row <= bottom_right.row(); ++row) {
    const int proxy_row = ProxyRow(row);
    if (proxy_row == -1) continue;

    const QModelIndex proxy_index = index(proxy_row, 0);
    Q_EMIT dataChanged(proxy_index, proxy_index);
    changed = true;
  }

  // The length of the tracks can have changed.
  if (changed && !timer_update_total_length_->isActive()) timer_update_total_length_->start();

}

void Queue::SourceLayoutChanged() {

  QList<int> invalid_rows;
  for (int i = 0; i < source_indexes_.count(); ++i) {
    if (!source_indexes_[i].isValid()) invalid_rows << i;
  }
  if (invalid_rows.isEmpty()) return;

  RemoveTracks(invalid_rows);

  Q_EMIT ItemCountChanged(ItemCount());

}

QModelIndex Queue::index(int row, int column, const QModelIndex &parent) const {

  if (!hasIndex(row, column, parent)) return QModelIndex();
  return createIndex(row, column);

}

QModelIndex Queue::parent(const QModelIndex &child) const {
  Q_UNUSED(child);
  return QModelIndex();
}

int Queue::rowCount(const QModelIndex &parent) const {
  if (parent.isValid()) return 0;
  return static_cast<int>(source_indexes_.count());
}

int Queue::columnCount(const QModelIndex &parent) const {
  Q_UNUSED(parent)
  return 1;
}

QVariant Queue::data(const QModelIndex &proxy_index, int role) const {

  if (!proxy_index.isValid() || proxy_index.row() < 0 || proxy_index.row() >= source_indexes_.count()) return QVariant();

  QModelIndex source_index = source_indexes_[proxy_index.row()];

  switch (role) {
    case Playlist::Role_QueuePosition:
      return proxy_index.row();

    case Playlist::Role_IsExplicit:
      return source_index.data(Playlist::Role_IsExplicit);

    case Qt::DisplayRole:{
      const QString artist = source_index.sibling(source_index.row(), static_cast<int>(Playlist::Column::Artist)).data().toString();
      const QString title = source_index.sibling(source_index.row(), static_cast<int>(Playlist::Column::Title)).data().toString();

      if (artist.isEmpty()) return title;
      return QStringLiteral("%1 - %2").arg(artist, title);
    }

    default:
      return QVariant();
  }

}

void Queue::ToggleTracks(const QModelIndexList &source_indexes) {

  QList<int> dequeue_rows;
  QModelIndexList enqueue_indexes;
  for (const QModelIndex &source_index : source_indexes) {
    if (!source_index.isValid()) continue;
    const int proxy_row = ProxyRow(source_index.row());
    if (proxy_row == -1) {
      enqueue_indexes << source_index;
    }
    else {
      dequeue_rows << proxy_row;
    }
  }
  if (dequeue_rows.isEmpty() && enqueue_indexes.isEmpty()) return;

  RemoveTracks(dequeue_rows);
  InsertTracks(static_cast<int>(source_indexes_.count()), enqueue_indexes);

  Q_EMIT ItemCountChanged(ItemCount());

}

void Queue::InsertFirst(const QModelIndexList &source_indexes) {

  if (source_indexes.isEmpty()) return;

  // Tracks which are already in the queue are moved to the beginning.
  QList<int> queued_rows;
  for (const QModelIndex &source_index : source_indexes) {
    const int proxy_row = ProxyRow(source_index.row());
    if (proxy_row != -1) queued_rows << proxy_row;
  }

  RemoveTracks(queued_rows);
  InsertTracks(0, source_indexes);

  Q_EMIT ItemCountChanged(ItemCount());

}

void Queue::InsertTracks(const int row, const QModelIndexList &source_indexes) {

  if (source_indexes.isEmpty()) return;

  QList<QPersistentModelIndex> new_source_indexes;
  new_source_indexes.reserve(source_indexes_.count() + source_indexes.count());
  new_source_indexes << source_indexes_.first(row);
  for (const QModelIndex &source_index : source_indexes) {
    new_source_indexes << QPersistentModelIndex(source_index);
  }
  new_source_indexes << source_indexes_.sliced(row);

  beginInsertRows(QModelIndex(), row, row + static_cast<int>(source_indexes.count()) - 1);
  source_indexes_ = new_source_indexes;
  proxy_rows_valid_ = false;
  endInsertRows();

}

int Queue::PositionOf(const QModelIndex &source_index) const {
  return mapFromSource(source_index).row();
}

bool Queue::is_empty() const { return source_indexes_.isEmpty(); }

int Queue::ItemCount() const { return static_cast<int>(source_indexes_.length()); }

quint64 Queue::GetTotalLength() const { return total_length_ns_; }

void Queue::UpdateTotalLength() {

  timer_update_total_length_->stop();

  quint64 total = 0;

  for (const QPersistentModelIndex &row : std::as_const(source_indexes_)) {
    int id = row.row();

    Q_ASSERT(playlist_->has_item_at(id));

    const qint64 length = playlist_->item_at(id)->EffectiveMetadata().length_nanosec();
    if (length > 0) total += static_cast<quint64>(length);
  }

  total_length_ns_ = total;

  Q_EMIT TotalLengthChanged(total);

}

void Queue::UpdateSummaryText() {

  QString summary;
  int tracks = ItemCount();
  quint64 nanoseconds = GetTotalLength();

  summary += tr("%n track(s)", "", tracks);

  if (nanoseconds > 0) {
    summary += " - [ "_L1 + Utilities::WordyTimeNanosec(nanoseconds) + " ]"_L1;
  }

  Q_EMIT SummaryTextChanged(summary);

}

void Queue::Clear() {

  if (source_indexes_.isEmpty()) return;

  Q_EMIT TracksAboutToBeRemoved(0);
  beginRemoveRows(QModelIndex(), 0, static_cast<int>(source_indexes_.count() - 1));
  source_indexes_.clear();
  proxy_rows_valid_ = false;
  endRemoveRows();
  Q_EMIT TracksRemoved();

  Q_EMIT ItemCountChanged(ItemCount());

}

void Queue::Move(const QList<int> &proxy_rows, int pos) {

  const int count = static_cast<int>(source_indexes_.count());
  const int moved_count = static_cast<int>(proxy_rows.count());

  if (pos == -1) {
    pos = count;
  }

  // The moved items are inserted after the items before the position which are not moved.
  const int start = pos - static_cast<int>(std::count_if(proxy_rows.begin(), proxy_rows.end(), [pos](const int row) { return row < pos; }));

  // Get the new row of each row once, instead of moving the items one at a time, and searching the moved rows for each persistent index.
  QList<int> new_rows(count, -1);
  for (int i = 0; i < moved_count; ++i) {
    new_rows[proxy_rows[i]] = start + i;
  }
  int next_row = 0;
  for (int &new_row : new_rows) {
    if (new_row != -1) continue;
    if (next_row == start) next_row += moved_count;
    new_row = next_row++;
  }

  MoveTracksToRows(new_rows);

}

void Queue::MoveTracksToRows(const QList<int> &new_rows) {

  Q_EMIT layoutAboutToBeChanged();

  const QList<QPersistentModelIndex> old_source_indexes = source_indexes_;
  for (qsizetype row = 0; row < new_rows.count(); ++row) {
    source_indexes_[new_rows[row]] = old_source_indexes[row];
  }
  proxy_rows_valid_ = false;

  // Update persistent indexes
  const QModelIndexList old_indexes = persistentIndexList();
  QModelIndexList new_indexes;
  new_indexes.reserve(old_indexes.count());
  for (const QModelIndex &idx : old_indexes) {
    new_indexes << index(new_rows[idx.row()], idx.column());
  }
  changePersistentIndexList(old_indexes, new_indexes);

  Q_EMIT layoutChanged();

}

void Queue::MoveUp(const QList<int> &proxy_rows) {

  if (proxy_rows.isEmpty() || proxy_rows.first() <= 0 || proxy_rows.last() >= source_indexes_.count()) return;

  QList<int> new_rows(source_indexes_.count());
  std::iota(new_rows.begin(), new_rows.end(), 0);
  // The track above a group of moved rows ends up below the whole group.
  int row_above = -1;
  for (qsizetype i = 0; i < proxy_rows.count(); ++i) {
    const int row = proxy_rows[i];
    if (i == 0 || proxy_rows[i - 1] != row - 1) row_above = row - 1;
    new_rows[row] = row - 1;
    new_rows[row_above] = row;
  }

  MoveTracksToRows(new_rows);

}

void Queue::MoveDown(const QList<int> &proxy_rows) {

  if (proxy_rows.isEmpty() || proxy_rows.first() < 0 || proxy_rows.last() >= source_indexes_.count() - 1) return;

  QList<int> new_rows(source_indexes_.count());
  std::iota(new_rows.begin(), new_rows.end(), 0);
  // The track below a group of moved rows ends up above the whole group.
  int row_below = -1;
  for (qsizetype i = proxy_rows.count() - 1; i >= 0; --i) {
    const int row = proxy_rows[i];
    if (i == proxy_rows.count() - 1 || proxy_rows[i + 1] != row + 1) row_below = row + 1;
    new_rows[row] = row + 1;
    new_rows[row_below] = row;
  }

  MoveTracksToRows(new_rows);

}

QStringList Queue::mimeTypes() const {
  return QStringList() << QLatin1String(kRowsMimetype) << QLatin1String(Playlist::kRowsMimetype);
}

Qt::DropActions Queue::supportedDropActions() const {
  return Qt::MoveAction | Qt::CopyAction | Qt::LinkAction;
}

QMimeData *Queue::mimeData(const QModelIndexList &indexes) const {

  QModelIndexList row_indexes;
  QList<int> rows;
  for (const QModelIndex &idx : indexes) {
    if (idx.column() != 0) continue;

    row_indexes << idx;
    rows << idx.row();
  }

  // The rows are also kept as persistent indexes, the rows can change during the drag.
  QMimeData *data = new QueueRowsMimeData(const_cast<Queue*>(this), row_indexes);

  QBuffer buf;
  if (buf.open(QIODevice::WriteOnly)) {
    QDataStream stream(&buf);
    stream << rows;
    buf.close();
    data->setData(QLatin1String(kRowsMimetype), buf.data());
  }

  return data;

}

// The proxy model asks the playlist by default, which doesn't accept tracks dragged from the queue.
bool Queue::canDropMimeData(const QMimeData *data, Qt::DropAction action, const int row, const int column, const QModelIndex &parent_index) const {
  return QAbstractItemModel::canDropMimeData(data, action, row, column, parent_index);
}

bool Queue::dropMimeData(const QMimeData *data, Qt::DropAction action, const int row, const int column, const QModelIndex &parent_index) {

  Q_UNUSED(column)
  Q_UNUSED(parent_index)

  if (action == Qt::IgnoreAction)
    return false;

  if (data->hasFormat(QLatin1String(kRowsMimetype))) {
    // Dragged from the queue

    // Only rows dragged from this queue can be moved, rows from the queue of another playlist or another instance are different songs, or don't exist here.
    const QueueRowsMimeData *rows_mimedata = qobject_cast<const QueueRowsMimeData*>(data);
    if (!rows_mimedata || rows_mimedata->queue() != this) {
      return false;
    }

    // The rows of the dragged items now, the queue can have changed during the drag.
    QList<int> proxy_rows = rows_mimedata->rows();
    if (proxy_rows.isEmpty()) {
      return false;
    }

    // Make sure we take them in order
    std::stable_sort(proxy_rows.begin(), proxy_rows.end());

    Move(proxy_rows, row);
  }
  else if (data->hasFormat(QLatin1String(Playlist::kRowsMimetype))) {
    // Dragged from the playlist

    // The queue can only contain rows of its own playlist, rows dragged from another playlist or another instance are different songs, or don't exist here.
    const PlaylistRowsMimeData *rows_mimedata = qobject_cast<const PlaylistRowsMimeData*>(data);
    if (!rows_mimedata || !rows_mimedata->playlist() || rows_mimedata->playlist() != sourceModel()) {
      return false;
    }

    // The rows of the dragged items now, the playlist can have changed during the drag.
    const QList<int> source_rows = rows_mimedata->rows();

    QModelIndexList source_indexes;
    for (const int source_row : source_rows) {
      const QModelIndex source_index = sourceModel()->index(source_row, 0);
      // Skip rows that don't exist (anymore), the playlist could have changed during the drag.
      if (!source_index.isValid()) continue;
      // Skip rows that are already in the queue.
      if (ContainsSourceRow(source_row)) continue;

      source_indexes << source_index;
    }

    if (!source_indexes.isEmpty()) {
      InsertTracks(row == -1 ? static_cast<int>(source_indexes_.count()) : row, source_indexes);
      Q_EMIT ItemCountChanged(ItemCount());
    }
  }

  return true;

}

Qt::ItemFlags Queue::flags(const QModelIndex &idx) const {

  Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;

  if (idx.isValid()) {
    flags |= Qt::ItemIsDragEnabled;
  }
  else {
    flags |= Qt::ItemIsDropEnabled;
  }

  return flags;

}

int Queue::PeekNext() const {

  if (source_indexes_.isEmpty()) return -1;
  return source_indexes_.first().row();

}

int Queue::TakeNext() {

  if (source_indexes_.isEmpty()) return -1;

  Q_EMIT TracksAboutToBeRemoved(0);
  beginRemoveRows(QModelIndex(), 0, 0);
  int ret = source_indexes_.takeFirst().row();
  proxy_rows_valid_ = false;
  endRemoveRows();
  Q_EMIT TracksRemoved();

  Q_EMIT ItemCountChanged(ItemCount());

  return ret;

}

QVariant Queue::headerData(int section, Qt::Orientation orientation, int role) const {
  Q_UNUSED(section);
  Q_UNUSED(orientation);
  Q_UNUSED(role);
  return QVariant();
}

void Queue::Remove(QList<int> &proxy_rows) {

  RemoveTracks(proxy_rows);

  Q_EMIT ItemCountChanged(ItemCount());

}

void Queue::RemoveTracks(QList<int> &proxy_rows) {

  // Remove the rows in descending order so the remaining row numbers stay valid, removing contiguous rows together.
  // The removal signals update the views and the playlist, so no layout change is emitted.
  // Rows which don't exist are skipped first, so they don't make the rows next to them be skipped too.
  const qsizetype row_count = source_indexes_.count();
  proxy_rows.erase(std::remove_if(proxy_rows.begin(), proxy_rows.end(), [row_count](const int row) { return row < 0 || row >= row_count; }), proxy_rows.end());
  std::sort(proxy_rows.begin(), proxy_rows.end(), std::greater<int>());
  proxy_rows.erase(std::unique(proxy_rows.begin(), proxy_rows.end()), proxy_rows.end());

  if (proxy_rows.isEmpty()) return;

  Q_EMIT TracksAboutToBeRemoved(proxy_rows.last());

  qsizetype i = 0;
  while (i < proxy_rows.count()) {
    const int last = proxy_rows[i];
    int first = last;
    ++i;
    while (i < proxy_rows.count() && proxy_rows[i] == first - 1) {
      first = proxy_rows[i];
      ++i;
    }
    beginRemoveRows(QModelIndex(), first, last);
    source_indexes_.remove(first, last - first + 1);
    proxy_rows_valid_ = false;
    endRemoveRows();
  }

  Q_EMIT TracksRemoved();

}
