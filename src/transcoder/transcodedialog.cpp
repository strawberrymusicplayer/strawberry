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
#include <utility>

#include <QtGlobal>
#include <QWidget>
#include <QDialog>
#include <QScreen>
#include <QMainWindow>
#include <QAbstractItemModel>
#include <QtAlgorithms>
#include <QList>
#include <QSet>
#include <QMap>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QDir>
#include <QFileInfo>
#include <QDirIterator>
#include <QFileDialog>
#include <QIcon>
#include <QDateTime>
#include <QComboBox>
#include <QGroupBox>
#include <QHeaderView>
#include <QKeySequence>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QTreeWidget>
#include <QDialogButtonBox>
#include <QSettings>
#include <QTimerEvent>
#include <QShowEvent>
#include <QCloseEvent>
#include <QMessageBox>

#include "core/iconloader.h"
#include "core/song.h"
#include "core/settings.h"
#include "constants/filefilterconstants.h"
#include "constants/transcodersettings.h"
#include "utilities/screenutils.h"
#include "transcodedialog.h"
#include "transcoder.h"
#include "transcoderoptionsdialog.h"
#include "ui_transcodedialog.h"
#include "ui_transcodelogdialog.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr int kProgressInterval = 500;
constexpr int kMaxDestinationItems = 10;
constexpr char kLastAddDir[] = "last_add_dir";
constexpr char kLastImportDir[] = "last_import_dir";
constexpr char kLastOutputFormat[] = "last_output_format";
constexpr char kLastOutputFiletype[] = "last_output_filetype";
constexpr char kGeometry[] = "geometry";
}  // namespace

#ifdef __GNUC__
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Warray-bounds"
#endif

static bool ComparePresetsByName(const TranscoderPreset &left, const TranscoderPreset &right) {
  return left.name_ < right.name_;
}

TranscodeDialog::TranscodeDialog(QMainWindow *mainwindow, QWidget *parent)
    : QDialog(parent),
      mainwindow_(mainwindow),
      ui_(new Ui_TranscodeDialog),
      log_ui_(new Ui_TranscodeLogDialog),
      log_dialog_(new QDialog(this)),
      transcoder_(new Transcoder(this)),
      queued_(0),
      finished_success_(0),
      finished_failed_(0) {

  ui_->setupUi(this);

  setWindowFlags(windowFlags() | Qt::WindowMaximizeButtonHint);

  ui_->files->header()->setSectionResizeMode(QHeaderView::ResizeToContents);

  log_ui_->setupUi(log_dialog_);
  QPushButton *clear_button = log_ui_->buttonBox->addButton(tr("Clear"), QDialogButtonBox::ResetRole);
  QObject::connect(clear_button, &QPushButton::clicked, log_ui_->log, &QPlainTextEdit::clear);

  // Get presets
  QList<TranscoderPreset> presets = Transcoder::GetAllPresets();
  std::sort(presets.begin(), presets.end(), ComparePresetsByName);
  for (const TranscoderPreset &preset : std::as_const(presets)) {
    ui_->format->addItem(QStringLiteral("%1 (.%2)").arg(preset.name_, preset.extension_), QVariant::fromValue(preset));
  }

  // Load settings
  Settings s;
  s.beginGroup(TranscoderSettings::kSettingsGroup);
  last_add_dir_ = s.value(kLastAddDir, QDir::homePath()).toString();
  last_import_dir_ = s.value(kLastImportDir, QDir::homePath()).toString();
  // The file type of the last output format is used, since formats like FLAC and Ogg FLAC have the same codec, the codec was saved before.
  const Song::FileType last_output_filetype = static_cast<Song::FileType>(s.value(kLastOutputFiletype, static_cast<int>(Song::FileType::Unknown)).toInt());
  const QString last_output_format = s.value(kLastOutputFormat, QLatin1String(TranscoderSettings::kDefaultLastOutputFormat)).toString();
  s.endGroup();

  int last_output_format_index = -1;
  for (int i = 0; i < ui_->format->count(); ++i) {
    const TranscoderPreset preset = ui_->format->itemData(i).value<TranscoderPreset>();
    if (last_output_filetype != Song::FileType::Unknown ? preset.filetype_ == last_output_filetype : preset.codec_mimetype_ == last_output_format) {
      last_output_format_index = i;
      break;
    }
  }
  if (last_output_format_index != -1) {
    ui_->format->setCurrentIndex(last_output_format_index);
  }

  // Add a start button
  start_button_ = ui_->button_box->addButton(tr("Start transcoding"), QDialogButtonBox::ActionRole);
  cancel_button_ = ui_->button_box->button(QDialogButtonBox::Cancel);
  close_button_ = ui_->button_box->button(QDialogButtonBox::Close);

  close_button_->setShortcut(QKeySequence::Close);

  // Hide elements
  cancel_button_->hide();
  ui_->progress_group->hide();

  // Connect stuff
  QObject::connect(ui_->add, &QPushButton::clicked, this, &TranscodeDialog::Add);
  QObject::connect(ui_->import, &QPushButton::clicked, this, &TranscodeDialog::Import);
  QObject::connect(ui_->remove, &QPushButton::clicked, this, &TranscodeDialog::Remove);
  QObject::connect(start_button_, &QPushButton::clicked, this, &TranscodeDialog::Start);
  QObject::connect(cancel_button_, &QPushButton::clicked, this, &TranscodeDialog::Cancel);
  QObject::connect(close_button_, &QPushButton::clicked, this, &TranscodeDialog::hide);
  QObject::connect(ui_->details, &QPushButton::clicked, log_dialog_, &QDialog::show);
  QObject::connect(ui_->options, &QPushButton::clicked, this, &TranscodeDialog::Options);
  QObject::connect(ui_->select, &QPushButton::clicked, this, &TranscodeDialog::AddDestination);

  QObject::connect(transcoder_, &Transcoder::JobComplete, this, &TranscodeDialog::JobComplete);
  QObject::connect(transcoder_, &Transcoder::LogLine, this, &TranscodeDialog::LogLine);
  QObject::connect(transcoder_, &Transcoder::AllJobsComplete, this, &TranscodeDialog::AllJobsComplete);

}

