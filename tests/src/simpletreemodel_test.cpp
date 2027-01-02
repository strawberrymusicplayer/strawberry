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

#include "config.h"

#include "gtest_include.h"

#include <type_traits>

#include <QList>
#include <QString>
#include <QModelIndex>
#include <QSignalSpy>
#include <QAbstractItemModelTester>

#include "models/simpletreeitem.h"
#include "models/simpletreemodel.h"

namespace {

class TestItem : public SimpleTreeItem<TestItem> {
 public:
  explicit TestItem(SimpleTreeModel<TestItem> *_model) : SimpleTreeItem<TestItem>(_model) {}
  explicit TestItem(TestItem *_parent = nullptr) : SimpleTreeItem<TestItem>(this, _parent) {}
};

class TestModel : public SimpleTreeModel<TestItem> {
 public:
  explicit TestModel(QObject *_parent = nullptr) : SimpleTreeModel<TestItem>(new TestItem(this), _parent) {}
  ~TestModel() override { delete root_; }

  QVariant data(const QModelIndex &idx, const int role) const override {
    Q_UNUSED(idx)
    Q_UNUSED(role)
    return QVariant();
  }

  TestItem *root() const { return root_; }

  // An index for the second column, like a proxy model or view could make it.
  QModelIndex SecondColumnIndex(TestItem *item) const { return createIndex(item->row, 1, item); }
};

static_assert(!std::is_copy_constructible_v<TestItem>);
static_assert(!std::is_copy_assignable_v<TestItem>);

class SimpleTreeModelTest : public ::testing::Test {
 protected:
  void SetUp() override {
    tester_ = new QAbstractItemModelTester(&model_, QAbstractItemModelTester::FailureReportingMode::Fatal, &model_);
    first_ = new TestItem(model_.root());
    second_ = new TestItem(model_.root());
    first_child_ = new TestItem(first_);
  }

