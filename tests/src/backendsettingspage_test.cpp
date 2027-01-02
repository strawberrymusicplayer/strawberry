/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <memory>

#include "gtest_include.h"

#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QList>
#include <QPair>
#include <QListView>
#include <QRadioButton>
#include <QString>
#include <QStringList>
#include <QVariant>

#include "includes/shared_ptr.h"
#include "core/player.h"
#include "core/urlhandlers.h"
#include "constants/backendsettings.h"
#include "engine/audiodevicelisters.h"
#include "engine/enginebase.h"
#include "engine/enginedevice.h"
#include "engine/gstengine.h"
#include "playlist/playlistbackend.h"
#include "playlist/playlistmanager.h"
#include "settings/settings.h"
#include "settings/backendsettingspage.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

// The value which is saved is the first value, a device without values has no value.
TEST(EngineDeviceTest, ValueIsFirstValue) {

  EngineDevice device;
  EXPECT_FALSE(device.value().isValid());

  device.values << u"hw:PCH,0"_s << u"hw:0,0"_s;
  EXPECT_EQ(QVariant(u"hw:PCH,0"_s), device.value());

}

// At file scope, since it's a friend of BackendSettingsPage.
class BackendSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    FillDevices(&combobox_);
  }

  // The items are like the items for ALSA, with the "Automatically select" and "Custom" items without a device.
  static void FillDevices(QComboBox *combobox) {
    combobox->addItem(u"Automatically select"_s, QVariant());
    AddDevice(combobox, u"hw:PCH,0"_s, u"hw:0,0"_s);
    AddDevice(combobox, u"plughw:PCH,0"_s, u"plughw:0,0"_s);
    AddDevice(combobox, u"hw:NVidia,3"_s, u"hw:1,3"_s);
    AddDevice(combobox, u"plughw:NVidia,3"_s, u"plughw:1,3"_s);
    combobox->addItem(u"Custom"_s, QVariant());
  }

  static void AddDevice(QComboBox *combobox, const QString &value, const QString &alternative_value) {
    EngineDevice device;
    device.description = value;
    device.values << value << alternative_value;
    BackendSettingsPage::AddDevice(combobox, device);
  }

  void AddDevice(const EngineDevice &device) {
    BackendSettingsPage::AddDevice(&combobox_, device);
  }

  int FindDevice(const QVariant &device, const bool visible_only = false) const {
    return BackendSettingsPage::FindDevice(&combobox_, device, visible_only);
  }

  QString ValueAt(const int index) const { return combobox_.itemData(index).toString(); }

