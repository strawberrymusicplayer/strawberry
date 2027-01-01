/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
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


#include "gtest_include.h"

#include "test_utils.h"
#include "models/mergedproxymodel.h"

#include <utility>

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QMimeData>
#include <QStandardItemModel>
#include <QSignalSpy>
#include <QStringListModel>
#include <QPersistentModelIndex>

using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static,returning-void-expression,function-args-by-value

class MergedProxyModelTest : public ::testing::Test {
 protected:
  void SetUp() override {
    merged_.setSourceModel(&source_);
  }

  QStandardItemModel source_;  // NOLINT(cppcoreguidelines-non-private-member-variables-in-classes)
  MergedProxyModel merged_;  // NOLINT(cppcoreguidelines-non-private-member-variables-in-classes)

};

TEST_F(MergedProxyModelTest, Flat) {

  source_.appendRow(new QStandardItem(u"one"_s));
  source_.appendRow(new QStandardItem(u"two"_s));

  ASSERT_EQ(2, merged_.rowCount(QModelIndex()));
  QModelIndex one_i = merged_.index(0, 0, QModelIndex());
  QModelIndex two_i = merged_.index(1, 0, QModelIndex());

  EXPECT_EQ(u"one"_s, one_i.data().toString());
  EXPECT_EQ(u"two"_s, two_i.data().toString());
  EXPECT_FALSE(merged_.parent(one_i).isValid());
  EXPECT_FALSE(merged_.hasChildren(one_i));

}

TEST_F(MergedProxyModelTest, Tree) {

  QStandardItem *one = new QStandardItem(u"one"_s);
  QStandardItem *two = new QStandardItem(u"two"_s);
  source_.appendRow(one);
  one->appendRow(two);

  ASSERT_EQ(1, merged_.rowCount(QModelIndex()));
  QModelIndex one_i = merged_.index(0, 0, QModelIndex());

  ASSERT_EQ(1, merged_.rowCount(one_i));
  QModelIndex two_i = merged_.index(0, 0, one_i);

  EXPECT_EQ(u"one"_s, one_i.data().toString());
  EXPECT_EQ(u"two"_s, two_i.data().toString());
  EXPECT_EQ(u"one"_s, two_i.parent().data().toString());

}

TEST_F(MergedProxyModelTest, Merged) {

  source_.appendRow(new QStandardItem(u"one"_s));

  QStandardItemModel submodel;
  submodel.appendRow(new QStandardItem(u"two"_s));

  merged_.AddSubModel(source_.index(0, 0, QModelIndex()), &submodel);

  ASSERT_EQ(1, merged_.rowCount(QModelIndex()));
  QModelIndex one_i = merged_.index(0, 0, QModelIndex());

  EXPECT_EQ(u"one"_s, merged_.data(one_i).toString());
  EXPECT_TRUE(merged_.hasChildren(one_i));

  ASSERT_EQ(1, merged_.rowCount(one_i));
  QModelIndex two_i = merged_.index(0, 0, one_i);

  EXPECT_EQ(u"two"_s, merged_.data(two_i).toString());
  EXPECT_EQ(0, merged_.rowCount(two_i));
  EXPECT_FALSE(merged_.hasChildren(two_i));

}

TEST_F(MergedProxyModelTest, SourceInsert) {

  QSignalSpy before_spy(&merged_, &MergedProxyModel::rowsAboutToBeInserted);
  QSignalSpy after_spy(&merged_, &MergedProxyModel::rowsInserted);

  source_.appendRow(new QStandardItem(u"one"_s));

  ASSERT_EQ(1, before_spy.count());
  ASSERT_EQ(1, after_spy.count());
  EXPECT_FALSE(before_spy[0][0].toModelIndex().isValid());
  EXPECT_EQ(0, before_spy[0][1].toInt());
  EXPECT_EQ(0, before_spy[0][2].toInt());
  EXPECT_FALSE(after_spy[0][0].toModelIndex().isValid());
  EXPECT_EQ(0, after_spy[0][1].toInt());
  EXPECT_EQ(0, after_spy[0][2].toInt());

}

