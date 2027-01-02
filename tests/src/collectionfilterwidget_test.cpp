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

#include <gtest/gtest.h>

#include <QApplication>
#include <QObject>
#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include <QList>
#include <QString>
#include <QAction>
#include <QActionGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QInputDialog>
#include <QPushButton>
#include <QSignalSpy>
#include <QTimer>

#include "includes/shared_ptr.h"
#include "core/memorydatabase.h"
#include "settings/settings.h"
#include "collection/collectionmanager.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmodel.h"
#include "collection/collectionfilter.h"
#include "collection/collectionfilterwidget.h"
#include "collection/groupbydialog.h"
#include "collection/savedgroupingmanager.h"
#include "widgets/searchfield.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {

// Regression test: the advanced grouping was the action without a first level, so a saved grouping with none as the first level opened the advanced grouping dialog instead of being used, and was never checked.
TEST(CollectionFilterWidgetTest, SavedGroupingWithoutFirstLevelIsUsed) {

  const QString settings_group = u"CollectionFilterWidgetTest"_s;
  const CollectionModel::Grouping grouping(CollectionModel::GroupBy::None, CollectionModel::GroupBy::Album);
  {
    Settings s;
    s.remove(settings_group);
    s.beginGroup(settings_group);
    QByteArray buffer;
    QDataStream datastream(&buffer, QIODevice::WriteOnly);
    datastream << grouping;
    SavedGroupingManager::SaveGrouping(s, u"Flat"_s, buffer);
    s.endGroup();
  }

  QObject parent;
  const QList<QAction*> actions = CollectionFilterWidget::CreateGroupByActions(settings_group, &parent)->actions();
  ASSERT_FALSE(actions.isEmpty());

  QAction *saved_action = nullptr;
  for (QAction *action : actions) {
    if (action->text() == u"Flat"_s) saved_action = action;
  }
  ASSERT_NE(nullptr, saved_action);
  ASSERT_FALSE(saved_action->property("group_by").isNull());
  EXPECT_EQ(grouping, saved_action->property("group_by").value<CollectionModel::Grouping>());

  // The advanced grouping is the last action, it has no grouping.
  EXPECT_TRUE(actions.last()->property("group_by").isNull());

  Settings().remove(settings_group);

}

// Enter in the search field while the filter is delayed applies the filter first, so the songs matching the text are added, not the first songs of the unfiltered collection.
TEST(CollectionFilterWidgetTest, ReturnPressedAppliesDelayedFilter) {

  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> backend = make_shared<CollectionBackend>();
  backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  CollectionModel model(backend, nullptr);

  CollectionFilterWidget filter_widget;
  filter_widget.SetDelayBehaviour(CollectionFilterWidget::DelayBehaviour::AlwaysDelayed);
  filter_widget.Init(&model, model.filter());
  // The search field is used instead of its line edit, on macOS it's a native search field without a line edit.
  SearchField *search_field = filter_widget.findChild<SearchField*>();
  ASSERT_NE(nullptr, search_field);

  search_field->setText(u"abba"_s);
  ASSERT_TRUE(model.filter()->filter_string().isEmpty());

  int return_pressed = 0;
  QString filter_string;
  QObject::connect(&filter_widget, &CollectionFilterWidget::ReturnPressed, &filter_widget, [&return_pressed, &filter_string, &model]() {
    ++return_pressed;
    filter_string = model.filter()->filter_string();
  });
  Q_EMIT search_field->returnPressed();
  EXPECT_EQ(1, return_pressed);
  EXPECT_EQ(u"abba"_s, filter_string);

}