TranscodeDialog::~TranscodeDialog() {
  delete log_ui_;
  delete ui_;
}

void TranscodeDialog::showEvent(QShowEvent *e) {

  if (!e->spontaneous()) LoadGeometry();

  QDialog::showEvent(e);

}

void TranscodeDialog::closeEvent(QCloseEvent *e) {

  SaveGeometry();

  QDialog::closeEvent(e);

}

void TranscodeDialog::accept() {

  SaveGeometry();
  QDialog::accept();

}

void TranscodeDialog::reject() {

  SaveGeometry();
  QDialog::reject();

}

void TranscodeDialog::LoadGeometry() {

  Settings s;
  s.beginGroup(TranscoderSettings::kSettingsGroup);
  if (s.contains(kGeometry)) {
    restoreGeometry(s.value(kGeometry).toByteArray());
  }
  s.endGroup();

  // Center the window on the same screen as the mainwindow.
  Utilities::CenterWidgetOnScreen(mainwindow_->screen(), this);

}

void TranscodeDialog::SaveGeometry() {

  Settings s;
  s.beginGroup(TranscoderSettings::kSettingsGroup);
  s.setValue(kGeometry, saveGeometry());
  s.endGroup();

}

void TranscodeDialog::SetWorking(bool working) {

  start_button_->setVisible(!working);
  cancel_button_->setVisible(working);
  close_button_->setVisible(!working);
  ui_->input_group->setEnabled(!working);
  ui_->output_group->setEnabled(!working);
  ui_->progress_group->setVisible(true);

  if (working) {
    progress_timer_.start(kProgressInterval, this);
  }
  else {
    progress_timer_.stop();
  }

}

void TranscodeDialog::Start() {

  SetWorking(true);

  QAbstractItemModel *file_model = ui_->files->model();
  TranscoderPreset preset = ui_->format->itemData(ui_->format->currentIndex()).value<TranscoderPreset>();

  // Add jobs to the transcoder
  // The output files are written later, so the output paths used by the other jobs are kept, otherwise files with the same name, like tracks from different albums, would overwrite each other.
  UsedFilePaths used_output_filepaths;
  int jobs = 0;
  files_without_output_filepath_.clear();
  for (int i = 0; i < file_model->rowCount(); ++i) {
    const QString input_filepath = file_model->index(i, 0).data(Qt::UserRole).toString();
    const QString input_import_dir = ui_->preserve_dir_structure->isChecked() ? file_model->index(i, 2).data(Qt::UserRole).toString() : QString();
    if (input_filepath.isEmpty()) continue;
    const QString output_filepath = GetOutputFileName(input_filepath, input_import_dir, preset, used_output_filepaths);
    // The file isn't transcoded when no unique output file path was found, otherwise it would overwrite another file.
    if (output_filepath.isEmpty()) {
      files_without_output_filepath_ << input_filepath;
      LogLine(tr("Could not find a unique output file name for %1, the file was not transcoded").arg(QDir::toNativeSeparators(input_filepath)));
      continue;
    }
    transcoder_->AddJob(input_filepath, preset, output_filepath);
    ++jobs;
  }

  // Set up the progressbar, the files which weren't transcoded are already finished.
  const int files_without_output_filepath = static_cast<int>(files_without_output_filepath_.count());
  ui_->progress_bar->setMaximum((jobs + files_without_output_filepath) * 100);

  // Reset the UI
  // Only the jobs are remaining, the files which weren't transcoded are failed, otherwise they would stay remaining, since they're never completed.
  queued_ = jobs;
  finished_success_ = 0;
  finished_failed_ = files_without_output_filepath;
  UpdateProgress();
  UpdateStatusText();

  // Start transcoding
  transcoder_->Start();

  // Save the last output format
  Settings s;
  s.beginGroup(TranscoderSettings::kSettingsGroup);
  s.setValue(kLastOutputFiletype, static_cast<int>(preset.filetype_));
  s.remove(kLastOutputFormat);
  s.endGroup();

}