TEST_F(MergedProxyModelTest, SourceRemove) {

  source_.appendRow(new QStandardItem(u"one"_s));

  QSignalSpy before_spy(&merged_, &MergedProxyModel::rowsAboutToBeRemoved);
  QSignalSpy after_spy(&merged_, &MergedProxyModel::rowsRemoved);

  source_.removeRow(0, QModelIndex());

  ASSERT_EQ(1, before_spy.count());
  ASSERT_EQ(1, after_spy.count());
  EXPECT_FALSE(before_spy[0][0].toModelIndex().isValid());
  EXPECT_EQ(0, before_spy[0][1].toInt());
  EXPECT_EQ(0, before_spy[0][2].toInt());
  EXPECT_FALSE(after_spy[0][0].toModelIndex().isValid());
  EXPECT_EQ(0, after_spy[0][1].toInt());
  EXPECT_EQ(0, after_spy[0][2].toInt());

}

// Regression test: the changed roles were left out, so the views updated everything for the item.
TEST_F(MergedProxyModelTest, DataChangedKeepsRoles) {

  source_.appendRow(new QStandardItem(u"one"_s));
  QStandardItemModel submodel;
  submodel.appendRow(new QStandardItem(u"two"_s));
  merged_.AddSubModel(source_.index(0, 0, QModelIndex()), &submodel);
  const QModelIndex one_i = merged_.index(0, 0, QModelIndex());
  const QModelIndex two_i = merged_.index(0, 0, one_i);

  QSignalSpy spy(&merged_, &MergedProxyModel::dataChanged);
  const QList<int> roles = QList<int>() << Qt::ToolTipRole;

  Q_EMIT source_.dataChanged(source_.index(0, 0), source_.index(0, 0), roles);
  ASSERT_EQ(1, spy.count());
  EXPECT_EQ(one_i, spy[0][0].toModelIndex());
  EXPECT_EQ(one_i, spy[0][1].toModelIndex());
  EXPECT_EQ(roles, spy[0][2].value<QList<int>>());

  Q_EMIT submodel.dataChanged(submodel.index(0, 0), submodel.index(0, 0), roles);
  ASSERT_EQ(2, spy.count());
  EXPECT_EQ(two_i, spy[1][0].toModelIndex());
  EXPECT_EQ(two_i, spy[1][1].toModelIndex());
  EXPECT_EQ(roles, spy[1][2].value<QList<int>>());

}

TEST_F(MergedProxyModelTest, SubInsert) {

  source_.appendRow(new QStandardItem(u"one"_s));
  QStandardItemModel submodel;
  merged_.AddSubModel(source_.index(0, 0, QModelIndex()), &submodel);

  QSignalSpy before_spy(&merged_, &MergedProxyModel::rowsAboutToBeInserted);
  QSignalSpy after_spy(&merged_, &MergedProxyModel::rowsInserted);

  submodel.appendRow(new QStandardItem(u"two"_s));

  ASSERT_EQ(1, before_spy.count());
  ASSERT_EQ(1, after_spy.count());
  EXPECT_EQ(u"one"_s, before_spy[0][0].toModelIndex().data());
  EXPECT_EQ(0, before_spy[0][1].toInt());
  EXPECT_EQ(0, before_spy[0][2].toInt());
  EXPECT_EQ(u"one"_s, after_spy[0][0].toModelIndex().data());
  EXPECT_EQ(0, after_spy[0][1].toInt());
  EXPECT_EQ(0, after_spy[0][2].toInt());

}

TEST_F(MergedProxyModelTest, SubRemove) {

  source_.appendRow(new QStandardItem(u"one"_s));
  QStandardItemModel submodel;
  merged_.AddSubModel(source_.index(0, 0, QModelIndex()), &submodel);

  submodel.appendRow(new QStandardItem(u"two"_s));

  QSignalSpy before_spy(&merged_, &MergedProxyModel::rowsAboutToBeRemoved);
  QSignalSpy after_spy(&merged_, &MergedProxyModel::rowsRemoved);

  submodel.removeRow(0, QModelIndex());

  ASSERT_EQ(1, before_spy.count());
  ASSERT_EQ(1, after_spy.count());
  EXPECT_EQ(u"one"_s, before_spy[0][0].toModelIndex().data());
  EXPECT_EQ(0, before_spy[0][1].toInt());
  EXPECT_EQ(0, before_spy[0][2].toInt());
  EXPECT_EQ(u"one"_s, after_spy[0][0].toModelIndex().data());
  EXPECT_EQ(0, after_spy[0][1].toInt());
  EXPECT_EQ(0, after_spy[0][2].toInt());

}

