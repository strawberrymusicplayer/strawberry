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

#include <QObject>
#include <QString>

#include "core/taskmanager.h"

using namespace Qt::Literals::StringLiterals;

// Regression test: every progress update was signalled, so a collection scan from a worker thread queued an update of the views for every file.
TEST(TaskManagerTest, TasksChangedIsOnlyEmittedWhenPercentageChanges) {

  TaskManager task_manager;
  const int task_id = task_manager.StartTask(u"Test"_s);

  int tasks_changed = 0;
  QObject::connect(&task_manager, &TaskManager::TasksChanged, &task_manager, [&tasks_changed]() { ++tasks_changed; });

  // The percentage is shown from when the maximum is known.
  task_manager.SetTaskProgress(task_id, 0, 10000);
  EXPECT_EQ(1, tasks_changed);

  for (quint64 i = 1; i <= 10000; ++i) {
    task_manager.SetTaskProgress(task_id, i);
  }
  EXPECT_EQ(101, tasks_changed);
  EXPECT_EQ(10000U, task_manager.GetTaskProgress(task_id));
  ASSERT_EQ(1, task_manager.GetTasks().count());
  EXPECT_EQ(100, task_manager.GetTasks().first().percentage());

  task_manager.SetTaskFinished(task_id);
  EXPECT_EQ(102, tasks_changed);

}

TEST(TaskManagerTest, PercentageIsUnknownWithoutMaximum) {

  TaskManager task_manager;
  const int task_id = task_manager.StartTask(u"Test"_s);
  task_manager.SetTaskProgress(task_id, 5);

  ASSERT_EQ(1, task_manager.GetTasks().count());
  EXPECT_EQ(-1, task_manager.GetTasks().first().percentage());
  // The progress is kept, also when nothing is signalled.
  EXPECT_EQ(5U, task_manager.GetTaskProgress(task_id));

}
