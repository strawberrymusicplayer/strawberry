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

#include "config.h"

#include <algorithm>
#include <iterator>

#include <QtGlobal>
#include <QWidget>
#include <QDialog>
#include <QDataStream>
#include <QList>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QFrame>
#include <QKeySequence>
#include <QLayout>
#include <QLineEdit>
#include <QShortcut>
#include <QSlider>
#include <QMessageBox>
#include <QInputDialog>
#include <QToolButton>
#include <QCheckBox>
#include <QComboBox>
#include <QBoxLayout>
#include <QSettings>
#include <QTimer>
#include <QCoreApplication>

#include "core/iconloader.h"
#include "core/settings.h"
#include "equalizer.h"
#include "equalizerslider.h"
#include "ui_equalizer.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char kSettingsGroup[] = "Equalizer";
constexpr char kPresets[] = "presets";
constexpr char kName[] = "name";
constexpr char kParams[] = "params";
constexpr char kSelectedPreset[] = "selected_preset";
constexpr char kEnabled[] = "enabled";
constexpr char kEnableStereoBalancer[] = "enable_stereo_balancer";
constexpr char kStereoBalance[] = "stereo_balance";
constexpr char kCustom[] = "custom";
constexpr char kCurrentParams[] = "current_params";
constexpr int kSaveDelayMs = 500;

struct BuiltInPreset {
  const char *name;
  int gain[EqualizerConstants::kBandCount];
};

