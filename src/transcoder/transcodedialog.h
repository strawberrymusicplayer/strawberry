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

#ifndef TRANSCODEDIALOG_H
#define TRANSCODEDIALOG_H

#include "config.h"

#include <QObject>
#include <QDialog>
#include <QSet>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QBasicTimer>

class QWidget;
class QMainWindow;
class QPushButton;
class QTimerEvent;
class QShowEvent;
class QCloseEvent;
class QTreeWidgetItem;
class Transcoder;
class Ui_TranscodeDialog;
class Ui_TranscodeLogDialog;
struct TranscoderPreset;

class TranscodeDialog : public QDialog {
  Q_OBJECT

 public:
  explicit TranscodeDialog(QMainWindow *mainwindow, QWidget *parent = nullptr);
  ~TranscodeDialog() override;

  void SetFilenames(const QStringList &filenames);
  void SetImportFilenames(const QStringList &filenames, const QString &import_dir);

  static QStringList AudioFilesInDirectory(const QString &path);

  // The output paths used by the files which are transcoded.
  struct UsedFilePaths {
    // The keys from FilePathKey().
    QSet<QString> keys;
    // The next number to add to each output path which was used, so the numbers which are used are not tried again for each file.
    QHash<QString, int> next_numbers;
  };

  // The numbers added to a file path to make it unique are below this.
  static constexpr int kMaxFilePathNumber = 1000000;

  // Returns the file path, or the file path with a number added when the file exists or the path is used by another output file, and adds the returned path to the used paths.
  // Returns an empty string when all the numbers are used, then the file can't be transcoded without overwriting another file.
  static QString UniqueFilePath(const QString &filepath, UsedFilePaths &used_filepaths);
  // Returns a key which is the same for paths to the same file, also when they are written differently.
  static QString FilePathKey(const QString &filepath);
  // Returns the file path with the extension of the file name replaced, or added when the file name has no extension.
  static QString ReplaceExtension(const QString &filepath, const QString &extension);

 protected:
  void showEvent(QShowEvent *e) override;
  void closeEvent(QCloseEvent *e) override;
  void timerEvent(QTimerEvent *e) override;

 private:
  // Returns the items of the files in the list, by filename.
  QHash<QString, QTreeWidgetItem*> ListedFiles() const;
  void LoadGeometry();
  void SaveGeometry();
  void SetWorking(bool working);
  void UpdateStatusText();
  void UpdateProgress();
  static QString TrimPath(const QString &path);
  QString GetOutputFileName(const QString &input, const QString &input_import_dir, const TranscoderPreset &preset, UsedFilePaths &used_output_filepaths) const;

 private Q_SLOTS:
  void Add();
  void Import();
  void Remove();
  void Start();
  void Cancel();
  void JobComplete(const QString &input, const QString &output, bool success);
  void AllJobsComplete();
  void LogLine(const QString &message);
  void Options();
  void AddDestination();
  void accept() override;
  void reject() override;

 private:
  QMainWindow *mainwindow_;
  Ui_TranscodeDialog *ui_;
  Ui_TranscodeLogDialog *log_ui_;
  QDialog *log_dialog_;

  QBasicTimer progress_timer_;

  QPushButton *start_button_;
  QPushButton *cancel_button_;
  QPushButton *close_button_;

  QString last_add_dir_;
  QString last_import_dir_;

  Transcoder *transcoder_;
  int queued_;
  int finished_success_;
  int finished_failed_;
  // The files which weren't transcoded since no unique output file path was found, they are shown when all the jobs are complete.
  QStringList files_without_output_filepath_;
};

#endif  // TRANSCODEDIALOG_H