// Regression test: removing a submodel must remove its rows from the proxy, and stop forwarding its signals.
TEST_F(MergedProxyModelTest, RemoveSubModel) {

  source_.appendRow(new QStandardItem(u"one"_s));
  QStandardItemModel submodel;
  submodel.appendRow(new QStandardItem(u"two"_s));
  submodel.appendRow(new QStandardItem(u"three"_s));
  merged_.AddSubModel(source_.index(0, 0, QModelIndex()), &submodel);

  const QModelIndex one_i = merged_.index(0, 0, QModelIndex());
  ASSERT_EQ(2, merged_.rowCount(one_i));
  const QPersistentModelIndex two_p(merged_.index(0, 0, one_i));

  QSignalSpy before_spy(&merged_, &MergedProxyModel::rowsAboutToBeRemoved);
  QSignalSpy after_spy(&merged_, &MergedProxyModel::rowsRemoved);

  merged_.RemoveSubModel(source_.index(0, 0, QModelIndex()));

  ASSERT_EQ(1, before_spy.count());
  ASSERT_EQ(1, after_spy.count());
  EXPECT_EQ(u"one"_s, before_spy[0][0].toModelIndex().data());
  EXPECT_EQ(0, before_spy[0][1].toInt());
  EXPECT_EQ(1, before_spy[0][2].toInt());
  EXPECT_EQ(0, merged_.rowCount(one_i));
  EXPECT_FALSE(two_p.isValid());

  // The submodel is no longer connected.
  QSignalSpy insert_spy(&merged_, &MergedProxyModel::rowsAboutToBeInserted);
  submodel.appendRow(new QStandardItem(u"four"_s));
  EXPECT_EQ(0, insert_spy.count());
  EXPECT_EQ(0, merged_.rowCount(one_i));

}

// Regression test: a submodel that is deleted before it is removed must be forgotten, without the proxy using it anymore.
TEST_F(MergedProxyModelTest, DeletedSubModel) {

  source_.appendRow(new QStandardItem(u"one"_s));
  QStandardItemModel *submodel = new QStandardItemModel;
  submodel->appendRow(new QStandardItem(u"two"_s));
  merged_.AddSubModel(source_.index(0, 0, QModelIndex()), submodel);
  ASSERT_EQ(1, merged_.rowCount(merged_.index(0, 0, QModelIndex())));

  delete submodel;

  const QModelIndex one_i = merged_.index(0, 0, QModelIndex());
  EXPECT_EQ(u"one"_s, one_i.data());
  EXPECT_EQ(0, merged_.rowCount(one_i));
  EXPECT_FALSE(merged_.hasChildren(one_i));

  // Removing it afterwards does nothing.
  merged_.RemoveSubModel(source_.index(0, 0, QModelIndex()));
  EXPECT_EQ(0, merged_.rowCount(one_i));

}

// Regression test: a layout change in a submodel must be forwarded, and move the proxy's persistent indexes with their items.
TEST_F(MergedProxyModelTest, SubModelLayoutChange) {

  source_.appendRow(new QStandardItem(u"one"_s));
  QStandardItemModel submodel;
  submodel.appendRow(new QStandardItem(u"b"_s));
  submodel.appendRow(new QStandardItem(u"a"_s));
  merged_.AddSubModel(source_.index(0, 0, QModelIndex()), &submodel);

  const QModelIndex one_i = merged_.index(0, 0, QModelIndex());
  const QPersistentModelIndex b_p(merged_.index(0, 0, one_i));
  const QPersistentModelIndex a_p(merged_.index(1, 0, one_i));
  ASSERT_EQ(u"b"_s, b_p.data());
  ASSERT_EQ(u"a"_s, a_p.data());

  QSignalSpy before_spy(&merged_, &MergedProxyModel::layoutAboutToBeChanged);
  QSignalSpy after_spy(&merged_, &MergedProxyModel::layoutChanged);

  submodel.sort(0);

  EXPECT_EQ(1, before_spy.count());
  EXPECT_EQ(1, after_spy.count());
  EXPECT_EQ(1, b_p.row());
  EXPECT_EQ(u"b"_s, b_p.data());
  EXPECT_EQ(0, a_p.row());
  EXPECT_EQ(u"a"_s, a_p.data());
  EXPECT_EQ(u"a"_s, merged_.index(0, 0, one_i).data());
  EXPECT_EQ(u"b"_s, merged_.index(1, 0, one_i).data());

}