#ifdef HAVE_ALSA
  // Creates the page with the ALSA output and the devices, like loaded with the "hw" plugin selected.
  // The engine is not initialized, it's only used for which outputs support ALSA and custom devices.
  void CreatePage() {

    url_handlers_ = make_shared<UrlHandlers>();
    // The player connects to the playlist manager, which connects to the playlist backend, they are not used otherwise.
    const SharedPtr<PlaylistBackend> playlist_backend = make_shared<PlaylistBackend>(nullptr, nullptr, nullptr);
    const SharedPtr<PlaylistManager> playlist_manager = make_shared<PlaylistManager>(nullptr, nullptr, url_handlers_, playlist_backend, nullptr, nullptr);
    player_ = make_shared<Player>(nullptr, url_handlers_, playlist_manager);
    page_ = std::make_unique<BackendSettingsPage>(nullptr, player_, make_shared<AudioDeviceListers>());

    QComboBox *combobox_output = page_->findChild<QComboBox*>(u"combobox_output"_s);
    combobox_device_ = page_->findChild<QComboBox*>(u"combobox_device"_s);
    lineedit_device_ = page_->findChild<QLineEdit*>(u"lineedit_device"_s);
    QWidget *widget_alsa_plugin = page_->findChild<QWidget*>(u"widget_alsa_plugin"_s);
    radiobutton_alsa_hw_ = page_->findChild<QRadioButton*>(u"radiobutton_alsa_hw"_s);
    radiobutton_alsa_plughw_ = page_->findChild<QRadioButton*>(u"radiobutton_alsa_plughw"_s);
    ASSERT_NE(nullptr, combobox_output);
    ASSERT_NE(nullptr, combobox_device_);
    ASSERT_NE(nullptr, lineedit_device_);
    ASSERT_NE(nullptr, widget_alsa_plugin);
    ASSERT_NE(nullptr, radiobutton_alsa_hw_);
    ASSERT_NE(nullptr, radiobutton_alsa_plughw_);

    combobox_output->clear();
    combobox_output->addItem(u"ALSA"_s, QVariant::fromValue(EngineBase::OutputDetails{QLatin1String(GstEngine::kALSASink), u"ALSA"_s, QString()}));
    combobox_device_->clear();
    FillDevices(combobox_device_);
    lineedit_device_->setEnabled(true);
    widget_alsa_plugin->setEnabled(true);
    radiobutton_alsa_hw_->setEnabled(true);
    radiobutton_alsa_plughw_->setEnabled(true);
    radiobutton_alsa_hw_->setChecked(true);
    page_->SwitchALSADevices(BackendSettingsPage::ALSAPluginType::HW);
    page_->configloaded_ = true;

  }

  // Sets or returns the options which are not supported with ALSA "hw" devices: fade out on stop, cross-fade on manual and on automatic track changes.
  void SetFadingOptions(const bool fadeout_stop, const bool fadeout_cross, const bool fadeout_auto) {
    page_->findChild<QCheckBox*>(u"checkbox_fadeout_stop"_s)->setChecked(fadeout_stop);
    page_->findChild<QCheckBox*>(u"checkbox_fadeout_cross"_s)->setChecked(fadeout_cross);
    page_->findChild<QCheckBox*>(u"checkbox_fadeout_auto"_s)->setChecked(fadeout_auto);
  }

  QList<bool> FadingOptions() const {
    return QList<bool>() << page_->findChild<QCheckBox*>(u"checkbox_fadeout_stop"_s)->isChecked()
                         << page_->findChild<QCheckBox*>(u"checkbox_fadeout_cross"_s)->isChecked()
                         << page_->findChild<QCheckBox*>(u"checkbox_fadeout_auto"_s)->isChecked();
  }

  bool FadingEnabled() const { return page_->findChild<QWidget*>(u"groupbox_fading"_s)->isEnabled(); }

  static void SaveNormalization(const bool replaygain, const bool ebur128) {
    Settings s;
    s.beginGroup(BackendSettings::kSettingsGroup);
    s.setValue(BackendSettings::kRgEnabled, replaygain);
    s.setValue(BackendSettings::kEBUR128LoudnessNormalization, ebur128);
    s.endGroup();
  }

  // Returns the name of the normalization radio button which is selected.
  QString Normalization() const {
    const QStringList names = QStringList() << u"radiobutton_no_audio_normalization"_s << u"radiobutton_replaygain"_s << u"radiobutton_ebur128_loudness_normalization"_s;
    for (const QString &name : names) {
      if (page_->findChild<QRadioButton*>(name)->isChecked()) return name;
    }
    return QString();
  }

  // Selects the output and loads the saved device for it, no devices are connected.
  void LoadDevice(const QString &output, const QVariant &device) {
    page_->configloaded_ = false;
    QComboBox *combobox_output = page_->findChild<QComboBox*>(u"combobox_output"_s);
    combobox_output->clear();
    combobox_output->addItem(output, QVariant::fromValue(EngineBase::OutputDetails{output, output, QString()}));
    page_->Load_Device(output, device);
    page_->configloaded_ = true;
  }

  QString CurrentDeviceValue() const { return combobox_device_->currentData().toString(); }
  QVariant CurrentDevice() const { return page_->CurrentDevice(); }

  SharedPtr<UrlHandlers> url_handlers_;
  SharedPtr<Player> player_;
  std::unique_ptr<BackendSettingsPage> page_;
  QComboBox *combobox_device_ = nullptr;
  QLineEdit *lineedit_device_ = nullptr;
  QRadioButton *radiobutton_alsa_hw_ = nullptr;
  QRadioButton *radiobutton_alsa_plughw_ = nullptr;
#endif

  QComboBox combobox_;
};

