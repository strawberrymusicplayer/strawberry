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

#ifndef SIMPLETREEITEM_H
#define SIMPLETREEITEM_H

#include "config.h"

#include <utility>

#include <QtGlobal>
#include <QList>
#include <QString>

#include "simpletreemodel.h"

template<typename T>
class SimpleTreeItem {
 public:
  explicit SimpleTreeItem(SimpleTreeModel<T> *_model);  // For the root item
  // The subclass passes itself as self, the item isn't constructed as T yet, so this can't be cast to T here.
  explicit SimpleTreeItem(T *self, T *_parent = nullptr);
  virtual ~SimpleTreeItem();

  void InsertNotify(T *_parent);
  void DeleteNotify(const int child_row);
  void ClearNotify();
  void ChangedNotify();

  void Delete(const int child_row);

  QString DisplayText() const { return display_text; }
  QString SortText() const { return sort_text; }

  QString container_key;
  QString sort_text;
  QString display_text;

  int row;

  T *parent;
  QList<T*> children;

  SimpleTreeModel<T> *model;

 private:
  // The item owns its children, a copy would delete them again.
  Q_DISABLE_COPY_MOVE(SimpleTreeItem)

  T *TakeChild(const int child_row);
  void SetModel(SimpleTreeModel<T> *_model);
};

template<typename T>
SimpleTreeItem<T>::SimpleTreeItem(SimpleTreeModel<T> *_model)
    : row(0),
      parent(nullptr),
      model(_model) {}

template<typename T>
SimpleTreeItem<T>::SimpleTreeItem(T *self, T *_parent)
    : row(0),
      parent(_parent),
      model(_parent ? _parent->model : nullptr) {

  Q_ASSERT(static_cast<SimpleTreeItem<T>*>(self) == this);

  if (parent) {
    row = static_cast<int>(parent->children.count());
    parent->children << self;
  }

}

template<typename T>
SimpleTreeItem<T>::~SimpleTreeItem() {
  qDeleteAll(children);
}

// Removes the child at child_row without deleting it, and adjusts the row numbers of the children below it.
template<typename T>
T *SimpleTreeItem<T>::TakeChild(const int child_row) {

  T *child = children.takeAt(child_row);
  for (int i = child_row; i < children.count(); ++i) {
    children[i]->row--;
  }

  return child;

}

// Sets the model of the item and all items below it, which is the model of the tree they are in.
template<typename T>
void SimpleTreeItem<T>::SetModel(SimpleTreeModel<T> *_model) {

  model = _model;
  for (T *child : std::as_const(children)) {
    SimpleTreeItem<T> *child_item = child;
    child_item->SetModel(_model);
  }

}

template<typename T>
void SimpleTreeItem<T>::InsertNotify(T *_parent) {

  if (!_parent || _parent == parent) return;

  // The item can't be moved below itself, it would be removed from the tree with the new parent.
  for (const T *ancestor = _parent; ancestor; ancestor = ancestor->parent) {
    if (ancestor == static_cast<T*>(this)) return;
  }

  // An item which is already in the tree is moved, otherwise it would be in the children of both parents, and be deleted by both.
  if (parent) {
    T *old_parent = parent;
    SimpleTreeItem<T> *old_parent_item = old_parent;
    if (row < 0 || row >= old_parent->children.count() || old_parent->children.at(row) != static_cast<T*>(this)) return;
    // A parent which is not in a model yet has no model to notify.
    if (old_parent->model) old_parent->model->BeginDelete(old_parent, row, row);
    old_parent_item->TakeChild(row);
    if (old_parent->model) old_parent->model->EndDelete();
  }

  // The items below it are moved with it, also to the model of the new parent.
  parent = _parent;
  SetModel(parent->model);
  row = static_cast<int>(parent->children.count());

  if (model) model->BeginInsert(parent, row, row);
  parent->children << static_cast<T*>(this);
  if (model) model->EndInsert();

}

template<typename T>
void SimpleTreeItem<T>::DeleteNotify(const int child_row) {

  if (child_row < 0 || child_row >= children.count()) return;

  model->BeginDelete(static_cast<T*>(this), child_row, child_row);
  delete TakeChild(child_row);
  model->EndDelete();

}

template<typename T>
void SimpleTreeItem<T>::ClearNotify() {

  if (children.isEmpty()) return;

  model->BeginDelete(static_cast<T*>(this), 0, static_cast<int>(children.count()) - 1);
  qDeleteAll(children);
  children.clear();
  model->EndDelete();

}

template<typename T>
void SimpleTreeItem<T>::ChangedNotify() {
  model->EmitDataChanged(static_cast<T*>(this));
}

template<typename T>
void SimpleTreeItem<T>::Delete(const int child_row) {

  if (child_row < 0 || child_row >= children.count()) return;

  delete TakeChild(child_row);

}

#endif  // SIMPLETREEITEM_H
