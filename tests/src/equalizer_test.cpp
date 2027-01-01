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

#include "gtest_include.h"

#include <QCoreApplication>
#include <QApplication>
#include <QTranslator>
#include <QInputDialog>
#include <QMessageBox>
#include <QAbstractButton>
#include <QComboBox>
#include <QCheckBox>
#include <QLabel>
#include <QList>
#include <QSlider>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <QThread>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QSignalSpy>
#include <QTest>

#include "settings/settings.h"
#include "equalizer/equalizer.h"
#include "equalizer/equalizerslider.h"

using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static,returning-void-expression

namespace {

// Translates the name of the built-in "Classical" preset, like the German translation does.
class EqualizerTranslator : public QTranslator {
 public:
  QString translate(const char *context, const char *source_text, const char *disambiguation, const int n) const override {

    Q_UNUSED(disambiguation)
    Q_UNUSED(n)

    if (qstrcmp(context, "Equalizer") == 0 && qstrcmp(source_text, "Classical") == 0) return u"Klassik"_s;
    return QString();

  }

  bool isEmpty() const override { return false; }
};

}  // namespace

class EqualizerTest : public ::testing::Test {
 protected:
  void SetUp() override {

    Settings().remove(u"Equalizer"_s);
    QCoreApplication::installTranslator(&translator_);

  }

  void TearDown() override {

    QCoreApplication::removeTranslator(&translator_);
    Settings().remove(u"Equalizer"_s);

  }

  static QComboBox *PresetComboBox(Equalizer *equalizer) { return equalizer->findChild<QComboBox*>(u"preset"_s); }

  static void SelectPreset(Equalizer *equalizer, const QString &name_displayed) {

    QComboBox *combobox = PresetComboBox(equalizer);
    combobox->setCurrentIndex(combobox->findText(name_displayed));

  }

  static void SetFirstGain(Equalizer *equalizer, const int value) { equalizer->gain_[0]->set_value(value); }

  // Saves the current preset with the name suggested in the dialog.
  static void SavePresetWithSuggestedName(Equalizer *equalizer) {

    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &timer, [&timer]() {
      if (QInputDialog *dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
        timer.stop();
        dialog->accept();
      }
    });
    timer.start(10);
    equalizer->SavePreset();

  }

  static QStringList PresetNames(Equalizer *equalizer) { return equalizer->presets_.keys(); }

  // Saves the current preset, the dialogs are handled by the test.
  static void SavePreset(Equalizer *equalizer) { equalizer->SavePreset(); }
  static void DeletePreset(Equalizer *equalizer) { equalizer->DelPreset(); }

  static void AddPresetAndSave(Equalizer *equalizer, const QString &name) {
    equalizer->AddPreset(name, Equalizer::Params());
    equalizer->Save();
  }

  // A precise timer, the remaining time of a coarse timer with a long interval is not exact.
  static void SetSaveDelay(Equalizer *equalizer, const int msec) {
    equalizer->save_timer_->setTimerType(Qt::PreciseTimer);
    equalizer->save_timer_->setInterval(msec);
  }
  static bool SaveTimerActive(Equalizer *equalizer) { return equalizer->save_timer_->isActive(); }
  static int SaveTimerRemainingTime(Equalizer *equalizer) { return equalizer->save_timer_->remainingTime(); }

  // Returns true when the stereo balance slider and its labels are enabled, or false when they are all disabled, and fails when some are enabled and others are not.
  static bool StereoBalancerControlsEnabled(Equalizer *equalizer) {

    const QList<QWidget*> controls = QList<QWidget*>() << equalizer->findChild<QLabel*>(u"label_left"_s) << equalizer->findChild<QLabel*>(u"label_balance"_s) << equalizer->findChild<QLabel*>(u"label_right"_s) << equalizer->findChild<QSlider*>(u"stereo_balance_slider"_s);
    const bool enabled = controls.constFirst()->isEnabled();
    for (QWidget *control : controls) {
      EXPECT_EQ(enabled, control->isEnabled()) << control->objectName().toStdString();
    }
    return enabled;

  }

  static void SetStereoBalance(Equalizer *equalizer, const int value) { equalizer->findChild<QSlider*>(u"stereo_balance_slider"_s)->setValue(value); }

  static QVariant SavedValue(const QString &key) {
    Settings s;
    s.beginGroup(u"Equalizer"_s);
    const QVariant value = s.value(key);
    s.endGroup();
    return value;
  }

  // Processes events until the condition is true, returns false on timeout.
  template <typename Condition>
  static bool WaitFor(Condition condition) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
      if (timer.elapsed() > 5000) return false;
      QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    return true;
  }

  static Equalizer::Params PresetParams(Equalizer *equalizer, const QString &name) { return equalizer->presets_.value(name); }

  // Accepts the dialog asking for the name of the preset with the suggested name, and counts how many times it was shown.
  void AcceptSaveDialogs() {

    QObject::connect(&dialog_timer_, &QTimer::timeout, &dialog_timer_, [this]() {
      if (QInputDialog *dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
        ++save_dialog_count_;
        dialog->accept();
      }
    });
    dialog_timer_.start(10);

  }

  QTimer dialog_timer_;
  int save_dialog_count_ = 0;

  EqualizerTranslator translator_;
};