TEST_F(BackendSettingsPageTest, FindsDeviceByValue) {

  EXPECT_EQ(u"hw:PCH,0"_s, ValueAt(FindDevice(u"hw:PCH,0"_s)));
  EXPECT_EQ(u"plughw:NVidia,3"_s, ValueAt(FindDevice(u"plughw:NVidia,3"_s)));

}

// A setting with the card and device number is mapped to the same item as the setting with the card ID.
TEST_F(BackendSettingsPageTest, FindsDeviceByAlternativeValue) {

  EXPECT_EQ(u"hw:PCH,0"_s, ValueAt(FindDevice(u"hw:0,0"_s)));
  EXPECT_EQ(u"plughw:PCH,0"_s, ValueAt(FindDevice(u"plughw:0,0"_s)));
  EXPECT_EQ(u"hw:NVidia,3"_s, ValueAt(FindDevice(u"hw:1,3"_s)));
  EXPECT_EQ(u"plughw:NVidia,3"_s, ValueAt(FindDevice(u"plughw:1,3"_s)));

}

// No device is not the "Automatically select" or "Custom" item, a device with an empty value, or a device without values, like the default DirectSound device.
TEST_F(BackendSettingsPageTest, DoesNotFindUnknownOrNoDevice) {

  EngineDevice empty_device;
  empty_device.description = u"Empty"_s;
  empty_device.values << QString();
  AddDevice(empty_device);

  EngineDevice default_device;
  default_device.description = u"Default device"_s;
  AddDevice(default_device);

  EXPECT_EQ(-1, FindDevice(u"hw:2,0"_s));
  EXPECT_EQ(-1, FindDevice(u"hw:1,0"_s));
  EXPECT_EQ(-1, FindDevice(QString()));
  EXPECT_EQ(-1, FindDevice(QVariant()));

}

// A number, like the device ID on macOS, is the same device as the same number of another type, which the settings can return, but not as a string.
TEST_F(BackendSettingsPageTest, FindsDeviceWithNonStringValue) {

  EngineDevice device;
  device.description = u"Speakers"_s;
  device.values << 42U;
  AddDevice(device);

  const int index = FindDevice(42U);
  ASSERT_NE(-1, index);
  EXPECT_EQ(QVariant(42U), combobox_.itemData(index));
  EXPECT_EQ(index, FindDevice(static_cast<qint64>(42)));
  EXPECT_EQ(-1, FindDevice(u"42"_s));

}

// On macOS the UID of the device is saved, a device ID saved before the UID was used still selects the device.
TEST_F(BackendSettingsPageTest, FindsDeviceWithSavedDeviceID) {

  EngineDevice device;
  device.description = u"Speakers"_s;
  device.values << u"BuiltInSpeakerDevice"_s << 42U;
  AddDevice(device);

  const int index = FindDevice(static_cast<qint64>(42));
  ASSERT_NE(-1, index);
  EXPECT_EQ(QVariant(u"BuiltInSpeakerDevice"_s), combobox_.itemData(index));
  EXPECT_EQ(index, FindDevice(u"BuiltInSpeakerDevice"_s));

}

// The "hw" items are hidden when the "plughw" plugin is selected.
TEST_F(BackendSettingsPageTest, FindsOnlyVisibleDevices) {

  QListView *view = qobject_cast<QListView*>(combobox_.view());
  ASSERT_NE(nullptr, view);
  for (int i = 0; i < combobox_.count(); ++i) {
    if (ValueAt(i).startsWith(u"hw:"_s)) view->setRowHidden(i, true);
  }

  EXPECT_EQ(-1, FindDevice(u"hw:0,0"_s, true));
  EXPECT_EQ(-1, FindDevice(u"hw:PCH,0"_s, true));
  EXPECT_EQ(u"plughw:PCH,0"_s, ValueAt(FindDevice(u"plughw:0,0"_s, true)));
  EXPECT_EQ(u"hw:PCH,0"_s, ValueAt(FindDevice(u"hw:0,0"_s, false)));

}

#ifdef HAVE_ALSA

