/*
 * Strawberry Music Player
 * Copyright 2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QComboBox>
#include <QString>

#include "settings/settingspage.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// A page with two devices with the same name, like two identical USB audio devices.
class TestSettingsPage : public SettingsPage {
 public:
  TestSettingsPage() : SettingsPage(nullptr), combobox_(new QComboBox(this)), saved_(0) {
    combobox_->addItem(u"Default device"_s, 0);
    combobox_->addItem(u"USB Audio Device"_s, 1);
    combobox_->addItem(u"USB Audio Device"_s, 2);
  }

  void Load() override {

    combobox_->setCurrentIndex(1);
    Init(this);

  }

  QComboBox *combobox() const { return combobox_; }
  int saved() const { return saved_; }

 private:
  void Save() override { ++saved_; }

  QComboBox *combobox_;
  int saved_;
};

// Regression test: only the text was compared, so selecting another item with the same text was not saved.
TEST(SettingsPageTest, OtherItemWithSameTextIsSaved) {

  TestSettingsPage page;
  page.Load();
  page.combobox()->setCurrentIndex(2);
  page.Apply();
  EXPECT_EQ(1, page.saved());

  // The saved item is the one to compare with now.
  page.Apply();
  EXPECT_EQ(1, page.saved());
  page.combobox()->setCurrentIndex(1);
  page.Apply();
  EXPECT_EQ(2, page.saved());

}

TEST(SettingsPageTest, SameItemIsNotSaved) {

  TestSettingsPage page;
  page.Load();
  page.Apply();
  EXPECT_EQ(0, page.saved());

  page.combobox()->setCurrentIndex(0);
  page.combobox()->setCurrentIndex(1);
  page.Apply();
  EXPECT_EQ(0, page.saved());

}

// The index is not changed when a text is entered in an editable combobox.
TEST(SettingsPageTest, EnteredTextIsSaved) {

  TestSettingsPage page;
  page.combobox()->setEditable(true);
  page.Load();
  page.combobox()->setEditText(u"Other device"_s);
  EXPECT_EQ(1, page.combobox()->currentIndex());
  page.Apply();
  EXPECT_EQ(1, page.saved());

}

}  // namespace