namespace {

// Regression test: the labels of the stereo balance slider were not disabled with the slider when the stereo balancer is disabled.
TEST_F(EqualizerTest, StereoBalancerLabelsAreDisabledWithSlider) {

  {
    Equalizer equalizer;
    EXPECT_FALSE(StereoBalancerControlsEnabled(&equalizer));

    QCheckBox *enable_stereo_balancer = equalizer.findChild<QCheckBox*>(u"enable_stereo_balancer"_s);
    enable_stereo_balancer->setChecked(true);
    EXPECT_TRUE(StereoBalancerControlsEnabled(&equalizer));

    enable_stereo_balancer->setChecked(false);
    EXPECT_FALSE(StereoBalancerControlsEnabled(&equalizer));

    enable_stereo_balancer->setChecked(true);
  }

  // The stereo balancer is enabled when the settings are loaded.
  Equalizer equalizer;
  EXPECT_TRUE(StereoBalancerControlsEnabled(&equalizer));

}

// Regression test: the presets were saved sorted by their untranslated name, so the order of the built-in presets changed after the settings were saved.
TEST_F(EqualizerTest, PresetOrderIsKeptAfterSaving) {

  QStringList presets_shown;
  {
    Equalizer equalizer;
    QComboBox *combobox = PresetComboBox(&equalizer);
    for (int i = 0; i < combobox->count(); ++i) presets_shown << combobox->itemText(i);
    ASSERT_EQ(u"Custom"_s, presets_shown.value(0));

    // A new preset is shown after the built-in presets.
    AddPresetAndSave(&equalizer, u"A new preset"_s);
    presets_shown << u"A new preset"_s;
  }

  Equalizer equalizer;
  QComboBox *combobox = PresetComboBox(&equalizer);
  QStringList presets_loaded;
  for (int i = 0; i < combobox->count(); ++i) presets_loaded << combobox->itemText(i);
  EXPECT_EQ(presets_shown, presets_loaded);

}

// The bands are shown with the frequencies the engine uses, and the gain is shown in dB like the engine applies it.
TEST_F(EqualizerTest, BandsAreShownWithFrequencyAndDecibels) {

  Equalizer equalizer;
  const QList<EqualizerSlider*> sliders = equalizer.findChildren<EqualizerSlider*>();
  QStringList bands;
  for (EqualizerSlider *slider : sliders) {
    bands << slider->findChild<QLabel*>(u"band"_s)->text();
  }
  EXPECT_EQ(QStringList() << u"Pre-amp"_s << u"60"_s << u"170"_s << u"310"_s << u"600"_s << u"1k"_s << u"3k"_s << u"6k"_s << u"12k"_s << u"14k"_s << u"16k"_s, bands);

  EqualizerSlider *slider = sliders.value(1);
  ASSERT_NE(nullptr, slider);
  QLabel *gain = slider->findChild<QLabel*>(u"gain"_s);
  slider->set_value(-100);
  EXPECT_EQ(u"-24 dB"_s, gain->text());
  slider->set_value(100);
  EXPECT_EQ(u"12 dB"_s, gain->text());
  slider->set_value(-50);
  EXPECT_EQ(u"-12 dB"_s, gain->text());
  slider->set_value(3);
  EXPECT_EQ(u"0.36 dB"_s, gain->text());

}

// Regression test: saving a changed preset under the name of another preset replaced the other preset without asking.
TEST_F(EqualizerTest, SavingOverAnotherPresetAsksFirst) {

  Equalizer equalizer;
  SelectPreset(&equalizer, u"Rock"_s);
  SetFirstGain(&equalizer, 77);
  const Equalizer::Params pop_params = PresetParams(&equalizer, u"Pop"_s);
  ASSERT_NE(77, pop_params.gain[0]);

  // The name of another preset is entered, not replacing it asks for the name again, which is then cancelled.
  QStringList dialogs;
  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, &timer, [&dialogs]() {
    QWidget *widget = QApplication::activeModalWidget();
    if (QInputDialog *input_dialog = qobject_cast<QInputDialog*>(widget)) {
      dialogs << u"name: "_s + input_dialog->textValue();
      if (dialogs.count() == 1) {
        input_dialog->setTextValue(u"Pop"_s);
        input_dialog->accept();
      }
      else {
        input_dialog->reject();
      }
    }
    else if (QMessageBox *message_box = qobject_cast<QMessageBox*>(widget)) {
      dialogs << u"replace"_s;
      message_box->button(QMessageBox::No)->click();
    }
  });
  timer.start(10);
  SavePreset(&equalizer);
  timer.stop();