  TestModel model_;
  QAbstractItemModelTester *tester_ = nullptr;
  TestItem *first_ = nullptr;
  TestItem *second_ = nullptr;
  TestItem *first_child_ = nullptr;
};

// Regression test: the row of an item created without a parent was not initialized.
TEST(SimpleTreeItemTest, ItemWithoutParentHasRowZero) {

  TestItem item;
  EXPECT_EQ(0, item.row);
  EXPECT_EQ(nullptr, item.parent);

}

TEST_F(SimpleTreeModelTest, ChildrenHaveTheirRows) {

  EXPECT_EQ(2, model_.rowCount(QModelIndex()));
  EXPECT_EQ(0, first_->row);
  EXPECT_EQ(1, second_->row);
  EXPECT_EQ(first_, model_.IndexToItem(model_.index(0, 0)));
  EXPECT_EQ(first_child_, model_.IndexToItem(model_.index(0, 0, model_.index(0, 0))));

}

// Regression test: the column was ignored, so other columns than the first had the same rows and children.
TEST_F(SimpleTreeModelTest, OnlyFirstColumnHasIndexesAndChildren) {

  EXPECT_FALSE(model_.index(0, 1).isValid());
  EXPECT_FALSE(model_.index(0, -1).isValid());

  const QModelIndex first_index = model_.index(0, 0);
  EXPECT_EQ(1, model_.rowCount(first_index));
  EXPECT_TRUE(model_.hasChildren(first_index));
  EXPECT_TRUE(model_.index(0, 0, first_index).isValid());

  const QModelIndex second_column_index = model_.SecondColumnIndex(first_);
  ASSERT_TRUE(second_column_index.isValid());
  EXPECT_EQ(0, model_.rowCount(second_column_index));
  EXPECT_FALSE(model_.hasChildren(second_column_index));
  EXPECT_FALSE(model_.index(0, 0, second_column_index).isValid());

}

TEST_F(SimpleTreeModelTest, DeleteNotifyRemovesRowAndAdjustsRows) {

  QSignalSpy spy_removed(&model_, &QAbstractItemModel::rowsRemoved);
  model_.root()->DeleteNotify(0);

  ASSERT_EQ(1, spy_removed.count());
  EXPECT_EQ(0, spy_removed.at(0).at(1).toInt());
  EXPECT_EQ(0, spy_removed.at(0).at(2).toInt());
  EXPECT_EQ(1, model_.rowCount(QModelIndex()));
  EXPECT_EQ(second_, model_.root()->children.first());
  EXPECT_EQ(0, second_->row);

}

// Regression test: a row outside of the children asserted, or was undefined behaviour in release builds.
TEST_F(SimpleTreeModelTest, DeleteWithInvalidRowDoesNothing) {

  QSignalSpy spy_about_to_be_removed(&model_, &QAbstractItemModel::rowsAboutToBeRemoved);
  model_.root()->DeleteNotify(-1);
  model_.root()->DeleteNotify(2);
  model_.root()->Delete(-1);
  model_.root()->Delete(2);

  EXPECT_EQ(0, spy_about_to_be_removed.count());
  EXPECT_EQ(2, model_.rowCount(QModelIndex()));

}

TEST_F(SimpleTreeModelTest, ClearNotifyRemovesAllRows) {

  QSignalSpy spy_removed(&model_, &QAbstractItemModel::rowsRemoved);
  model_.root()->ClearNotify();
  model_.root()->ClearNotify();

  ASSERT_EQ(1, spy_removed.count());
  EXPECT_EQ(0, spy_removed.at(0).at(1).toInt());
  EXPECT_EQ(1, spy_removed.at(0).at(2).toInt());
  EXPECT_EQ(0, model_.rowCount(QModelIndex()));

}

TEST_F(SimpleTreeModelTest, InsertNotifyAppendsItem) {

  QSignalSpy spy_inserted(&model_, &QAbstractItemModel::rowsInserted);
  TestItem *item = new TestItem();
  item->InsertNotify(model_.root());

  ASSERT_EQ(1, spy_inserted.count());
  EXPECT_EQ(2, spy_inserted.at(0).at(1).toInt());
  EXPECT_EQ(2, spy_inserted.at(0).at(2).toInt());
  EXPECT_EQ(2, item->row);
  EXPECT_EQ(model_.root(), item->parent);
  EXPECT_EQ(item, model_.IndexToItem(model_.index(2, 0)));

}

// Regression test: an item which already had a parent was added to the new parent, but stayed in the children of the old parent, so it was deleted twice.
TEST_F(SimpleTreeModelTest, InsertNotifyMovesItemFromOldParent) {

  QSignalSpy spy_removed(&model_, &QAbstractItemModel::rowsRemoved);
  QSignalSpy spy_inserted(&model_, &QAbstractItemModel::rowsInserted);
  first_->InsertNotify(second_);

  EXPECT_EQ(1, spy_removed.count());
  EXPECT_EQ(1, spy_inserted.count());
  ASSERT_EQ(1, model_.root()->children.count());
  EXPECT_EQ(second_, model_.root()->children.first());
  EXPECT_EQ(0, second_->row);
  ASSERT_EQ(1, second_->children.count());
  EXPECT_EQ(first_, second_->children.first());
  EXPECT_EQ(second_, first_->parent);
  EXPECT_EQ(0, first_->row);
  EXPECT_EQ(first_child_, first_->children.first());

  // Inserting it in the same parent again doesn't change anything.
  first_->InsertNotify(second_);
  EXPECT_EQ(1, second_->children.count());
  EXPECT_EQ(1, spy_inserted.count());

}

// Regression test: the items below a moved item kept the model of the old parent.
TEST_F(SimpleTreeModelTest, InsertNotifyMovesItemsBelowToNewModel) {

  TestModel other_model;
  QAbstractItemModelTester other_tester(&other_model, QAbstractItemModelTester::FailureReportingMode::Fatal);
  first_->InsertNotify(other_model.root());

  EXPECT_EQ(1, model_.rowCount(QModelIndex()));
  EXPECT_EQ(1, other_model.rowCount(QModelIndex()));
  EXPECT_EQ(&other_model, first_->model);
  EXPECT_EQ(&other_model, first_child_->model);

  QSignalSpy spy_data_changed(&other_model, &QAbstractItemModel::dataChanged);
  first_child_->ChangedNotify();
  EXPECT_EQ(1, spy_data_changed.count());

}

// An item which is inserted with items below it, which were created without a model, gets the model for all of them.
TEST_F(SimpleTreeModelTest, InsertNotifySetsModelOfItemsBelow) {

  TestItem *item = new TestItem();
  TestItem *child = new TestItem(item);
  ASSERT_EQ(nullptr, child->model);

  item->InsertNotify(model_.root());

  EXPECT_EQ(&model_, item->model);
  EXPECT_EQ(&model_, child->model);

}

// Regression test: moving an item from a parent which was not in a model dereferenced the model of the parent.
TEST_F(SimpleTreeModelTest, InsertNotifyMovesItemFromParentWithoutModel) {

  TestItem item;
  TestItem *child = new TestItem(&item);
  ASSERT_EQ(nullptr, item.model);

  QSignalSpy spy_inserted(&model_, &QAbstractItemModel::rowsInserted);
  child->InsertNotify(model_.root());

  EXPECT_TRUE(item.children.isEmpty());
  EXPECT_EQ(model_.root(), child->parent);
  EXPECT_EQ(&model_, child->model);
  EXPECT_EQ(2, child->row);
  EXPECT_EQ(1, spy_inserted.count());

}

// An item can be moved to a parent which is not in a model yet, without notifying a model.
TEST_F(SimpleTreeModelTest, InsertNotifyMovesItemToParentWithoutModel) {

  TestItem item;
  QSignalSpy spy_removed(&model_, &QAbstractItemModel::rowsRemoved);
  second_->InsertNotify(&item);

  EXPECT_EQ(1, spy_removed.count());
  EXPECT_EQ(1, model_.rowCount(QModelIndex()));
  ASSERT_EQ(1, item.children.count());
  EXPECT_EQ(second_, item.children.first());
  EXPECT_EQ(nullptr, second_->model);
  EXPECT_EQ(0, second_->row);

}

// An item can't be moved below itself, which would remove it from the tree.
TEST_F(SimpleTreeModelTest, InsertNotifyBelowItselfDoesNothing) {

  QSignalSpy spy_removed(&model_, &QAbstractItemModel::rowsRemoved);
  first_->InsertNotify(first_child_);
  first_->InsertNotify(first_);

  EXPECT_EQ(0, spy_removed.count());
  EXPECT_EQ(model_.root(), first_->parent);
  EXPECT_EQ(first_, first_child_->parent);
  EXPECT_EQ(2, model_.rowCount(QModelIndex()));

}

TEST_F(SimpleTreeModelTest, ChangedNotifyEmitsDataChanged) {

  QSignalSpy spy_data_changed(&model_, &QAbstractItemModel::dataChanged);
  second_->ChangedNotify();

  ASSERT_EQ(1, spy_data_changed.count());
  EXPECT_EQ(second_, model_.IndexToItem(spy_data_changed.at(0).at(0).toModelIndex()));

}

}  // namespace