// Regression test: inserting rows in the source model before a merge point must keep the merge point's persistent index mapped to the same item, with the submodel's rows under it.
TEST_F(MergedProxyModelTest, SourceInsertBeforeMergePoint) {

  source_.appendRow(new QStandardItem(u"one"_s));
  QStandardItemModel submodel;
  submodel.appendRow(new QStandardItem(u"two"_s));
  merged_.AddSubModel(source_.index(0, 0, QModelIndex()), &submodel);

  const QPersistentModelIndex one_p(merged_.index(0, 0, QModelIndex()));
  const QPersistentModelIndex two_p(merged_.index(0, 0, one_p));
  ASSERT_EQ(u"two"_s, two_p.data());

  source_.insertRow(0, new QStandardItem(u"zero"_s));

  ASSERT_EQ(1, one_p.row());
  EXPECT_EQ(u"one"_s, one_p.data());
  EXPECT_EQ(source_.index(1, 0, QModelIndex()), merged_.mapToSource(one_p));
  ASSERT_EQ(1, merged_.rowCount(one_p));
  EXPECT_EQ(u"two"_s, merged_.index(0, 0, one_p).data());
  EXPECT_EQ(u"two"_s, two_p.data());
  EXPECT_EQ(one_p, two_p.parent());
  EXPECT_EQ(0, merged_.rowCount(merged_.index(0, 0, QModelIndex())));

}

// Only the mappings of the items that moved are updated, the proxy indexes must still follow all the items.
TEST_F(MergedProxyModelTest, IndexesFollowItemsWhenSubModelRowsChange) {

  source_.appendRow(new QStandardItem(u"device"_s));
  QStandardItemModel submodel;
  const QStringList names = QStringList() << u"a"_s << u"b"_s << u"c"_s << u"d"_s;
  QList<QStandardItem*> items;
  for (const QString &name : names) {
    QStandardItem *item = new QStandardItem(name);
    QStandardItem *child = new QStandardItem(name + u"-child"_s);
    item->appendRow(child);
    submodel.appendRow(item);
    items << item << child;
  }
  merged_.AddSubModel(source_.index(0, 0, QModelIndex()), &submodel);

  QHash<QStandardItem*, QPersistentModelIndex> proxy_indexes;
  for (QStandardItem *item : std::as_const(items)) {
    proxy_indexes.insert(item, merged_.mapFromSource(item->index()));
  }

  const auto check_indexes = [this, &proxy_indexes]() {
    for (QHash<QStandardItem*, QPersistentModelIndex>::const_iterator it = proxy_indexes.constBegin(); it != proxy_indexes.constEnd(); ++it) {
      EXPECT_EQ(it.value(), merged_.mapFromSource(it.key()->index())) << it.key()->text().toStdString();
      EXPECT_EQ(it.key()->index(), merged_.mapToSource(it.value())) << it.key()->text().toStdString();
      EXPECT_EQ(it.key()->text(), it.value().data().toString());
    }
  };

  submodel.insertRow(0, new QStandardItem(u"first"_s));
  check_indexes();
  submodel.insertRow(3, new QStandardItem(u"middle"_s));
  check_indexes();
  submodel.appendRow(new QStandardItem(u"last"_s));
  check_indexes();
  items[0]->insertRow(0, new QStandardItem(u"first child"_s));
  check_indexes();

  // Remove b, with its child.
  const QPersistentModelIndex b_p = proxy_indexes.take(items[2]);
  const QPersistentModelIndex b_child_p = proxy_indexes.take(items[3]);
  submodel.removeRow(items[2]->row());
  EXPECT_FALSE(b_p.isValid());
  EXPECT_FALSE(b_child_p.isValid());
  check_indexes();

  submodel.removeRow(0);
  check_indexes();

}