// A device with the card number is kept when it's typed, and when switching between the "hw" and "plughw" plugins.
TEST_F(BackendSettingsPageTest, SwitchingPluginKeepsDeviceWithCardNumber) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  lineedit_device_->setText(u"hw:0,0"_s);
  EXPECT_EQ(u"hw:PCH,0"_s, CurrentDeviceValue());
  EXPECT_EQ(u"hw:0,0"_s, lineedit_device_->text());
  EXPECT_EQ(QVariant(u"hw:0,0"_s), CurrentDevice());

  radiobutton_alsa_plughw_->click();
  EXPECT_EQ(u"plughw:PCH,0"_s, CurrentDeviceValue());
  EXPECT_EQ(u"plughw:0,0"_s, lineedit_device_->text());
  EXPECT_EQ(QVariant(u"plughw:0,0"_s), CurrentDevice());

  radiobutton_alsa_hw_->click();
  EXPECT_EQ(u"hw:PCH,0"_s, CurrentDeviceValue());
  EXPECT_EQ(u"hw:0,0"_s, lineedit_device_->text());
  EXPECT_EQ(QVariant(u"hw:0,0"_s), CurrentDevice());

}

// A device with the card ID stays a device with the card ID when switching plugins.
TEST_F(BackendSettingsPageTest, SwitchingPluginKeepsDeviceWithCardID) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  lineedit_device_->setText(u"hw:NVidia,3"_s);
  radiobutton_alsa_plughw_->click();
  EXPECT_EQ(u"plughw:NVidia,3"_s, CurrentDeviceValue());
  EXPECT_EQ(u"plughw:NVidia,3"_s, lineedit_device_->text());
  EXPECT_EQ(QVariant(u"plughw:NVidia,3"_s), CurrentDevice());

}

// Selecting another device replaces a device with the card number of the device selected before.
TEST_F(BackendSettingsPageTest, SelectingOtherDeviceReplacesDeviceWithCardNumber) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  lineedit_device_->setText(u"hw:0,0"_s);
  ASSERT_EQ(u"hw:PCH,0"_s, CurrentDeviceValue());

  combobox_device_->setCurrentIndex(FindDevice(u"hw:NVidia,3"_s));
  EXPECT_EQ(u"hw:NVidia,3"_s, lineedit_device_->text());
  EXPECT_EQ(QVariant(u"hw:NVidia,3"_s), CurrentDevice());

}

// Regression test: the fading options were unchecked when a "hw" device was selected, and stayed unchecked when another device was selected again.
TEST_F(BackendSettingsPageTest, FadingOptionsAreRestoredAfterHWDevice) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  const QList<bool> none = QList<bool>() << false << false << false;
  const QList<bool> options = QList<bool>() << true << false << true;
  SetFadingOptions(true, false, true);

  const QStringList devices = QStringList() << u"hw:0,0"_s << u"plughw:0,0"_s;
  for (const QString &device : devices) {
    lineedit_device_->setText(device);
    EXPECT_FALSE(FadingEnabled());
    EXPECT_EQ(none, FadingOptions());

    // The options are still remembered when another "hw" device is selected.
    lineedit_device_->setText(u"hw:1,3"_s);
    EXPECT_EQ(none, FadingOptions());

    lineedit_device_->clear();
    EXPECT_TRUE(FadingEnabled());
    EXPECT_EQ(options, FadingOptions());
  }

  // Options changed afterwards are not restored to the old ones.
  SetFadingOptions(false, true, false);
  EXPECT_EQ(QList<bool>() << false << true << false, FadingOptions());

}

// Regression test: the same with an output which does not support fading.
TEST_F(BackendSettingsPageTest, FadingOptionsAreRestoredAfterOutputWithoutFading) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  QComboBox *combobox_output = page_->findChild<QComboBox*>(u"combobox_output"_s);
  combobox_output->addItem(u"ASIO"_s, QVariant::fromValue(EngineBase::OutputDetails{QLatin1String(GstEngine::kASIOSink), u"ASIO"_s, QString()}));
  SetFadingOptions(true, true, false);

  combobox_output->setCurrentIndex(1);
  EXPECT_FALSE(FadingEnabled());
  EXPECT_EQ(QList<bool>() << false << false << false, FadingOptions());

  combobox_output->setCurrentIndex(0);
  EXPECT_TRUE(FadingEnabled());
  EXPECT_EQ(QList<bool>() << true << true << false, FadingOptions());

}