// Regression test: the choices of a cancelled advanced grouping dialog were still shown the next time it was opened.
TEST(CollectionFilterWidgetTest, CancelledAdvancedGroupingIsNotKept) {

  GroupByDialog dialog;
  QComboBox *combobox_first = dialog.findChild<QComboBox*>(u"combobox_first"_s);
  QComboBox *combobox_second = dialog.findChild<QComboBox*>(u"combobox_second"_s);
  QComboBox *combobox_third = dialog.findChild<QComboBox*>(u"combobox_third"_s);
  QCheckBox *checkbox_separate_albums = dialog.findChild<QCheckBox*>(u"checkbox_separate_albums_by_grouping"_s);
  QDialogButtonBox *buttonbox = dialog.findChild<QDialogButtonBox*>();
  ASSERT_NE(nullptr, combobox_first);
  ASSERT_NE(nullptr, combobox_second);
  ASSERT_NE(nullptr, combobox_third);
  ASSERT_NE(nullptr, checkbox_separate_albums);
  ASSERT_NE(nullptr, buttonbox);

  const auto choices = [&]() {
    return QList<int>() << combobox_first->currentIndex() << combobox_second->currentIndex() << combobox_third->currentIndex() << (checkbox_separate_albums->isChecked() ? 1 : 0);
  };
  const auto change_choices = [&]() {
    combobox_first->setCurrentIndex(combobox_first->currentIndex() + 1);
    combobox_second->setCurrentIndex(combobox_second->currentIndex() + 1);
    combobox_third->setCurrentIndex(combobox_third->currentIndex() + 1);
    checkbox_separate_albums->toggle();
  };

  QSignalSpy spy(&dialog, &GroupByDialog::Accepted);

  // Cancelled before a grouping was set, the defaults are shown again.
  const QList<int> default_choices = choices();
  dialog.show();
  change_choices();
  buttonbox->button(QDialogButtonBox::Cancel)->click();
  EXPECT_FALSE(dialog.isVisible());
  EXPECT_EQ(default_choices, choices());

  // The grouping of the collection, closing the window is the same as cancelling.
  dialog.CollectionGroupingChanged(CollectionModel::Grouping(CollectionModel::GroupBy::Genre, CollectionModel::GroupBy::Artist, CollectionModel::GroupBy::Album), true);
  const QList<int> collection_choices = choices();
  EXPECT_NE(default_choices, collection_choices);
  dialog.show();
  change_choices();
  dialog.close();
  EXPECT_FALSE(dialog.isVisible());
  EXPECT_EQ(collection_choices, choices());

  // Reset only changes the choices, so it's cancelled too.
  dialog.show();
  buttonbox->button(QDialogButtonBox::Reset)->click();
  EXPECT_EQ(default_choices, choices());
  buttonbox->button(QDialogButtonBox::Cancel)->click();
  EXPECT_EQ(collection_choices, choices());
  EXPECT_EQ(0, spy.count());

  // The accepted choices are kept when the dialog is cancelled the next time, also when it's not informed of the new grouping.
  dialog.show();
  change_choices();
  const QList<int> accepted_choices = choices();
  buttonbox->button(QDialogButtonBox::Ok)->click();
  EXPECT_EQ(1, spy.count());
  dialog.show();
  change_choices();
  buttonbox->button(QDialogButtonBox::Cancel)->click();
  EXPECT_EQ(accepted_choices, choices());
  EXPECT_EQ(1, spy.count());

}

// Regression test: clicking the advanced grouping checked it in the menu, and it stayed checked when the dialog was cancelled, although the grouping was not changed.
TEST(CollectionFilterWidgetTest, AdvancedGroupingIsOnlyCheckedWhenUsed) {

  const QString settings_group = u"CollectionFilterWidgetAdvancedGroupingTest"_s;
  Settings().remove(settings_group);

  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> backend = make_shared<CollectionBackend>();
  backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  CollectionModel model(backend, nullptr);

  CollectionFilterWidget filter_widget;
  filter_widget.SetSettingsGroup(settings_group);
  filter_widget.Init(&model, model.filter());

  GroupByDialog *dialog = filter_widget.findChild<GroupByDialog*>();
  ASSERT_NE(nullptr, dialog);
  QComboBox *combobox_third = dialog->findChild<QComboBox*>(u"combobox_third"_s);
  ASSERT_NE(nullptr, combobox_third);

  QAction *action_current = nullptr;
  QAction *action_advanced = nullptr;
  const QList<QAction*> actions = filter_widget.findChildren<QAction*>();
  for (QAction *action : actions) {
    if (action->text() == u"Advanced grouping..."_s) {
      action_advanced = action;
    }
    else if (!action->property("group_by").isNull() && action->property("group_by").value<CollectionModel::Grouping>() == model.GetGroupBy()) {
      action_current = action;
    }
  }
  ASSERT_NE(nullptr, action_current);
  ASSERT_NE(nullptr, action_advanced);
  ASSERT_TRUE(action_current->isChecked());

  // Cancelled, and closed with the window button.
  action_advanced->trigger();
  EXPECT_TRUE(dialog->isVisible());
  dialog->reject();
  EXPECT_TRUE(action_current->isChecked());
  EXPECT_FALSE(action_advanced->isChecked());

  action_advanced->trigger();
  EXPECT_TRUE(dialog->isVisible());
  dialog->close();
  EXPECT_TRUE(action_current->isChecked());
  EXPECT_FALSE(action_advanced->isChecked());

  // Accepted with a grouping which isn't in the menu.
  action_advanced->trigger();
  combobox_third->setCurrentIndex(combobox_third->count() - 1);
  dialog->accept();
  EXPECT_FALSE(action_current->isChecked());
  EXPECT_TRUE(action_advanced->isChecked());

  // It stays checked when the dialog is cancelled while an advanced grouping is used.
  action_advanced->trigger();
  dialog->reject();
  EXPECT_TRUE(action_advanced->isChecked());

  Settings().remove(settings_group);

}