// Regression test: resetting a submodel must invalidate the proxy's persistent indexes of its items, and the proxy must show its new rows after the reset.
TEST_F(MergedProxyModelTest, SubModelResetInvalidatesPersistentIndexes) {

  source_.appendRow(new QStandardItem(u"one"_s));
  QStandardItemModel submodel;
  submodel.appendRow(new QStandardItem(u"two"_s));
  submodel.appendRow(new QStandardItem(u"three"_s));
  merged_.AddSubModel(source_.index(0, 0, QModelIndex()), &submodel);

  const QPersistentModelIndex one_p(merged_.index(0, 0, QModelIndex()));
  ASSERT_EQ(2, merged_.rowCount(one_p));
  const QPersistentModelIndex three_p(merged_.index(1, 0, one_p));
  ASSERT_EQ(u"three"_s, three_p.data());

  QSignalSpy remove_spy(&merged_, &MergedProxyModel::rowsRemoved);

  submodel.clear();

  EXPECT_EQ(1, remove_spy.count());
  EXPECT_FALSE(three_p.isValid());
  ASSERT_TRUE(one_p.isValid());
  EXPECT_EQ(0, merged_.rowCount(one_p));

  // The rows added after the reset show up.
  submodel.appendRow(new QStandardItem(u"four"_s));
  ASSERT_EQ(1, merged_.rowCount(one_p));
  EXPECT_EQ(u"four"_s, merged_.index(0, 0, one_p).data());

}

// Regression test: after a submodel reset, its new rows must not be visible before they are announced with rowsAboutToBeInserted.
TEST_F(MergedProxyModelTest, SubModelResetRowsHiddenUntilInserted) {

  source_.appendRow(new QStandardItem(u"one"_s));
  QStringListModel submodel(QStringList() << u"two"_s);
  merged_.AddSubModel(source_.index(0, 0, QModelIndex()), &submodel);

  const QPersistentModelIndex one_p(merged_.index(0, 0, QModelIndex()));
  ASSERT_EQ(1, merged_.rowCount(one_p));

  int rows_before_insert = -1;
  QObject::connect(&merged_, &MergedProxyModel::rowsAboutToBeInserted, &merged_, [this, &one_p, &rows_before_insert]() { rows_before_insert = merged_.rowCount(one_p); });

  // Resets the submodel with new rows.
  submodel.setStringList(QStringList() << u"three"_s << u"four"_s);

  EXPECT_EQ(0, rows_before_insert);
  ASSERT_EQ(2, merged_.rowCount(one_p));
  EXPECT_EQ(u"three"_s, merged_.index(0, 0, one_p).data());

}

namespace {

// Saves where the data was dropped.
class DropModel : public QStandardItemModel {
 public:
  bool dropMimeData(const QMimeData *data, Qt::DropAction action, int row, int column, const QModelIndex &parent) override {

    Q_UNUSED(data)
    Q_UNUSED(action)
    Q_UNUSED(column)

    ++drops;
    drop_row = row;
    drop_parent = parent;
    return true;

  }

  int drops = 0;
  int drop_row = -1;
  QModelIndex drop_parent;
};

}  // namespace

// Regression test: the source model got the index of the merged model, also when the data was dropped on an item of a submodel.
TEST(MergedProxyModelDropTest, DropsAreMappedToTheModelOfTheItem) {

  DropModel source;
  source.appendRow(new QStandardItem(u"one"_s));
  DropModel submodel;
  submodel.appendRow(new QStandardItem(u"two"_s));
  MergedProxyModel merged;
  merged.setSourceModel(&source);
  merged.AddSubModel(source.index(0, 0), &submodel);

  const QModelIndex one_i = merged.index(0, 0, QModelIndex());
  const QModelIndex two_i = merged.index(0, 0, one_i);
  const QMimeData data;

  // On an item of the source model.
  EXPECT_TRUE(merged.dropMimeData(&data, Qt::CopyAction, -1, -1, one_i));
  EXPECT_EQ(1, source.drops);
  EXPECT_EQ(0, submodel.drops);
  EXPECT_TRUE(source.drop_parent == source.index(0, 0));

  // On an item of the submodel.
  EXPECT_TRUE(merged.dropMimeData(&data, Qt::CopyAction, -1, -1, two_i));
  EXPECT_EQ(1, source.drops);
  EXPECT_EQ(1, submodel.drops);
  EXPECT_TRUE(submodel.drop_parent == submodel.index(0, 0));

  // After the row of the submodel.
  EXPECT_TRUE(merged.dropMimeData(&data, Qt::CopyAction, 1, 0, one_i));
  EXPECT_EQ(1, source.drops);
  EXPECT_EQ(2, submodel.drops);
  EXPECT_EQ(1, submodel.drop_row);
  EXPECT_FALSE(submodel.drop_parent.isValid());

  // Not on an item.
  EXPECT_FALSE(merged.dropMimeData(&data, Qt::CopyAction, -1, -1, QModelIndex()));
  EXPECT_EQ(1, source.drops);
  EXPECT_EQ(2, submodel.drops);

}
