/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2027, Jonas Kvinge <jonas@jkvinge.net>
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
#include <QGroupBox>
#include <QCheckBox>
#include <QComboBox>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QRadioButton>
#include <QSlider>
#include <QLineEdit>
#include <QShowEvent>
#include <QMessageBox>

#include "core/logging.h"
#include "settings.h"

#include "settingsdialog.h"
#include "settingspage.h"

SettingsPage::SettingsPage(SettingsDialog *dialog, QWidget *parent)
    : QWidget(parent),
      dialog_(dialog),
      ui_widget_(nullptr),
      changed_(false) {}

void SettingsPage::Init(QWidget *ui_widget) {

  if (!ui_widget) return;

  ui_widget_ = ui_widget;
  changed_ = false;

  groupboxes_.clear();
  checkboxes_.clear();
  radiobuttons_.clear();
  comboboxes_.clear();
  spinboxes_.clear();
  double_spinboxes_.clear();
  sliders_.clear();
  lineedits_.clear();

  const QList<QWidget*> list = ui_widget_->findChildren<QWidget*>(QString(), Qt::FindChildrenRecursively);
  for (QWidget *w : list) {
    if (QGroupBox *groupbox = qobject_cast<QGroupBox*>(w)) {
      if (groupbox->isCheckable()) groupboxes_ << qMakePair(groupbox, groupbox->isChecked());
    }
    else if (QCheckBox *checkbox = qobject_cast<QCheckBox*>(w)) {
      checkboxes_ << qMakePair(checkbox, checkbox->checkState());
    }
    else if (QRadioButton *radiobutton = qobject_cast<QRadioButton*>(w)) {
      radiobuttons_ << qMakePair(radiobutton, radiobutton->isChecked());
    }
    else if (QComboBox *combobox = qobject_cast<QComboBox*>(w)) {
      combobox->setFocusPolicy(Qt::StrongFocus);
      combobox->installEventFilter(this);
      comboboxes_ << qMakePair(combobox, qMakePair(combobox->currentIndex(), combobox->currentText()));
    }
    else if (QSpinBox *spinbox = qobject_cast<QSpinBox*>(w)) {
      spinbox->setFocusPolicy(Qt::StrongFocus);
      spinbox->installEventFilter(this);
      spinboxes_ << qMakePair(spinbox, spinbox->value());
    }
    else if (QDoubleSpinBox *double_spinbox = qobject_cast<QDoubleSpinBox*>(w)) {
      double_spinbox->setFocusPolicy(Qt::StrongFocus);
      double_spinbox->installEventFilter(this);
      double_spinboxes_ << qMakePair(double_spinbox, double_spinbox->value());
    }
    else if (QLineEdit *lineedit = qobject_cast<QLineEdit*>(w)) {
      lineedits_ << qMakePair(lineedit, lineedit->text());
    }
    else if (QSlider *slider = qobject_cast<QSlider*>(w)) {
      slider->setFocusPolicy(Qt::StrongFocus);
      slider->installEventFilter(this);
      sliders_ << qMakePair(slider, slider->value());
    }
  }

}

void SettingsPage::Accept() {
  Apply();
}

void SettingsPage::Reject() {
  Cancel();
  changed_ = false;
}

bool SettingsPage::exiting() const {
  return dialog_ && dialog_->is_exiting();
}

// Comboboxes can have more items with the same text, like two identical audio devices, and the text of an editable combobox can be changed without changing the index, so both are compared.
void SettingsPage::Apply() {

  if (!ui_widget_) {
    qLog(Error) << windowTitle() << "is not initialized!";
    changed_ = true;
  }

  for (const QPair<QGroupBox*, bool> &groupbox : std::as_const(groupboxes_)) {
    if (groupbox.first->isChecked() == groupbox.second) continue;
    changed_ = true;
    qLog(Info) << groupbox.first->objectName() << "is changed for" << windowTitle() << "settings.";
  }
  for (const QPair<QCheckBox*, Qt::CheckState> &checkbox : std::as_const(checkboxes_)) {
    if (checkbox.first->checkState() == checkbox.second) continue;
    changed_ = true;
    qLog(Info) << checkbox.first->objectName() << "is changed for" << windowTitle() << "settings.";
  }
  for (const QPair<QRadioButton*, bool> &radiobutton : std::as_const(radiobuttons_)) {
    if (radiobutton.first->isChecked() == radiobutton.second) continue;
    changed_ = true;
    qLog(Info) << radiobutton.first->objectName() << "is changed for" << windowTitle() << "settings.";
  }
  for (const QPair<QComboBox*, QPair<int, QString>> &combobox : std::as_const(comboboxes_)) {
    if (combobox.first->currentIndex() == combobox.second.first && combobox.first->currentText() == combobox.second.second) continue;
    changed_ = true;
    qLog(Info) << combobox.first->objectName() << "is changed for" << windowTitle() << "settings.";
  }
  for (const QPair<QSpinBox*, int> &spinbox : std::as_const(spinboxes_)) {
    if (spinbox.first->value() == spinbox.second) continue;
    changed_ = true;
    qLog(Info) << spinbox.first->objectName() << "is changed for" << windowTitle() << "settings.";
  }
  for (const QPair<QDoubleSpinBox*, double> &double_spinbox : std::as_const(double_spinboxes_)) {
    if (double_spinbox.first->value() == double_spinbox.second) continue;
    changed_ = true;
    qLog(Info) << double_spinbox.first->objectName() << "is changed for" << windowTitle() << "settings.";
  }
  for (const QPair<QLineEdit*, QString> &lineedit : std::as_const(lineedits_)) {
    if (lineedit.first->text() == lineedit.second) continue;
    changed_ = true;
    if (lineedit.first->objectName().isEmpty()) continue;
    qLog(Info) << lineedit.first->objectName() << "is changed for" << windowTitle() << "settings.";
  }
  for (const QPair<QSlider*, int> &slider : std::as_const(sliders_)) {
    if (slider.first->value() == slider.second) continue;
    changed_ = true;
    qLog(Info) << slider.first->objectName() << "is changed for" << windowTitle() << "settings.";
  }

  if (!changed_ && IsChanged()) {
    changed_ = true;
    qLog(Info) << "Settings are changed for" << windowTitle();
  }

  if (changed_) {
    qLog(Info) << "Saving settings for" << windowTitle();
    Save();
    Init(ui_widget_);
  }

}