  EXPECT_EQ(QStringList() << u"name: Rock"_s << u"replace"_s << u"name: Pop"_s, dialogs);
  EXPECT_EQ(pop_params, PresetParams(&equalizer, u"Pop"_s));
  EXPECT_EQ(u"Rock"_s, PresetComboBox(&equalizer)->currentText());

  // Replacing it saves the preset.
  dialogs.clear();
  QObject::disconnect(&timer, nullptr, nullptr, nullptr);
  QObject::connect(&timer, &QTimer::timeout, &timer, [&dialogs]() {
    QWidget *widget = QApplication::activeModalWidget();
    if (QInputDialog *input_dialog = qobject_cast<QInputDialog*>(widget)) {
      dialogs << u"name: "_s + input_dialog->textValue();
      input_dialog->setTextValue(u"Pop"_s);
      input_dialog->accept();
    }
    else if (QMessageBox *message_box = qobject_cast<QMessageBox*>(widget)) {
      dialogs << u"replace"_s;
      message_box->button(QMessageBox::Yes)->click();
    }
  });
  timer.start(10);
  SavePreset(&equalizer);
  timer.stop();

  EXPECT_EQ(QStringList() << u"name: Rock"_s << u"replace"_s, dialogs);
  EXPECT_EQ(77, PresetParams(&equalizer, u"Pop"_s).gain[0]);
  EXPECT_EQ(u"Pop"_s, PresetComboBox(&equalizer)->currentText());

}

// Regression test: the names of the presets added by the user were translated, and a preset added by the user was not shown when it had the name a built-in preset is shown with in the translation.
TEST_F(EqualizerTest, UserPresetWithTranslatedBuiltInNameIsShown) {

  {
    Equalizer equalizer;
    AddPresetAndSave(&equalizer, u"Klassik"_s);
  }

  Equalizer equalizer;
  QComboBox *combobox = PresetComboBox(&equalizer);
  const int built_in_index = combobox->findData(u"Classical"_s);
  const int user_index = combobox->findData(u"Klassik"_s);
  ASSERT_NE(-1, built_in_index);
  ASSERT_NE(-1, user_index);
  EXPECT_EQ(u"Klassik"_s, combobox->itemText(built_in_index));
  EXPECT_EQ(u"Klassik (user preset)"_s, combobox->itemText(user_index));

  // Saving the preset added by the user with the suggested name saves that preset, and doesn't ask to replace the built-in preset.
  const Equalizer::Params built_in_params = PresetParams(&equalizer, u"Classical"_s);
  combobox->setCurrentIndex(user_index);
  SetFirstGain(&equalizer, 77);
  int question_count = 0;
  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, &timer, [&question_count]() {
    QWidget *widget = QApplication::activeModalWidget();
    if (QInputDialog *input_dialog = qobject_cast<QInputDialog*>(widget)) {
      if (input_dialog->textValue() == u"Klassik"_s) input_dialog->accept();
      else input_dialog->reject();
    }
    else if (QMessageBox *message_box = qobject_cast<QMessageBox*>(widget)) {
      ++question_count;
      message_box->button(QMessageBox::No)->click();
    }
  });
  timer.start(10);
  SavePreset(&equalizer);
  timer.stop();

  EXPECT_EQ(0, question_count);
  EXPECT_EQ(77, PresetParams(&equalizer, u"Klassik"_s).gain[0]);
  EXPECT_EQ(built_in_params, PresetParams(&equalizer, u"Classical"_s));
  EXPECT_EQ(u"Klassik (user preset)"_s, combobox->currentText());

  // When the built-in preset is deleted, the preset added by the user is shown with its name.
  QObject::disconnect(&timer, nullptr, nullptr, nullptr);
  QObject::connect(&timer, &QTimer::timeout, &timer, []() {
    if (QMessageBox *message_box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
      message_box->button(QMessageBox::Yes)->click();
    }
  });
  combobox->setCurrentIndex(combobox->findData(u"Classical"_s));
  timer.start(10);
  DeletePreset(&equalizer);
  timer.stop();
  EXPECT_EQ(-1, combobox->findData(u"Classical"_s));
  EXPECT_EQ(u"Klassik"_s, combobox->itemText(combobox->findData(u"Klassik"_s)));

}