void TranscodeDialog::Cancel() {

  transcoder_->Cancel();
  SetWorking(false);

}

void TranscodeDialog::JobComplete(const QString &input, const QString &output, bool success) {

  Q_UNUSED(input);
  Q_UNUSED(output);

  (*(success ? &finished_success_ : &finished_failed_))++;
  queued_--;

  UpdateStatusText();
  UpdateProgress();

}

void TranscodeDialog::UpdateProgress() {

  int progress = (finished_success_ + finished_failed_) * 100;

  QMap<QString, float> current_jobs = transcoder_->GetProgress();
  const QList<float> values = current_jobs.values();
  for (const float value : values) {
    progress += std::clamp(static_cast<int>(value * 100), 0, 99);
  }

  ui_->progress_bar->setValue(progress);

}

void TranscodeDialog::UpdateStatusText() {

  QStringList sections;

  if (queued_) {
    sections << u"<font color=\"#3467c8\">"_s + tr("%n remaining", "", queued_) + u"</font>"_s;
  }

  if (finished_success_) {
    sections << u"<font color=\"#02b600\">"_s + tr("%n finished", "", finished_success_) + u"</font>"_s;
  }

  if (finished_failed_) {
    sections << u"<font color=\"#b60000\">"_s + tr("%n failed", "", finished_failed_) + u"</font>"_s;
  }

  ui_->progress_text->setText(sections.join(", "_L1));

}

void TranscodeDialog::AllJobsComplete() {

  SetWorking(false);

  if (files_without_output_filepath_.isEmpty()) return;

  QStringList files;
  files.reserve(files_without_output_filepath_.count());
  for (const QString &filepath : std::as_const(files_without_output_filepath_)) {
    files << QDir::toNativeSeparators(filepath);
  }
  files_without_output_filepath_.clear();

  // The message box is opened without its own event loop, since this is also called from Start() when none of the files are transcoded.
  QMessageBox *messagebox = new QMessageBox(QMessageBox::Warning, tr("Transcoding"), tr("Could not find a unique output file name for %n file(s), these files were not transcoded.", "", static_cast<int>(files.count())), QMessageBox::Ok, this);
  messagebox->setDetailedText(files.join(u'\n'));
  messagebox->setAttribute(Qt::WA_DeleteOnClose);
  messagebox->open();

}

void TranscodeDialog::Add() {

  QStringList filenames = QFileDialog::getOpenFileNames(
      this, tr("Add files to transcode"), last_add_dir_,
      QStringLiteral("%1 (%2);;%3").arg(tr("Music"), QLatin1String(kAudioFileFilter), tr(kAllFilesFilterSpec)));

  if (filenames.isEmpty()) return;

  SetFilenames(filenames);

  last_add_dir_ = filenames[0];
  Settings s;
  s.beginGroup(TranscoderSettings::kSettingsGroup);
  s.setValue(kLastAddDir, last_add_dir_);
  s.endGroup();

}

void TranscodeDialog::Import() {

  QString path = QFileDialog::getExistingDirectory(this, tr("Open a directory to import music from"), last_import_dir_, QFileDialog::ShowDirsOnly);

  if (path.isEmpty()) return;

  SetImportFilenames(AudioFilesInDirectory(path), path);

  last_import_dir_ = path;
  Settings s;
  s.beginGroup(TranscoderSettings::kSettingsGroup);
  s.setValue(kLastImportDir, last_import_dir_);
  s.endGroup();

}