// Regression test: the duration for fading on pause could be changed while fading on pause was off.
TEST_F(BackendSettingsPageTest, PauseFadingDurationIsOnlyEnabledWithPauseFading) {

  for (const bool enabled : {true, false}) {
    Settings s;
    s.beginGroup(BackendSettings::kSettingsGroup);
    s.setValue(BackendSettings::kFadeoutPauseEnabled, enabled);
    s.endGroup();

    CreatePage();
    if (::testing::Test::HasFatalFailure()) return;
    page_->Load();

    QCheckBox *checkbox = page_->findChild<QCheckBox*>(u"checkbox_fadeout_pauseresume"_s);
    const QWidget *label = page_->findChild<QWidget*>(u"label_fading_duration_1"_s);
    const QWidget *spinbox = page_->findChild<QWidget*>(u"spinbox_fadeduration_pauseresume"_s);
    ASSERT_NE(nullptr, checkbox);
    ASSERT_NE(nullptr, label);
    ASSERT_NE(nullptr, spinbox);

    EXPECT_EQ(enabled, checkbox->isChecked());
    EXPECT_EQ(enabled, label->isEnabled());
    EXPECT_EQ(enabled, spinbox->isEnabled());

    checkbox->setChecked(!enabled);
    EXPECT_EQ(!enabled, label->isEnabled());
    EXPECT_EQ(!enabled, spinbox->isEnabled());
  }

  Settings().remove(QLatin1String(BackendSettings::kSettingsGroup));

}

// Regression test: exclusive mode was turned off when an output which doesn't support it was selected, and stayed off when the previous output was selected again.
// The option is only shown on Windows.
TEST_F(BackendSettingsPageTest, ExclusiveModeIsRestoredAfterOutputWithoutExclusiveMode) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  QComboBox *combobox_output = page_->findChild<QComboBox*>(u"combobox_output"_s);
  const QWidget *widget_exclusive_mode = page_->findChild<QWidget*>(u"widget_exclusive_mode"_s);
  QCheckBox *checkbox_exclusive_mode = page_->findChild<QCheckBox*>(u"checkbox_exclusive_mode"_s);
  ASSERT_NE(nullptr, widget_exclusive_mode);
  ASSERT_NE(nullptr, checkbox_exclusive_mode);
  combobox_output->addItem(u"WASAPI"_s, QVariant::fromValue(EngineBase::OutputDetails{u"wasapisink"_s, u"WASAPI"_s, QString()}));
  combobox_output->addItem(u"WASAPI2"_s, QVariant::fromValue(EngineBase::OutputDetails{u"wasapi2sink"_s, u"WASAPI2"_s, QString()}));
  combobox_output->addItem(u"DirectSound"_s, QVariant::fromValue(EngineBase::OutputDetails{u"directsoundsink"_s, u"DirectSound"_s, QString()}));

  combobox_output->setCurrentIndex(1);
  EXPECT_TRUE(widget_exclusive_mode->isEnabled());
  EXPECT_FALSE(checkbox_exclusive_mode->isChecked());
  checkbox_exclusive_mode->setChecked(true);

  // Also after more than one output without exclusive mode.
  for (const int index : {3, 0}) {
    combobox_output->setCurrentIndex(index);
    EXPECT_FALSE(widget_exclusive_mode->isEnabled());
    EXPECT_FALSE(checkbox_exclusive_mode->isChecked());
  }
  combobox_output->setCurrentIndex(2);
  EXPECT_TRUE(widget_exclusive_mode->isEnabled());
  EXPECT_TRUE(checkbox_exclusive_mode->isChecked());

  // It stays off when it was turned off.
  checkbox_exclusive_mode->setChecked(false);
  combobox_output->setCurrentIndex(3);
  combobox_output->setCurrentIndex(1);
  EXPECT_TRUE(widget_exclusive_mode->isEnabled());
  EXPECT_FALSE(checkbox_exclusive_mode->isChecked());

}

