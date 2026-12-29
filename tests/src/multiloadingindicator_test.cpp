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

#include <memory>

#include "gtest_include.h"

#include <QObject>
#include <QEvent>
#include <QWidget>
#include <QCoreApplication>
#include <QString>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/taskmanager.h"
#include "widgets/multiloadingindicator.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Counts the layout requests of a widget, which are sent when the geometry of a child widget changed.
class LayoutRequestCounter : public QObject {
 public:
  explicit LayoutRequestCounter(QWidget *widget) : QObject(widget), count_(0) { widget->installEventFilter(this); }
  int count() const { return count_; }
  bool eventFilter(QObject *object, QEvent *event) override {
    if (event->type() == QEvent::LayoutRequest) ++count_;
    return QObject::eventFilter(object, event);
  }

 private:
  int count_;
};

// Regression test: the geometry was updated each time the progress of a task changed, also when the text was the same, like for each file when the collection is scanned.
TEST(MultiLoadingIndicatorTest, GeometryUpdatedWhenTextChanges) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  QWidget window;
  MultiLoadingIndicator *indicator = new MultiLoadingIndicator(&window);
  indicator->SetTaskManager(task_manager);
  window.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&window));
  LayoutRequestCounter layout_request_counter(&window);

  const int task_id = task_manager->StartTask(u"Scanning"_s);
  task_manager->SetTaskProgress(task_id, 1, 1000);
  QCoreApplication::processEvents();
  const int count = layout_request_counter.count();
  EXPECT_GT(count, 0);

  // The text stays "Scanning 0%...".
  task_manager->SetTaskProgress(task_id, 2, 1000);
  task_manager->SetTaskProgress(task_id, 3, 1000);
  QCoreApplication::processEvents();
  EXPECT_EQ(count, layout_request_counter.count());

  // The text changes to "Scanning 50%...".
  task_manager->SetTaskProgress(task_id, 500, 1000);
  QCoreApplication::processEvents();
  EXPECT_GT(layout_request_counter.count(), count);

}

}  // namespace