QStringList TranscodeDialog::AudioFilesInDirectory(const QString &path) {

  // Only the audio files are imported, a playlist like a CUE sheet can't be transcoded.
  const QStringList audio_types = QString::fromLatin1(kAudioFileFilter).split(u' ', Qt::SkipEmptyParts);
  QDirIterator files(path, audio_types, QDir::Files | QDir::Readable, QDirIterator::Subdirectories);

  QStringList filenames;
  while (files.hasNext()) {
    filenames << files.next();
  }

  return filenames;

}

// Returns the items of the files in the list, by filename.
QHash<QString, QTreeWidgetItem*> TranscodeDialog::ListedFiles() const {

  QHash<QString, QTreeWidgetItem*> items;
  for (int i = 0; i < ui_->files->topLevelItemCount(); ++i) {
    QTreeWidgetItem *item = ui_->files->topLevelItem(i);
    items.insert(item->data(0, Qt::UserRole).toString(), item);
  }

  return items;

}

void TranscodeDialog::SetFilenames(const QStringList &filenames) {

  // The transcoder transcodes whole files, so a file is only added once, like the audio file of the tracks of a CUE sheet.
  QHash<QString, QTreeWidgetItem*> listed_files = ListedFiles();

  for (const QString &filename : filenames) {
    if (listed_files.contains(filename)) continue;

    QString name = filename.section(u'/', -1, -1);
    QString path = filename.section(u'/', 0, -2);

    QTreeWidgetItem *item = new QTreeWidgetItem(ui_->files, QStringList() << name << path);
    item->setData(0, Qt::UserRole, filename);
    listed_files.insert(filename, item);
  }

}

void TranscodeDialog::SetImportFilenames(const QStringList &filenames, const QString &import_dir) {

  // A file which is already listed, like when the directory is imported again, is not added again, otherwise it would be transcoded again, to another output file.
  QHash<QString, QTreeWidgetItem*> listed_files = ListedFiles();

  for (const QString &filename : filenames) {
    QString output_dir = filename.section(u'/', import_dir.count(u'/'), -2);

    if (QTreeWidgetItem *listed_item = listed_files.value(filename)) {
      // A file which was added without importing a directory gets the output directory of the import, so the directory structure is also kept for it.
      // A file which was imported before keeps the output directory of that import.
      if (!listed_item->data(2, Qt::UserRole).isValid()) {
        listed_item->setText(2, output_dir);
        listed_item->setData(2, Qt::UserRole, output_dir);
      }
      continue;
    }

    QString name = filename.section(u'/', -1, -1);
    QString path = filename.section(u'/', 0, -2);

    QTreeWidgetItem *item = new QTreeWidgetItem(ui_->files, QStringList() << name << path << output_dir);
    item->setData(0, Qt::UserRole, filename);
    item->setData(2, Qt::UserRole, output_dir);
    listed_files.insert(filename, item);
  }

}

void TranscodeDialog::Remove() { qDeleteAll(ui_->files->selectedItems()); }

void TranscodeDialog::LogLine(const QString &message) {

  QString date(QDateTime::currentDateTime().toString(Qt::TextDate));
  log_ui_->log->appendPlainText(QStringLiteral("%1: %2").arg(date, message));

}

void TranscodeDialog::timerEvent(QTimerEvent *e) {

  QDialog::timerEvent(e);

  if (e->timerId() == progress_timer_.timerId()) {
    UpdateProgress();
  }

}

void TranscodeDialog::Options() {

  TranscoderPreset preset = ui_->format->itemData(ui_->format->currentIndex()).value<TranscoderPreset>();

  TranscoderOptionsDialog dialog(preset.filetype_, this);
  if (dialog.is_valid()) {
    dialog.exec();
  }

}

// Adds a folder to the destination box.
void TranscodeDialog::AddDestination() {

  int index = ui_->destination->currentIndex();
  QString initial_dir = (!ui_->destination->itemData(index).isNull() ? ui_->destination->itemData(index).toString() : QDir::homePath());
  QString dir = QFileDialog::getExistingDirectory(this, tr("Add folder"), initial_dir);

  if (!dir.isEmpty()) {
    // Keep only a finite number of items in the box.
    while (ui_->destination->count() >= kMaxDestinationItems) {
      ui_->destination->removeItem(1);  // The oldest folder item.
    }

    QIcon icon = IconLoader::Load(u"folder"_s);
    QVariant data_var = QVariant::fromValue(dir);
    // Do not insert duplicates.
    int duplicate_index = ui_->destination->findData(data_var);
    if (duplicate_index == -1) {
      ui_->destination->addItem(icon, dir, data_var);
      ui_->destination->setCurrentIndex(ui_->destination->count() - 1);
    }
    else {
      ui_->destination->setCurrentIndex(duplicate_index);
    }
  }

}