// Returns true when the widget, or a widget inside it, was changed since the settings were loaded or applied.
bool SettingsPage::IsWidgetChanged(const QWidget *widget) const {

  const auto contains = [widget](const QWidget *w) { return w == widget || widget->isAncestorOf(w); };

  for (const QPair<QGroupBox*, bool> &groupbox : groupboxes_) {
    if (contains(groupbox.first) && groupbox.first->isChecked() != groupbox.second) return true;
  }
  for (const QPair<QCheckBox*, Qt::CheckState> &checkbox : checkboxes_) {
    if (contains(checkbox.first) && checkbox.first->checkState() != checkbox.second) return true;
  }
  for (const QPair<QRadioButton*, bool> &radiobutton : radiobuttons_) {
    if (contains(radiobutton.first) && radiobutton.first->isChecked() != radiobutton.second) return true;
  }
  for (const QPair<QComboBox*, QPair<int, QString>> &combobox : comboboxes_) {
    if (contains(combobox.first) && (combobox.first->currentIndex() != combobox.second.first || combobox.first->currentText() != combobox.second.second)) return true;
  }
  for (const QPair<QSpinBox*, int> &spinbox : spinboxes_) {
    if (contains(spinbox.first) && spinbox.first->value() != spinbox.second) return true;
  }
  for (const QPair<QDoubleSpinBox*, double> &double_spinbox : double_spinboxes_) {
    if (contains(double_spinbox.first) && double_spinbox.first->value() != double_spinbox.second) return true;
  }
  for (const QPair<QLineEdit*, QString> &lineedit : lineedits_) {
    if (contains(lineedit.first) && lineedit.first->text() != lineedit.second) return true;
  }
  for (const QPair<QSlider*, int> &slider : sliders_) {
    if (contains(slider.first) && slider.first->value() != slider.second) return true;
  }

  return false;

}

// Saves an option which can also be changed outside the settings dialog while it's open, like in the main window.
// It's only saved when it was changed on the page, otherwise the change made outside the dialog is kept and shown on the page.
void SettingsPage::SaveSharedCheckBox(Settings &s, const QString &key, QCheckBox *checkbox) const {

  if (IsWidgetChanged(checkbox) || !s.contains(key)) {
    s.setValue(key, checkbox->isChecked());
  }
  else {
    checkbox->setChecked(s.value(key).toBool());
  }

}

void SettingsPage::ComboBoxLoadFromSettings(const Settings &s, QComboBox *combobox, const QString &setting, const QString &default_value) {

  QString value = s.value(setting, default_value).toString();
  int i = combobox->findData(value);
  if (i == -1) i = combobox->findData(default_value);
  combobox->setCurrentIndex(i);

}

void SettingsPage::ComboBoxLoadFromSettings(const Settings &s, QComboBox *combobox, const QString &setting, const int default_value) {

  int value = s.value(setting, default_value).toInt();
  int i = combobox->findData(value);
  if (i == -1) i = combobox->findData(default_value);
  combobox->setCurrentIndex(i);

}

// The error can have text from a server or the web browser, so it's always shown as plain text, otherwise HTML tags in it could be used to show links.
void SettingsPage::ShowError(const QString &title, const QString &error) {

  QMessageBox messagebox(QMessageBox::Warning, title, error, QMessageBox::Ok, this);
  messagebox.setTextFormat(Qt::PlainText);
  messagebox.exec();

}

bool SettingsPage::eventFilter(QObject *obj, QEvent *e) {

  if (e->type() == QEvent::Wheel) {
    if (QComboBox *combobox = qobject_cast<QComboBox*>(obj)) {
      if (!combobox->hasFocus()) {
        return event(e);
      }
    }
    else if (QSpinBox *spinbox = qobject_cast<QSpinBox*>(obj)) {
      if (!spinbox->hasFocus()) {
        return event(e);
      }
    }
    else if (QDoubleSpinBox *double_spinbox = qobject_cast<QDoubleSpinBox*>(obj)) {
      if (!double_spinbox->hasFocus()) {
        return event(e);
      }
    }
    else if (QSlider *slider = qobject_cast<QSlider*>(obj)) {
      if (!slider->hasFocus()) {
        return event(e);
      }
    }
  }

  return false;

}
