/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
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

#include <QWidget>
#include <QMimeData>
#include <QMetaMethod>
#include <QTreeView>
#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QtEvents>

#include "autoexpandingtreeview.h"
#include "core/mimedata.h"

AutoExpandingTreeView::AutoExpandingTreeView(QWidget *parent)
    : QTreeView(parent),
      auto_open_(false),
      add_on_double_click_(true),
      ignore_next_click_(false) {

  setExpandsOnDoubleClick(true);
  setAnimated(true);

  QObject::connect(this, &AutoExpandingTreeView::expanded, this, &AutoExpandingTreeView::ItemExpanded);
  QObject::connect(this, &AutoExpandingTreeView::clicked, this, &AutoExpandingTreeView::ItemClicked);
  QObject::connect(this, &AutoExpandingTreeView::doubleClicked, this, &AutoExpandingTreeView::ItemDoubleClicked);

}

void AutoExpandingTreeView::ItemExpanded(const QModelIndex &idx) {
  if (model()->rowCount(idx) == 1 && auto_open_)
    expand(model()->index(0, 0, idx));
}

void AutoExpandingTreeView::ItemClicked(const QModelIndex &idx) {

  if (ignore_next_click_) {
    ignore_next_click_ = false;
    return;
  }

  setExpanded(idx, !isExpanded(idx));

}

void AutoExpandingTreeView::ItemDoubleClicked(const QModelIndex &idx) {

  // The release of a double-click is not a click, except while the view is animating (see mouseDoubleClickEvent()), and the Enter key emits doubleClicked without a release, so the next click is not ignored.
  if (add_on_double_click_ && IsAddToPlaylistConnected()) {
    QMimeData *q_mimedata = model()->mimeData(QModelIndexList() << idx);
    if (MimeData *mimedata = qobject_cast<MimeData*>(q_mimedata)) {
      mimedata->from_doubleclick_ = true;
    }
    Q_EMIT AddToPlaylistSignal(q_mimedata);
  }

}

void AutoExpandingTreeView::mousePressEvent(QMouseEvent *event) {

  // A click with a modifier selects the item without expanding it, it's decided on each press, so it's not left set when the release is on another item.
  ignore_next_click_ = event->modifiers() != Qt::NoModifier;

  QTreeView::mousePressEvent(event);

  // enqueue to playlist with middleClick
  if (event->button() == Qt::MiddleButton && IsAddToPlaylistConnected()) {
    QMimeData *q_mimedata = model()->mimeData(selectedIndexes());
    if (MimeData *mimedata = qobject_cast<MimeData*>(q_mimedata)) {
      mimedata->enqueue_now_ = true;
    }
    Q_EMIT AddToPlaylistSignal(q_mimedata);
  }

}

bool AutoExpandingTreeView::IsAddToPlaylistConnected() const {
  return isSignalConnected(QMetaMethod::fromSignal(&AutoExpandingTreeView::AddToPlaylistSignal));
}

void AutoExpandingTreeView::mouseDoubleClickEvent(QMouseEvent *event) {

  State p_state = state();
  QModelIndex idx = indexAt(event->pos());

  QTreeView::mouseDoubleClickEvent(event);

  // If the p_state was the "AnimatingState", then the base class's
  // "mouseDoubleClickEvent" method just did nothing, hence the "doubleClicked" signal is not emitted. So let's do it ourselves.
  // The base class didn't mark the release as the release of a double-click either, with styles which expand items on the release (macOS) it's a click, which is ignored to keep the item expanded by the first click.
  if (idx.isValid() && p_state == AnimatingState) {
    ignore_next_click_ = true;
    Q_EMIT doubleClicked(idx);
  }

}

void AutoExpandingTreeView::keyPressEvent(QKeyEvent *e) {

  switch (e->key()) {
    case Qt::Key_Backspace:
    case Qt::Key_Escape:{
      Q_EMIT FocusOnFilterSignal(e);
      e->accept();
      break;
    }
    case Qt::Key_Left:{
      // Set focus on the root of the current branch
      const QModelIndex idx = currentIndex();
      if (idx.isValid() && idx.parent() != rootIndex() && (!isExpanded(idx) || model()->rowCount(idx) == 0)) {
        setCurrentIndex(idx.parent());
        setFocus();
        e->accept();
        // QTreeView would also collapse the parent, which is the current item now.
        return;
      }
      break;
    }
    default:
      break;
  }

  QTreeView::keyPressEvent(e);

}

void AutoExpandingTreeView::UpAndFocus() {
  setCurrentIndex(moveCursor(QAbstractItemView::MoveUp, Qt::NoModifier));
  setFocus();
}

void AutoExpandingTreeView::DownAndFocus() {
  setCurrentIndex(moveCursor(QAbstractItemView::MoveDown, Qt::NoModifier));
  setFocus();
}

void AutoExpandingTreeView::currentChanged(const QModelIndex &current_index, const QModelIndex &previous_index) {

  QTreeView::currentChanged(current_index, previous_index);

  // Ensure the newly selected item is visible after keyboard navigation.
  // This fixes the issue where the cursor highlight disappears off-screen when using arrow keys to navigate through expanded lists.
  if (current_index.isValid()) {
    const QRect current_index_rect = visualRect(current_index);
    const QRect viewport_rect = viewport()->rect();

    // Calculate if we need to scroll to keep the item visible
    // If the item extends below the viewport, scroll it to the bottom
    // If the item extends above the viewport, scroll it to the top
    if (current_index_rect.bottom() > viewport_rect.bottom()) {
      scrollTo(current_index, QAbstractItemView::PositionAtBottom);
    }
    else if (current_index_rect.top() < viewport_rect.top()) {
      scrollTo(current_index, QAbstractItemView::PositionAtTop);
    }
  }

}