// Regression test: the preset was saved under the translated name, which is not shown since it has the same text as the built-in preset, so the built-in preset kept the old values.
TEST_F(EqualizerTest, SavingTranslatedPresetSavesBuiltInPreset) {

  {
    Equalizer equalizer;
    const int preset_count = PresetComboBox(&equalizer)->count();
    SelectPreset(&equalizer, u"Klassik"_s);
    ASSERT_EQ(u"Klassik"_s, PresetComboBox(&equalizer)->currentText());
    SetFirstGain(&equalizer, 77);

    SavePresetWithSuggestedName(&equalizer);

    EXPECT_FALSE(PresetNames(&equalizer).contains(u"Klassik"_s));
    EXPECT_EQ(77, equalizer.current_params().gain[0]);
    EXPECT_EQ(preset_count, PresetComboBox(&equalizer)->count());
    EXPECT_EQ(u"Klassik"_s, PresetComboBox(&equalizer)->currentText());
  }

  // The saved preset has the new values when it's loaded again.
  Equalizer equalizer;
  EXPECT_FALSE(PresetNames(&equalizer).contains(u"Klassik"_s));
  SelectPreset(&equalizer, u"Zero"_s);
  SelectPreset(&equalizer, u"Klassik"_s);
  EXPECT_EQ(77, equalizer.current_params().gain[0]);

}

// A new name still adds a new preset.
TEST_F(EqualizerTest, SavingPresetWithNewNameAddsPreset) {

  Equalizer equalizer;
  const int preset_count = PresetComboBox(&equalizer)->count();
  SelectPreset(&equalizer, u"Klassik"_s);
  SetFirstGain(&equalizer, 66);

  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, &timer, [&timer]() {
    if (QInputDialog *dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
      timer.stop();
      dialog->setTextValue(u"Mine"_s);
      dialog->accept();
    }
  });
  timer.start(10);
  QMetaObject::invokeMethod(&equalizer, "SavePreset", Qt::DirectConnection);

  EXPECT_TRUE(PresetNames(&equalizer).contains(u"Mine"_s));
  EXPECT_EQ(preset_count + 1, PresetComboBox(&equalizer)->count());
  EXPECT_EQ(u"Mine"_s, PresetComboBox(&equalizer)->currentText());

}

// Regression test: Escape closed the dialog without asking to save the changed preset, only closing it with the title bar asked.
TEST_F(EqualizerTest, EscapeAsksToSaveChangedPreset) {

  Equalizer equalizer;
  equalizer.show();
  SelectPreset(&equalizer, u"Rock"_s);
  SetFirstGain(&equalizer, 77);
  AcceptSaveDialogs();

  QTest::keyClick(&equalizer, Qt::Key_Escape);

  EXPECT_EQ(1, save_dialog_count_);
  EXPECT_EQ(77, PresetParams(&equalizer, u"Rock"_s).gain[0]);
  EXPECT_FALSE(equalizer.isVisible());

}

TEST_F(EqualizerTest, CloseAsksToSaveChangedPreset) {

  Equalizer equalizer;
  equalizer.show();
  SelectPreset(&equalizer, u"Rock"_s);
  SetFirstGain(&equalizer, 77);
  AcceptSaveDialogs();

  equalizer.close();

  EXPECT_EQ(1, save_dialog_count_);
  EXPECT_EQ(77, PresetParams(&equalizer, u"Rock"_s).gain[0]);
  EXPECT_FALSE(equalizer.isVisible());

}