// Regression test: a saved device which is not connected was replaced with "Automatically select" when the settings were saved, for outputs which don't support custom devices.
TEST_F(BackendSettingsPageTest, UnavailableDeviceIsKept) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  // The device is a number on macOS when it was saved by an older version.
  const QVariantList devices = QVariantList() << u"{0.0.0.00000000}.{11111111-2222-3333-4444-555555555555}"_s << 42U;
  for (const QVariant &device : devices) {
    LoadDevice(device.metaType().id() == QMetaType::QString ? u"wasapi2sink"_s : u"osxaudiosink"_s, device);
    EXPECT_EQ(device, CurrentDevice());
    EXPECT_TRUE(combobox_device_->currentText().contains(device.toString()));

    // Another device can be selected, and the saved device again.
    EXPECT_TRUE(combobox_device_->isEnabled());
    const int index = combobox_device_->currentIndex();
    combobox_device_->setCurrentIndex(0);
    EXPECT_FALSE(CurrentDevice().isValid());
    combobox_device_->setCurrentIndex(index);
    EXPECT_EQ(device, CurrentDevice());
  }

}

// Regression test: the device was lost when another output was selected, and the previous output again.
TEST_F(BackendSettingsPageTest, SwitchingOutputKeepsDevice) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  QComboBox *combobox_output = page_->findChild<QComboBox*>(u"combobox_output"_s);
  ASSERT_NE(nullptr, combobox_output);

  const QString other_output = u"pulsesink"_s;
  const QString other_device = u"alsa_output.test"_s;

  const QList<QPair<QString, QVariant>> devices = QList<QPair<QString, QVariant>>() << qMakePair(QLatin1String(GstEngine::kALSASink), QVariant(u"plughw:0,0"_s)) << qMakePair(u"wasapi2sink"_s, QVariant(u"{device}"_s)) << qMakePair(u"osxaudiosink"_s, QVariant(42U));
  for (const QPair<QString, QVariant> &device : devices) {
    SCOPED_TRACE(device.first.toStdString());
    page_->Load();
    LoadDevice(device.first, device.second);
    combobox_output->addItem(other_output, QVariant::fromValue(EngineBase::OutputDetails{other_output, other_output, QString()}));
    ASSERT_EQ(device.second, CurrentDevice());

    // The device of an output is not used for another output.
    combobox_output->setCurrentIndex(1);
    EXPECT_TRUE(CurrentDevice().toString().isEmpty());
    lineedit_device_->setText(other_device);
    ASSERT_EQ(QVariant(other_device), CurrentDevice());

    combobox_output->setCurrentIndex(0);
    EXPECT_EQ(device.second, CurrentDevice());
    combobox_output->setCurrentIndex(1);
    EXPECT_EQ(QVariant(other_device), CurrentDevice());

    // Selecting no device is remembered too.
    combobox_device_->setCurrentIndex(0);
    ASSERT_TRUE(CurrentDevice().toString().isEmpty());
    combobox_output->setCurrentIndex(0);
    combobox_output->setCurrentIndex(1);
    EXPECT_TRUE(CurrentDevice().toString().isEmpty());
  }

}

// The devices selected before the dialog was cancelled are not used after the settings are loaded again.
TEST_F(BackendSettingsPageTest, CancelledDeviceIsNotKept) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  QComboBox *combobox_output = page_->findChild<QComboBox*>(u"combobox_output"_s);
  ASSERT_NE(nullptr, combobox_output);

  const QString pulse_output = u"pulsesink"_s;
  LoadDevice(pulse_output, QVariant());
  combobox_output->addItem(u"wasapi2sink"_s, QVariant::fromValue(EngineBase::OutputDetails{u"wasapi2sink"_s, u"wasapi2sink"_s, QString()}));
  lineedit_device_->setText(u"alsa_output.test"_s);
  combobox_output->setCurrentIndex(1);

  page_->Reject();
  page_->Load();
  LoadDevice(u"wasapi2sink"_s, QVariant());
  combobox_output->addItem(pulse_output, QVariant::fromValue(EngineBase::OutputDetails{pulse_output, pulse_output, QString()}));
  combobox_output->setCurrentIndex(1);
  EXPECT_TRUE(CurrentDevice().toString().isEmpty());

}