constexpr BuiltInPreset kBuiltInPresets[] = {
  { QT_TRANSLATE_NOOP("Equalizer", "Custom"),             { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Classical"),          { 0, 0, 0, 0, 0, 0, -40, -40, -40, -50 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Club"),               { 0, 0, 20, 30, 30, 30, 20, 0, 0, 0 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Dance"),              { 50, 35, 10, 0, 0, -30, -40, -40, 0, 0 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Full Bass"),          { 70, 70, 70, 40, 20, -45, -50, -55, -55, -55 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Full Treble"),        { -50, -50, -50, -25, 15, 55, 80, 80, 80, 85 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Full Bass + Treble"), { 35, 30, 0, -40, -25, 10, 45, 55, 60, 60 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Laptop/Headphones"),  { 25, 50, 25, -20, 0, -30, -40, -40, 0, 0 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Large Hall"),         { 50, 50, 30, 30, 0, -25, -25, -25, 0, 0 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Live"),               { -25, 0, 20, 25, 30, 30, 20, 15, 15, 10 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Party"),              { 35, 35, 0, 0, 0, 0, 0, 0, 35, 35 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Pop"),                { -10, 25, 35, 40, 25, -5, -15, -15, -10, -10 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Reggae"),             { 0, 0, -5, -30, 0, -35, -35, 0, 0, 0 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Rock"),               { 40, 25, -30, -40, -20, 20, 45, 55, 55, 55 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Soft"),               { 25, 10, -5, -15, -5, 20, 45, 50, 55, 60 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Ska"),                { -15, -25, -25, -5, 20, 30, 45, 50, 55, 50 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Soft Rock"),          { 20, 20, 10, -5, -25, -30, -20, -5, 15, 45 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Techno"),             { 40, 30, 0, -30, -25, 0, 40, 50, 50, 45 } },
  { QT_TRANSLATE_NOOP("Equalizer", "Zero"),               { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },
};

bool IsBuiltInPreset(const QString &name) {

  return std::any_of(std::begin(kBuiltInPresets), std::end(kBuiltInPresets), [&name](const BuiltInPreset &preset) { return name == QLatin1String(preset.name); });

}

QString BandLabel(const int frequency) {
  return frequency < 1000 ? QString::number(frequency) : u"%1k"_s.arg(frequency / 1000);
}

}  // namespace

Equalizer::Equalizer(QWidget *parent)
    : QDialog(parent),
      ui_(new Ui_Equalizer),
      loading_(false),
      save_timer_(new QTimer(this)),
      save_pending_(false),
      save_current_params_pending_(false) {

  ui_->setupUi(this);

  save_timer_->setSingleShot(true);
  save_timer_->setInterval(kSaveDelayMs);
  QObject::connect(save_timer_, &QTimer::timeout, this, &Equalizer::SavePending);
  QObject::connect(qApp, &QCoreApplication::aboutToQuit, this, &Equalizer::SavePending);
  QObject::connect(this, &QDialog::finished, this, &Equalizer::SavePending);

  // Icons
  ui_->preset_del->setIcon(IconLoader::Load(u"list-remove"_s));
  ui_->preset_save->setIcon(IconLoader::Load(u"document-save"_s));

  preamp_ = AddSlider(tr("Pre-amp"));

  QFrame *line = new QFrame(ui_->slider_container);
  line->setFrameShape(QFrame::VLine);
  line->setFrameShadow(QFrame::Sunken);
  ui_->slider_container->layout()->addWidget(line);

  for (int i = 0; i < kBands; ++i) gain_[i] = AddSlider(BandLabel(EqualizerConstants::kBandFrequencies[i]));

  // Must be done before the signals are connected
  ReloadSettings();

  QObject::connect(ui_->enable_equalizer, &QCheckBox::toggled, this, &Equalizer::EqualizerEnabledChangedSlot);

  QObject::connect(ui_->preset, QOverload<int>::of(&QComboBox::currentIndexChanged), this, QOverload<int>::of(&Equalizer::PresetChanged));
  QObject::connect(ui_->preset_save, &QToolButton::clicked, this, &Equalizer::SavePreset);
  QObject::connect(ui_->preset_del, &QToolButton::clicked, this, &Equalizer::DelPreset);

  QObject::connect(ui_->enable_stereo_balancer, &QCheckBox::toggled, this, &Equalizer::StereoBalancerEnabledChangedSlot);
  QObject::connect(ui_->stereo_balance_slider, &QSlider::valueChanged, this, &Equalizer::StereoBalanceSliderChanged);

  QShortcut *close = new QShortcut(QKeySequence::Close, this);
  QObject::connect(close, &QShortcut::activated, this, &Equalizer::close);

}

Equalizer::~Equalizer() {
  SavePending();
  delete ui_;
}

void Equalizer::ReloadSettings() {

  Settings s;
  s.beginGroup(kSettingsGroup);

  presets_.clear();
  ui_->preset->clear();

  const int count = s.beginReadArray(kPresets);
  for (int i = 0; i < count; ++i) {
    s.setArrayIndex(i);
#ifdef __GNUC__
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Warray-bounds"
#endif
    AddPreset(s.value(kName).toString(), s.value(kParams).value<Equalizer::Params>());
#ifdef __GNUC__
#  pragma GCC diagnostic pop
#endif
  }
  s.endArray();

  if (count == 0) LoadDefaultPresets();

  const QString selected_preset = s.value(kSelectedPreset, QLatin1String(kCustom)).toString();
  const int selected_index = ui_->preset->findData(selected_preset);
  if (selected_index != -1) ui_->preset->setCurrentIndex(selected_index);

  ui_->enable_equalizer->setChecked(s.value(kEnabled, false).toBool());
  ui_->slider_container->setEnabled(ui_->enable_equalizer->isChecked());

  ui_->enable_stereo_balancer->setChecked(s.value(kEnableStereoBalancer, false).toBool());
  SetStereoBalancerControlsEnabled(ui_->enable_stereo_balancer->isChecked());

  ui_->stereo_balance_slider->setValue(s.value(kStereoBalance, 0).toInt());

  // The preset which is shown is loaded, also when the selected preset isn't found, like the default selected preset "custom", which is not the name of the "Custom" preset.
  LoadPreset(ui_->preset->itemData(ui_->preset->currentIndex()).toString());

  // Changes which were not saved to the preset before quitting are still used, without changing the preset.
  const QVariant current_params = s.value(kCurrentParams);
  if (current_params.isValid()) {
    SetParams(current_params.value<Equalizer::Params>());
  }

}

void Equalizer::LoadDefaultPresets() {

  for (const BuiltInPreset &preset : kBuiltInPresets) {
    Params params;
    for (int i = 0; i < kBands; ++i) params.gain[i] = preset.gain[i];
    AddPreset(QString::fromLatin1(preset.name), params);
  }

}

void Equalizer::AddPreset(const QString &name, const Params &params) {

  presets_[name] = params;

  if (ui_->preset->findData(name) == -1) {
    ui_->preset->addItem(PresetDisplayName(name), QVariant(name));
    UpdatePresetDisplayNames();
  }

}

QString Equalizer::PresetEnteredName(const QString &name) {
  return IsBuiltInPreset(name) ? tr(qUtf8Printable(name)) : name;
}

QString Equalizer::PresetDisplayName(const QString &name) const {

  if (IsBuiltInPreset(name)) return tr(qUtf8Printable(name));

  // A preset added by the user, which has the name a built-in preset is shown with in the translation, is shown with a suffix so they can be told apart.
  for (const BuiltInPreset &preset : kBuiltInPresets) {
    const QString built_in_name = QString::fromLatin1(preset.name);
    if (presets_.contains(built_in_name) && tr(preset.name) == name) {
      return tr("%1 (user preset)").arg(name);
    }
  }

  return name;

}

void Equalizer::UpdatePresetDisplayNames() {

  for (int i = 0; i < ui_->preset->count(); ++i) {
    ui_->preset->setItemText(i, PresetDisplayName(ui_->preset->itemData(i).toString()));
  }

}

void Equalizer::PresetChanged(const int index) {

  PresetChanged(ui_->preset->itemData(index).toString());
}

void Equalizer::PresetChanged(const QString &name) {

  if (presets_.contains(last_preset_)) {
    if (presets_[last_preset_] != current_params()) {
      SaveCurrentPreset();
    }
  }

  LoadPreset(name);
  EqualizerParametersChangedSlot();
  Save();

}

void Equalizer::LoadPreset(const QString &name) {

  // Only sets the values of the preset, the values are not saved, and the player is not notified, when loading the settings the player reads the values.
  last_preset_ = name;
  SetParams(presets_.value(name));

}

void Equalizer::SavePreset() {

  QString name = SaveCurrentPreset();
  if (!name.isEmpty()) {
    last_preset_ = name;
    ui_->preset->setCurrentIndex(ui_->preset->findData(name));
  }

}

QString Equalizer::SaveCurrentPreset() {

  QString name_suggested = PresetEnteredName(last_preset_);
  QString name;
  while (true) {
    const QString name_entered = QInputDialog::getText(this, tr("Save preset"), tr("Name"), QLineEdit::Normal, name_suggested);
    if (name_entered.isEmpty()) {
      return QString();
    }

    // The built-in presets are stored under their untranslated name and shown with the translated name, so a name which is shown for a preset saves that preset.
    // The name of the changed preset saves that preset, also when a built-in preset is shown with the same name.
    if (name_entered == PresetEnteredName(last_preset_)) {
      name = last_preset_;
    }
    else {
      const int index = ui_->preset->findText(name_entered);
      name = index == -1 ? name_entered : ui_->preset->itemData(index).toString();
    }

    // Saving over another preset than the one which was changed asks first, if not, the name is asked for again.
    if (name == last_preset_ || !presets_.contains(name)) break;
    const QMessageBox::StandardButton button = QMessageBox::question(this, tr("Save preset"), tr("A preset named \"%1\" already exists. Do you want to replace it?").arg(name_entered), QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (button == QMessageBox::Yes) break;
    name_suggested = name_entered;
  }

  AddPreset(name, current_params());
  Save();
  return name;

}

void Equalizer::DelPreset() {

  QString name = ui_->preset->itemData(ui_->preset->currentIndex()).toString();
  QString name_displayed = ui_->preset->currentText();
  if (!presets_.contains(name) || name.isEmpty()) return;

  const int ret = QMessageBox::question( this, tr("Delete preset"), tr("Are you sure you want to delete the \"%1\" preset?").arg(name_displayed), QMessageBox::Yes, QMessageBox::No);
  if (ret == QMessageBox::No) return;

  presets_.remove(name);
  ui_->preset->removeItem(ui_->preset->currentIndex());
  UpdatePresetDisplayNames();
  Save();

}

EqualizerSlider *Equalizer::AddSlider(const QString &label) {

  EqualizerSlider *ret = new EqualizerSlider(label, ui_->slider_container);
  ui_->slider_container->layout()->addWidget(ret);
  QObject::connect(ret, &EqualizerSlider::ValueChanged, this, &Equalizer::EqualizerParametersChangedSlot);

  return ret;

}

bool Equalizer::is_stereo_balancer_enabled() const {
  return ui_->enable_stereo_balancer->isChecked();
}

bool Equalizer::is_equalizer_enabled() const {
  return ui_->enable_equalizer->isChecked();
}

int Equalizer::preamp_value() const {
  return preamp_->value();
}

QList<int> Equalizer::gain_values() const {

  QList<int> ret;
  ret.reserve(kBands);
  for (int i = 0; i < kBands; ++i) {
    ret << gain_[i]->value();
  }
  return ret;

}

Equalizer::Params Equalizer::current_params() const {

  QList<int> gains = gain_values();

  Params ret;
  ret.preamp = preamp_value();
  std::copy(gains.begin(), gains.end(), ret.gain);
  return ret;

}

float Equalizer::stereo_balance() const {
  return std::clamp(static_cast<float>(ui_->stereo_balance_slider->value()) / 100.0F, -1.0F, 1.0F);
}

void Equalizer::StereoBalancerEnabledChangedSlot(const bool enabled) {

  if (!enabled) {
    ui_->stereo_balance_slider->setValue(0);
    Q_EMIT StereoBalanceChanged(stereo_balance());
  }
  SetStereoBalancerControlsEnabled(enabled);
  Q_EMIT StereoBalancerEnabledChanged(enabled);
  Save();

}

void Equalizer::SetStereoBalancerControlsEnabled(const bool enabled) {

  ui_->label_left->setEnabled(enabled);
  ui_->label_balance->setEnabled(enabled);
  ui_->label_right->setEnabled(enabled);
  ui_->stereo_balance_slider->setEnabled(enabled);

}

void Equalizer::StereoBalanceSliderChanged(const int value) {

  Q_UNUSED(value)

  Q_EMIT StereoBalanceChanged(stereo_balance());
  save_pending_ = true;
  SaveLater();

}

void Equalizer::EqualizerEnabledChangedSlot(const bool enabled) {

  Q_EMIT EqualizerEnabledChanged(enabled);
  ui_->slider_container->setEnabled(enabled);
  Save();

}

void Equalizer::EqualizerParametersChangedSlot() {

  if (loading_) return;
  Q_EMIT EqualizerParametersChanged(preamp_value(), gain_values());

  // The current values are saved also when they are not saved to the preset, since quitting doesn't ask to save the preset.
  save_current_params_pending_ = true;
  SaveLater();

}

void Equalizer::SaveLater() {

  save_timer_->start();

}

// Saves the changes which are saved after a delay now.
void Equalizer::SavePending() {

  save_timer_->stop();

  if (save_pending_) {
    Save();
  }
  if (save_current_params_pending_) {
    SaveCurrentParams();
  }

}

void Equalizer::SaveCurrentParams() {

  save_current_params_pending_ = false;

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kCurrentParams, QVariant::fromValue(current_params()));
  s.endGroup();

}

void Equalizer::SetParams(const Params &params) {

  loading_ = true;
  preamp_->set_value(params.preamp);
  for (int i = 0; i < kBands; ++i) gain_[i]->set_value(params.gain[i]);
  loading_ = false;

}

void Equalizer::Save() {

  save_pending_ = false;

  Settings s;
  s.beginGroup(kSettingsGroup);

  QStringList names;
  names.reserve(presets_.size());
  for (int i = 0; i < ui_->preset->count(); ++i) {
    const QString name = ui_->preset->itemData(i).toString();
    if (presets_.contains(name) && !names.contains(name)) names << name;
  }
  const QStringList preset_names = presets_.keys();
  for (const QString &name : preset_names) {
    if (!names.contains(name)) names << name;
  }

  s.beginWriteArray(kPresets, static_cast<int>(names.size()));
  for (int i = 0; i < names.size(); ++i) {
    s.setArrayIndex(i);
    s.setValue(kName, names.at(i));
    s.setValue(kParams, QVariant::fromValue(presets_.value(names.at(i))));
  }
  s.endArray();

  s.setValue(kSelectedPreset, ui_->preset->itemData(ui_->preset->currentIndex()).toString());
  s.setValue(kEnabled, ui_->enable_equalizer->isChecked());
  s.setValue(kEnableStereoBalancer, ui_->enable_stereo_balancer->isChecked());
  s.setValue(kStereoBalance, ui_->stereo_balance_slider->value());

}

void Equalizer::reject() {

  // Closing the dialog with Escape, the title bar or the close shortcut asks to save the changes to the preset.
  const QString name = ui_->preset->itemData(ui_->preset->currentIndex()).toString();
  if (presets_.contains(name) && presets_[name] != current_params()) {
    SavePreset();
  }

  QDialog::reject();

}

Equalizer::Params::Params() : preamp(0) {
  for (int i = 0; i < Equalizer::kBands; ++i) gain[i] = 0;
}

Equalizer::Params::Params(int g0, int g1, int g2, int g3, int g4, int g5, int g6, int g7, int g8, int g9, int pre) : preamp(pre) {

  gain[0] = g0;
  gain[1] = g1;
  gain[2] = g2;
  gain[3] = g3;
  gain[4] = g4;
  gain[5] = g5;
  gain[6] = g6;
  gain[7] = g7;
  gain[8] = g8;
  gain[9] = g9;

}

bool Equalizer::Params::operator==(const Equalizer::Params &other) const {

  if (preamp != other.preamp) return false;
  for (int i = 0; i < Equalizer::kBands; ++i) {
    if (gain[i] != other.gain[i]) return false;
  }
  return true;

}

bool Equalizer::Params::operator!=(const Equalizer::Params &other) const {
  return !(*this == other);
}

QDataStream &operator<<(QDataStream &s, const Equalizer::Params &p) {

  s << p.preamp;
  for (int i = 0; i < Equalizer::kBands; ++i) s << p.gain[i];
  return s;

}

QDataStream &operator>>(QDataStream &s, Equalizer::Params &p) {

  s >> p.preamp;
  for (int i = 0; i < Equalizer::kBands; ++i) s >> p.gain[i];
  return s;

}