TEST_F(EqualizerTest, EscapeWithoutChangesDoesNotAsk) {

  Equalizer equalizer;
  equalizer.show();
  SelectPreset(&equalizer, u"Rock"_s);
  AcceptSaveDialogs();

  QTest::keyClick(&equalizer, Qt::Key_Escape);

  EXPECT_EQ(0, save_dialog_count_);
  EXPECT_FALSE(equalizer.isVisible());

}

// Regression test: changes which were not saved to the preset were lost when quitting with the dialog open, since quitting doesn't close the dialog.
// They are also kept after quitting again without changing them.
TEST_F(EqualizerTest, UnsavedChangesAreKeptAfterQuitting) {

  int preset_gain = 0;
  {
    Equalizer equalizer;
    equalizer.show();
    SelectPreset(&equalizer, u"Rock"_s);
    preset_gain = PresetParams(&equalizer, u"Rock"_s).gain[0];
    ASSERT_NE(55, preset_gain);
    SetFirstGain(&equalizer, 55);
  }

  for (int restart = 1; restart <= 2; ++restart) {
    SCOPED_TRACE(restart);
    Equalizer equalizer;
    EXPECT_EQ(u"Rock"_s, PresetComboBox(&equalizer)->currentText());
    EXPECT_EQ(55, equalizer.current_params().gain[0]);
    // The preset is not changed without asking.
    EXPECT_EQ(preset_gain, PresetParams(&equalizer, u"Rock"_s).gain[0]);
  }

}

// Regression test: all windows are closed when quitting, which asked to save the changed preset and waited for an answer.
// The main window saves the pending changes and hides the equalizer before the windows are closed.
TEST_F(EqualizerTest, QuittingWithHiddenEqualizerDoesNotAsk) {

  {
    Equalizer equalizer;
    equalizer.show();
    SelectPreset(&equalizer, u"Rock"_s);
    SetFirstGain(&equalizer, 77);
    AcceptSaveDialogs();

    equalizer.SavePending();
    equalizer.hide();
    QApplication::closeAllWindows();

    EXPECT_EQ(0, save_dialog_count_);
    EXPECT_NE(77, PresetParams(&equalizer, u"Rock"_s).gain[0]);
  }

  Equalizer equalizer;
  EXPECT_EQ(77, equalizer.current_params().gain[0]);

}

// Regression test: loading the settings when starting saved them again, also the values of the preset as the current values.
TEST_F(EqualizerTest, StartingDoesNotSaveSettings) {

  {
    Equalizer equalizer;
  }

  Settings s;
  s.beginGroup(u"Equalizer"_s);
  EXPECT_EQ(QStringList(), s.allKeys());
  s.endGroup();

}

// Regression test: without a selected preset in the settings, the preset which is shown was not loaded, so the changes to it were lost without asking to save them when selecting another preset.
TEST_F(EqualizerTest, ChangedDefaultPresetAsksToSaveWhenSelectingAnotherPreset) {

  Equalizer equalizer;
  equalizer.show();
  ASSERT_EQ(u"Custom"_s, PresetComboBox(&equalizer)->currentText());
  SetFirstGain(&equalizer, 77);
  AcceptSaveDialogs();

  SelectPreset(&equalizer, u"Rock"_s);

  EXPECT_EQ(1, save_dialog_count_);
  EXPECT_EQ(77, PresetParams(&equalizer, u"Custom"_s).gain[0]);

}

// Selecting another preset still uses the values of that preset after a restart, also when the current values of the previous preset were saved, and the player is notified about the values.
TEST_F(EqualizerTest, SelectedPresetValuesAreUsedAfterRestart) {

  {
    Equalizer equalizer;
    SelectPreset(&equalizer, u"Zero"_s);
    // Changing the values saves them as the current values, they are changed back so selecting another preset doesn't ask to save the preset.
    SetFirstGain(&equalizer, 55);
    SetFirstGain(&equalizer, 0);
    QSignalSpy parameters_changed_spy(&equalizer, &Equalizer::EqualizerParametersChanged);
    SelectPreset(&equalizer, u"Rock"_s);
    ASSERT_EQ(1, parameters_changed_spy.count());
    EXPECT_EQ(PresetParams(&equalizer, u"Rock"_s).gain[0], parameters_changed_spy.first().at(1).value<QList<int>>().value(0));
  }

  Equalizer equalizer;
  EXPECT_EQ(u"Rock"_s, PresetComboBox(&equalizer)->currentText());
  EXPECT_EQ(PresetParams(&equalizer, u"Rock"_s).gain[0], equalizer.current_params().gain[0]);

}