// Only a saved device is added, and not for outputs which support custom devices, where it's shown as a custom device.
TEST_F(BackendSettingsPageTest, UnavailableDeviceIsOnlyAddedWhenNeeded) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  LoadDevice(u"wasapi2sink"_s, QVariant());
  EXPECT_EQ(1, combobox_device_->count());
  EXPECT_FALSE(CurrentDevice().isValid());

  LoadDevice(u"wasapi2sink"_s, QString());
  EXPECT_EQ(1, combobox_device_->count());

  LoadDevice(QLatin1String(GstEngine::kALSASink), u"hw:2,0"_s);
  EXPECT_EQ(2, combobox_device_->count());
  EXPECT_EQ(u"Custom"_s, combobox_device_->currentText());
  EXPECT_EQ(QVariant(u"hw:2,0"_s), CurrentDevice());

}

// The options remembered before the dialog was cancelled are not used when the settings are loaded again.
TEST_F(BackendSettingsPageTest, FadingOptionsAreLoadedAfterHWDevice) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  SetFadingOptions(true, true, true);
  lineedit_device_->setText(u"hw:0,0"_s);

  {
    Settings s;
    s.beginGroup(BackendSettings::kSettingsGroup);
    s.setValue(BackendSettings::kFadeoutEnabled, false);
    s.setValue(BackendSettings::kCrossfadeEnabled, true);
    s.setValue(BackendSettings::kAutoCrossfadeEnabled, false);
    s.endGroup();
  }

  page_->Load();
  EXPECT_TRUE(FadingEnabled());
  EXPECT_EQ(QList<bool>() << false << true << false, FadingOptions());

  Settings().remove(QLatin1String(BackendSettings::kSettingsGroup));

}

// Regression test: the normalization selected before the dialog was cancelled was still selected when the settings were loaded again without normalization, and was saved with the next change.
TEST_F(BackendSettingsPageTest, CancelledNormalizationIsNotKept) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  const QStringList normalizations = QStringList() << u"radiobutton_replaygain"_s << u"radiobutton_ebur128_loudness_normalization"_s;
  for (const QString &normalization : normalizations) {
    SaveNormalization(false, false);
    page_->Load();
    page_->findChild<QRadioButton*>(normalization)->click();
    ASSERT_EQ(normalization, Normalization());
    page_->Reject();

    page_->Load();
    EXPECT_EQ(u"radiobutton_no_audio_normalization"_s, Normalization());

    page_->findChild<QCheckBox*>(u"checkbox_bs2b"_s)->toggle();
    page_->Accept();
    Settings s;
    s.beginGroup(BackendSettings::kSettingsGroup);
    EXPECT_FALSE(s.value(BackendSettings::kRgEnabled).toBool());
    EXPECT_FALSE(s.value(BackendSettings::kEBUR128LoudnessNormalization).toBool());
    s.endGroup();
  }

  Settings().remove(QLatin1String(BackendSettings::kSettingsGroup));

}

// The saved normalization is selected again after another one, or none, was selected and the dialog was cancelled.
TEST_F(BackendSettingsPageTest, SavedNormalizationIsLoaded) {

  CreatePage();
  if (::testing::Test::HasFatalFailure()) return;

  const QStringList normalizations = QStringList() << u"radiobutton_no_audio_normalization"_s << u"radiobutton_replaygain"_s << u"radiobutton_ebur128_loudness_normalization"_s;
  for (const QString &normalization : normalizations) {
    SaveNormalization(true, false);
    page_->Load();
    EXPECT_EQ(u"radiobutton_replaygain"_s, Normalization());
    page_->findChild<QRadioButton*>(normalization)->click();
    page_->Reject();
    page_->Load();
    EXPECT_EQ(u"radiobutton_replaygain"_s, Normalization());

    SaveNormalization(false, true);
    page_->Load();
    EXPECT_EQ(u"radiobutton_ebur128_loudness_normalization"_s, Normalization());
    page_->findChild<QRadioButton*>(normalization)->click();
    page_->Reject();
    page_->Load();
    EXPECT_EQ(u"radiobutton_ebur128_loudness_normalization"_s, Normalization());
  }

  Settings().remove(QLatin1String(BackendSettings::kSettingsGroup));

}

#endif  // HAVE_ALSA