// Regression test: the setting for separating albums by the grouping tag was not saved with a grouping, so using it kept the current setting.
TEST(CollectionFilterWidgetTest, SavedGroupingHasSeparateAlbumsByGrouping) {

  const QString settings_group = u"CollectionFilterWidgetSavedGroupingTest"_s;
  const QString saved_groupings_settings_group = SavedGroupingManager::GetSavedGroupingsSettingsGroup(settings_group);
  Settings().remove(settings_group);
  Settings().remove(saved_groupings_settings_group);

  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> backend = make_shared<CollectionBackend>();
  backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  CollectionModel model(backend, nullptr);

  // The same levels as one of the predefined groupings.
  const CollectionModel::Grouping grouping(CollectionModel::GroupBy::AlbumArtist, CollectionModel::GroupBy::Album);
  const CollectionModel::Grouping old_grouping(CollectionModel::GroupBy::Composer, CollectionModel::GroupBy::Album);

  // A grouping saved by an older version, without the setting.
  {
    Settings s;
    s.beginGroup(saved_groupings_settings_group);
    QByteArray buffer;
    QDataStream datastream(&buffer, QIODevice::WriteOnly);
    datastream << old_grouping;
    SavedGroupingManager::SaveGrouping(s, u"Old"_s, buffer);
    s.endGroup();
  }

  CollectionFilterWidget filter_widget;
  filter_widget.SetSettingsGroup(settings_group);
  filter_widget.Init(&model, model.filter());

  // The actions are created again when a grouping is saved.
  const auto find_action = [&filter_widget](const QString &text) {
    const QList<QAction*> actions = filter_widget.findChildren<QAction*>();
    for (QAction *action : actions) {
      if (action->text() == text) return action;
    }
    return static_cast<QAction*>(nullptr);
  };

  QAction *action_save = filter_widget.findChild<QAction*>(u"save_grouping"_s);
  ASSERT_NE(nullptr, action_save);

  // Enters the name in the dialog.
  const auto save_grouping = [action_save](const QString &name) {
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &timer, [&timer, name]() {
      QInputDialog *dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
      if (!dialog) return;
      timer.stop();
      dialog->setTextValue(name);
      dialog->accept();
    });
    timer.start(10);
    action_save->trigger();
  };

  model.SetGroupBy(grouping, true);
  save_grouping(u"Separate"_s);
  model.SetGroupBy(grouping, false);
  save_grouping(u"Together"_s);

  QAction *action_separate = find_action(u"Separate"_s);
  QAction *action_together = find_action(u"Together"_s);
  QAction *action_old = find_action(u"Old"_s);
  QAction *action_predefined = find_action(u"Group by Album artist/Album"_s);
  ASSERT_NE(nullptr, action_separate);
  ASSERT_NE(nullptr, action_together);
  ASSERT_NE(nullptr, action_old);
  ASSERT_NE(nullptr, action_predefined);
  EXPECT_TRUE(action_together->isChecked());

  action_separate->trigger();
  EXPECT_EQ(grouping, model.GetGroupBy());
  EXPECT_TRUE(model.separate_albums_by_grouping());
  EXPECT_TRUE(action_separate->isChecked());

  // The groupings without the setting keep the current setting.
  action_old->trigger();
  EXPECT_EQ(old_grouping, model.GetGroupBy());
  EXPECT_TRUE(model.separate_albums_by_grouping());
  EXPECT_TRUE(action_old->isChecked());
  action_predefined->trigger();
  EXPECT_EQ(grouping, model.GetGroupBy());
  EXPECT_TRUE(model.separate_albums_by_grouping());
  EXPECT_TRUE(action_predefined->isChecked());

  action_together->trigger();
  EXPECT_EQ(grouping, model.GetGroupBy());
  EXPECT_FALSE(model.separate_albums_by_grouping());
  EXPECT_TRUE(action_together->isChecked());

  // The setting is changed in the advanced grouping dialog.
  model.SetGroupBy(grouping, true);
  EXPECT_TRUE(action_separate->isChecked());

  // Older versions only read the levels.
  {
    Settings s;
    s.beginGroup(saved_groupings_settings_group);
    const QByteArray buffer = s.value(SavedGroupingManager::SettingsKey(u"Separate"_s)).toByteArray();
    s.endGroup();
    QDataStream datastream(buffer);
    CollectionModel::Grouping saved_grouping;
    datastream >> saved_grouping;
    EXPECT_EQ(grouping, saved_grouping);
  }

  Settings().remove(settings_group);
  Settings().remove(saved_groupings_settings_group);

}

}  // namespace