// Regression test: moving a slider saved the settings for every step, which wrote the settings file for every step.
TEST_F(EqualizerTest, SliderStepsAreSavedAfterDelay) {

  Equalizer equalizer;
  QElapsedTimer timer;
  timer.start();
  for (int value = 1; value <= 10; ++value) {
    SetFirstGain(&equalizer, value);
    SetStereoBalance(&equalizer, value);
  }
  // Not saved for every step.
  if (timer.elapsed() < 400) {
    EXPECT_FALSE(SavedValue(u"current_params"_s).isValid());
    EXPECT_FALSE(SavedValue(u"stereo_balance"_s).isValid());
  }

  // Saved after the delay, with the last values.
  ASSERT_TRUE(WaitFor([]() { return SavedValue(u"current_params"_s).isValid() && SavedValue(u"stereo_balance"_s).isValid(); }));
  EXPECT_EQ(10, SavedValue(u"current_params"_s).value<Equalizer::Params>().gain[0]);
  EXPECT_EQ(10, SavedValue(u"stereo_balance"_s).toInt());

}

// The steps which were not saved yet are saved when the equalizer is deleted, like when quitting.
TEST_F(EqualizerTest, PendingSliderStepsAreSavedWhenDeleted) {

  {
    Equalizer equalizer;
    SetFirstGain(&equalizer, 44);
    SetStereoBalance(&equalizer, 33);
  }

  EXPECT_EQ(44, SavedValue(u"current_params"_s).value<Equalizer::Params>().gain[0]);
  EXPECT_EQ(33, SavedValue(u"stereo_balance"_s).toInt());

}

// The steps which were not saved yet are saved when quitting, also when the equalizer is not deleted then.
TEST_F(EqualizerTest, PendingSliderStepsAreSavedWhenQuitting) {

  Equalizer equalizer;
  SetFirstGain(&equalizer, 22);
  ASSERT_FALSE(SavedValue(u"current_params"_s).isValid());

  ASSERT_TRUE(QMetaObject::invokeMethod(QCoreApplication::instance(), "aboutToQuit", Qt::DirectConnection));

  EXPECT_EQ(22, SavedValue(u"current_params"_s).value<Equalizer::Params>().gain[0]);

}

// The steps which were not saved yet are saved when the dialog is closed, which doesn't delete it, also when saving them to the preset was cancelled.
TEST_F(EqualizerTest, PendingSliderStepsAreSavedWhenClosed) {

  Equalizer equalizer;
  equalizer.show();
  SelectPreset(&equalizer, u"Rock"_s);
  SetFirstGain(&equalizer, 88);
  ASSERT_FALSE(SavedValue(u"current_params"_s).isValid());

  // Cancel saving the changes to the preset.
  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, &timer, [&timer]() {
    if (QInputDialog *dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
      timer.stop();
      dialog->reject();
    }
  });
  timer.start(10);
  equalizer.close();
  ASSERT_FALSE(equalizer.isVisible());

  EXPECT_EQ(88, SavedValue(u"current_params"_s).value<Equalizer::Params>().gain[0]);

}

// The delay is counted from the last step, so the changes are not saved while a slider is still moving.
TEST_F(EqualizerTest, SliderStepRestartsSaveDelay) {

  Equalizer equalizer;
  // A delay which doesn't elapse during the test, so only the restart is checked, events are not processed either.
  SetSaveDelay(&equalizer, 3600 * 1000);

  SetFirstGain(&equalizer, 1);
  ASSERT_TRUE(SaveTimerActive(&equalizer));
  QThread::msleep(50);
  const int remaining_time = SaveTimerRemainingTime(&equalizer);
  ASSERT_LT(remaining_time, 3600 * 1000);

  SetFirstGain(&equalizer, 2);
  EXPECT_GT(SaveTimerRemainingTime(&equalizer), remaining_time);
  EXPECT_FALSE(SavedValue(u"current_params"_s).isValid());

}

}  // namespace