// Returns the rightmost non-empty part of 'path'.
QString TranscodeDialog::TrimPath(const QString &path) {
  return path.section(u'/', -1, -1, QString::SectionSkipEmpty);
}

QString TranscodeDialog::GetOutputFileName(const QString &input_filepath, const QString &input_import_dir, const TranscoderPreset &preset, UsedFilePaths &used_output_filepaths) const {

  QString destination_path = ui_->destination->itemData(ui_->destination->currentIndex()).toString();
  QString output_filepath;
  if (destination_path.isEmpty()) {
    // Keep the original path.
    output_filepath = ReplaceExtension(input_filepath, preset.extension_);
  }
  else {
    const QString filename = ReplaceExtension(TrimPath(input_filepath), preset.extension_);
    // If checkbox for preserving import directory structure is checked validate the path exists
    if (ui_->preserve_dir_structure->isChecked()) {
      const QString path = destination_path + u'/' + input_import_dir;
      const QDir dir(path);
      if (!dir.exists()) {
        dir.mkpath(u"."_s);
      }
      output_filepath = path + u'/' + filename;
    }
    // Otherwise no modifications to the output path
    else {
      output_filepath = destination_path + u'/' + filename;
    }
  }

  if (output_filepath.isEmpty()) return QString();

  return UniqueFilePath(output_filepath, used_output_filepaths);

}

// Returns the file path with the extension of the file name replaced, or added when the file name has no extension.
QString TranscodeDialog::ReplaceExtension(const QString &filepath, const QString &extension) {

  // Only a dot in the file name starts the extension, not a dot in a directory name, and a file name starting with a dot, like a hidden file, has no extension.
  const qsizetype filename_start = filepath.lastIndexOf(u'/') + 1;
  const qsizetype extension_start = filepath.lastIndexOf(u'.');
  const QString filepath_without_extension = extension_start > filename_start ? filepath.left(extension_start) : filepath;

  return filepath_without_extension + u'.' + extension;

}

// Returns the file path, or the file path with a number added when the file exists or the path is used by another output file, and adds the returned path to the used paths.
// Returns an empty string when all the numbers are used, then the file can't be transcoded without overwriting another file.
QString TranscodeDialog::UniqueFilePath(const QString &filepath, UsedFilePaths &used_filepaths) {

  // The directory is only resolved once, since all the paths which are tried are in the same directory.
  const QFileInfo fileinfo(filepath);
  const QString directory = Transcoder::OutputDirectory(filepath);
  const auto key = [&directory](const QString &filename) { return Transcoder::OutputKey(directory, filename); };
  // Symbolic links are never used, also dangling links, since they could point to the output file of another file.
  const auto is_used = [&used_filepaths, &fileinfo, &key](const QString &filename) {
    const QFileInfo fileinfo_used(fileinfo.path() + QLatin1Char('/') + filename);
    return used_filepaths.keys.contains(key(filename)) || fileinfo_used.exists() || fileinfo_used.isSymLink();
  };

  QString unique_filepath = filepath;
  QString filename = fileinfo.fileName();
  if (is_used(filename)) {
    // Start with the number after the last number used for this path, otherwise all the numbers would be tried again for each file with the same name.
    const QString original_key = key(filename);
    int i = used_filepaths.next_numbers.value(original_key, 1);
    bool found = false;
    for (; i < kMaxFilePathNumber; ++i) {
      filename = QStringLiteral("%1-%2.%3").arg(fileinfo.completeBaseName(), QString::number(i), fileinfo.suffix());
      if (!is_used(filename)) {
        found = true;
        break;
      }
    }
    // When all the numbers are used, the last file path which was tried is used too, so no file path is returned.
    // The numbers aren't tried again for the next file with the same name.
    if (!found) {
      used_filepaths.next_numbers.insert(original_key, kMaxFilePathNumber);
      return QString();
    }
    used_filepaths.next_numbers.insert(original_key, i + 1);
    unique_filepath = fileinfo.path() + QLatin1Char('/') + filename;
  }

  used_filepaths.keys.insert(key(filename));

  return unique_filepath;

}

// Returns a key which is the same for paths to the same file, also when they are written differently.
QString TranscodeDialog::FilePathKey(const QString &filepath) {

  // The same keys as the transcoder, so the outputs are compared the same way.
  return Transcoder::OutputKey(filepath);

}

#ifdef __GNUC__
#  pragma GCC diagnostic pop
#endif
