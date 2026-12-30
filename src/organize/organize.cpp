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

#include <algorithm>

#include <QtGlobal>

#include <functional>
#include <utility>
#include <chrono>

#include <QThread>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTimer>
#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>
#include <QSet>
#include <QHash>
#include <QUrl>
#include <QImage>
#include <QImageReader>
#include <QByteArray>
#include <QCryptographicHash>
#include <QMimeDatabase>
#include <QIODevice>
#include <QTemporaryDir>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/taskmanager.h"
#include "core/musicstorage.h"
#include "core/song.h"
#include "utilities/strutils.h"
#include "utilities/imageutils.h"
#include "utilities/fileutils.h"
#include "tagger/taggerclient.h"
#include "tagger/savetagcoverdata.h"
#include "organize.h"
#include "transcoder/transcoder.h"

using namespace std::chrono_literals;
using namespace Qt::Literals::StringLiterals;

class OrganizeFormat;

namespace {

constexpr int kBatchSize = 10;
constexpr int kTranscodeProgressInterval = 500;
// The space the album cover files in the temporary directory can use before the oldest are removed.
constexpr qint64 kAlbumCoverTempMaxSize = 64LL * 1024LL * 1024LL;

// Returns the cover destination with the extension of the cover file which is copied to it, a scaled cover is a JPEG file, so it gets the extension of one.
QString AlbumCoverDestinationForFile(const QString &cover_dest, const QString &cover_filename) {

  const QString suffix = QFileInfo(cover_filename).suffix();
  const QFileInfo cover_dest_info(cover_dest);
  if (suffix.isEmpty() || suffix == cover_dest_info.suffix()) return cover_dest;

  return cover_dest_info.path() + u'/' + cover_dest_info.completeBaseName() + u'.' + suffix;

}

}  // namespace

Organize::Organize(const SharedPtr<TaskManager> task_manager,
                   const SharedPtr<TaggerClient> tagger_client,
                   const SharedPtr<MusicStorage> destination,
                   const OrganizeFormat &format,
                   const bool copy,
                   const bool overwrite,
                   const bool albumcover,
                   const NewSongInfoList &songs_info,
                   const QStringList &original_roots,
                   const bool eject_after,
                   const QString &playlist,
                   QObject *parent)

    : QObject(parent),
      thread_(nullptr),
      task_manager_(task_manager),
      tagger_client_(tagger_client),
      transcoder_(new Transcoder(this)),
      process_files_timer_(new QTimer(this)),
      destination_(destination),
      transcode_mode_(destination->GetTranscodeMode()),
      transcode_format_(destination->GetTranscodeFormat()),
      albumcover_options_(destination->GetAlbumCoverOptions()),
      format_(format),
      copy_(copy),
      overwrite_(overwrite),
      albumcover_(albumcover),
      eject_after_(eject_after),
      original_roots_(original_roots),
      task_count_(static_cast<quint64>(songs_info.count())),
      playlist_(playlist),
      tasks_complete_(0),
      albumcover_temp_size_(0),
      albumcover_temp_count_(0),
      started_(false),
      task_id_(0),
      current_copy_progress_(0),
      finished_(false) {

  original_thread_ = thread();

  if (!destination_->LocalPath().isEmpty()) {
    original_roots_ << destination_->LocalPath();
  }

  process_files_timer_->setSingleShot(true);
  process_files_timer_->setInterval(100ms);
  QObject::connect(process_files_timer_, &QTimer::timeout, this, &Organize::ProcessSomeFiles);

  tasks_pending_.reserve(songs_info.count());
  SongList songs;
  songs.reserve(songs_info.count());
  for (const NewSongInfo &song_info : songs_info) {
    tasks_pending_ << Task(song_info);
    songs << song_info.song_;
  }
  unique_filenames_ = UniqueFilenames(destination_->LocalPath(), songs);

}

Organize::~Organize() {

  // The thread is deleted when it finished.
  if (thread_) {
    thread_->quit();
  }

}

void Organize::Start() {

  if (thread_) return;

  task_id_ = task_manager_->StartTask(tr("Organizing files"));
  task_manager_->SetTaskBlocksCollectionScans(task_id_);

  // The thread is deleted in the original thread when it finished, since this can be deleted before the thread finished.
  thread_ = new QThread;
  QObject::connect(thread_, &QThread::started, this, &Organize::ProcessSomeFiles);
  QObject::connect(thread_, &QThread::finished, thread_, &QThread::deleteLater);
  // This is deleted when the thread finished, not when processing finished, since the thread still uses this when the slot processing the files returns, deleting it in the original thread before that crashes.
  QObject::connect(thread_, &QThread::finished, this, &QObject::deleteLater);

  QObject::connect(transcoder_, &Transcoder::JobComplete, this, &Organize::FileTranscoded);
  QObject::connect(transcoder_, &Transcoder::LogLine, this, &Organize::LogLine);

  moveToThread(thread_);
  thread_->start();

}

void Organize::ProcessSomeFiles() {

  if (finished_) return;

  if (!started_) {
    if (!destination_->StartCopy(supported_filetypes_)) {
      // Failed to start - mark everything as failed :(
      for (const Task &task : std::as_const(tasks_pending_)) {
        files_with_errors_ << task.song_info_.song_.url().toLocalFile();
      }
      tasks_pending_.clear();
    }
    started_ = true;
  }

  // None left?
  if (tasks_pending_.isEmpty()) {
    if (!tasks_transcoding_.isEmpty()) {
      // Just wait - FileTranscoded will start us off again in a little while
      qLog(Debug) << "Waiting for transcoding jobs";
      transcode_progress_timer_.start(kTranscodeProgressInterval, this);
      return;
    }

    UpdateProgress();

    QString error_text;
    const bool success = destination_->FinishCopy(files_with_errors_.isEmpty(), error_text);
    if (!success && !error_text.isEmpty()) {
      log_ << error_text;
    }
    // Ejecting uses the device model, which belongs to the original thread.
    if (eject_after_) {
      QMetaObject::invokeMethod(original_thread_, [destination = destination_]() { destination->Eject(); }, Qt::QueuedConnection);
    }

    task_manager_->SetTaskFinished(task_id_);

    Q_EMIT Finished(files_with_errors_, log_, success);

    // Stop this thread, then move back to the original thread, this is deleted there when the thread finished.
    finished_ = true;
    thread_->quit();
    thread_ = nullptr;
    moveToThread(original_thread_);
    return;
  }

  // We process files in batches so we can be cancelled part-way through.
  for (int i = 0; i < kBatchSize; ++i) {
    SetSongProgress(0);

    if (tasks_pending_.isEmpty()) break;

    Task task = tasks_pending_.takeFirst();
    qLog(Info) << "Processing" << task.song_info_.song_.url().toLocalFile();

    // Use a Song instead of a tag reader
    Song song = task.song_info_.song_;
    if (!song.is_valid()) {
      tasks_complete_++;  // Otherwise progress never reaches 100%.
      continue;
    }

    // The tracks of a CUE sheet are in one audio file, organizing them would copy the whole file for each track, or move it away from the other tracks and the CUE sheet, so they are skipped.
    if (song.has_cue()) {
      const QString filename = song.url().toLocalFile();
      if (!cue_files_skipped_.contains(filename)) {
        cue_files_skipped_ << filename;
        files_with_errors_ << filename;
        log_ << tr("The tracks of the CUE sheet %1 were not organized, the tracks of a CUE sheet can't be organized.").arg(QDir::toNativeSeparators(song.cue_path()));
      }
      tasks_complete_++;
      continue;
    }

    // Maybe this file is one that's been transcoded already?
    if (!task.transcoded_filename_.isEmpty()) {
      qLog(Debug) << "This file has already been transcoded";

      // Set the new filetype on the song so the formatter gets it right
      song.set_filetype(task.new_filetype_);

      // Fiddle the filename extension as well to match the new type
      song.set_url(QUrl::fromLocalFile(Utilities::FiddleFileExtension(song.basefilename(), task.new_extension_)));
      song.set_basefilename(Utilities::FiddleFileExtension(song.basefilename(), task.new_extension_));
      task.song_info_.new_filename_ = Utilities::FiddleFileExtension(task.song_info_.new_filename_, task.new_extension_);

      // Have to set this to the size of the new file or else funny stuff happens
      song.set_filesize(QFileInfo(task.transcoded_filename_).size());
    }
    else {
      // Figure out if we need to transcode it
      Song::FileType dest_type = CheckTranscode(song.filetype());
      if (dest_type != Song::FileType::Unknown) {
        // Get the preset
        TranscoderPreset preset = Transcoder::PresetForFileType(dest_type);

        // The new extension can make the filename the same as the filename of another song, so make it unique now that the extension is known.
        QString dest_filename_with_new_ext = Utilities::FiddleFileExtension(task.song_info_.new_filename_, preset.extension_);
        if (task.song_info_.unique_filename_) {
          dest_filename_with_new_ext = unique_filenames_.Make(dest_filename_with_new_ext, task.song_info_.song_.url().toLocalFile());
          task.song_info_.new_filename_ = dest_filename_with_new_ext;
        }

        // Check if the destination file already exists and we're not allowed to overwrite
        if (ShouldSkipFile(dest_filename_with_new_ext)) {
          qLog(Debug) << "Skipping" << task.song_info_.song_.url().toLocalFile() << ", destination file already exists";
          tasks_complete_++;
          continue;
        }

        qLog(Debug) << "Transcoding with" << preset.name_;

        task.transcoded_filename_ = transcoder_->GetFile(task.song_info_.song_.url().toLocalFile(), preset);
        if (task.transcoded_filename_.isEmpty()) {
          files_with_errors_ << task.song_info_.song_.url().toLocalFile();
          log_ << tr("Could not create a temporary directory for transcoding %1").arg(QDir::toNativeSeparators(task.song_info_.song_.url().toLocalFile()));
          tasks_complete_++;
          continue;
        }
        task.new_extension_ = preset.extension_;
        task.new_filetype_ = dest_type;
        tasks_transcoding_[task.song_info_.song_.url().toLocalFile()] = task;
        qLog(Debug) << "Transcoding to" << task.transcoded_filename_;

        // Start the transcoding - this will happen in the background and FileTranscoded() will get called when it's done.
        // At that point the task will get re-added to the pending queue with the new filename.
        transcoder_->AddJob(task.song_info_.song_.url().toLocalFile(), preset, task.transcoded_filename_);
        transcoder_->Start();
        continue;
      }
    }

    // Make the filename unique among the songs copied, transcoded songs got their filename when transcoding was started.
    if (task.transcoded_filename_.isEmpty() && task.song_info_.unique_filename_) {
      task.song_info_.new_filename_ = unique_filenames_.Make(task.song_info_.new_filename_, task.song_info_.song_.url().toLocalFile());
    }

    // Check if the destination file already exists and we're not allowed to overwrite
    if (ShouldSkipFile(task.song_info_.new_filename_)) {
      qLog(Debug) << "Skipping" << task.song_info_.song_.url().toLocalFile() << ", destination file already exists";
      tasks_complete_++;
      continue;
    }

    MusicStorage::CopyJob job;
    job.source_ = task.transcoded_filename_.isEmpty() ? task.song_info_.song_.url().toLocalFile() : task.transcoded_filename_;
    // The source of a transcoded file is a temporary file, which is removed below, so the original is removed instead.
    job.original_source_ = task.song_info_.song_.url().toLocalFile();
    // The original root is only used for removing the directories left by moving the song.
    if (!copy_) job.original_root_ = OriginalRootOfMovedSong(job.original_source_);
    job.destination_ = task.song_info_.new_filename_;
    job.metadata_ = song;
    job.overwrite_ = overwrite_;
    job.albumcover_ = albumcover_;
    job.remove_original_ = !copy_;
    job.playlist_ = playlist_;

    if (task.song_info_.song_.art_manual_is_valid() && !task.song_info_.song_.art_unset()) {
      if (task.song_info_.song_.art_manual().isLocalFile() && QFile::exists(task.song_info_.song_.art_manual().toLocalFile())) {
        job.cover_source_ = task.song_info_.song_.art_manual().toLocalFile();
      }
      else if (task.song_info_.song_.art_manual().scheme().isEmpty() && QFile::exists(task.song_info_.song_.art_manual().path())) {
        job.cover_source_ = task.song_info_.song_.art_manual().path();
      }
    }
    else if (task.song_info_.song_.art_automatic_is_valid()) {
      if (task.song_info_.song_.art_automatic().isLocalFile() && QFile::exists(task.song_info_.song_.art_automatic().toLocalFile())) {
        job.cover_source_ = task.song_info_.song_.art_automatic().toLocalFile();
      }
      else if (task.song_info_.song_.art_automatic().scheme().isEmpty() && QFile::exists(task.song_info_.song_.art_automatic().path())) {
        job.cover_source_ = task.song_info_.song_.art_automatic().path();
      }
    }
    else if (destination_->source() == Song::Source::Device) {
      const TaggerResult result = tagger_client_->LoadCoverImageBlocking(task.song_info_.song_.url().toLocalFile(), job.cover_image_);
      if (!result.success()) {
        qLog(Error) << "Could not load embedded art from" << task.song_info_.song_.url() << result.error_string();
      }
    }

    if (!job.cover_source_.isEmpty()) {
      job.cover_dest_ = QFileInfo(job.destination_).path() + QLatin1Char('/') + QFileInfo(job.cover_source_).fileName();
    }

    // The song is not copied when its album cover could not be changed, since it would be copied with the wrong cover, or without one.
    QString albumcover_error_text;
    if (!PrepareAlbumCover(task, song, job, albumcover_error_text)) {
      files_with_errors_ << task.song_info_.song_.basefilename();
      log_ << albumcover_error_text;
      if (!task.transcoded_filename_.isEmpty()) {
        QFile::remove(task.transcoded_filename_);
      }
      if (!task.albumcover_filename_.isEmpty()) {
        Utilities::RemoveFileAlsoReadOnly(task.albumcover_filename_);
      }
      tasks_complete_++;
      continue;
    }
    job.metadata_ = song;

    job.progress_ = std::bind(&Organize::SetSongProgress, this, std::placeholders::_1, !task.transcoded_filename_.isEmpty());

    bool song_installed = false;
    job.song_installed_ = [&song_installed]() { song_installed = true; };

    QString error_text;
    if (destination_->CopyToStorage(job, error_text)) {
      // The song uses the album cover at the destination now, so it's not replaced by the cover of another album later in this run.
      if (!job.cover_dest_.isEmpty() && !destination_->LocalPath().isEmpty()) {
        ReserveAlbumCoverDestination(AlbumCoverDestination(job));
      }
      // The original file was moved, so its filename can be used by other songs now.
      if (job.remove_original_) {
        unique_filenames_.Release(task.song_info_.song_.url().toLocalFile());
      }
      if (job.remove_original_ && song.is_local_collection_song() && destination_->source() == Song::Source::Collection) {
        // Notify other aspects of system that song has been invalidated
        QString root = destination_->LocalPath();
        QFileInfo new_file = QFileInfo(root + QLatin1Char('/') + task.song_info_.new_filename_);
        Q_EMIT SongPathChanged(song, new_file, destination_->collection_directory_id());
      }
    }
    else {
      files_with_errors_ << task.song_info_.song_.basefilename();
      if (!error_text.isEmpty()) {
        log_ << error_text;
      }
      // The song can be at the destination when the storage reports an error, for example when the original could not be removed after it was moved, the storage reports that.
      // Then it uses the album cover at the destination, so it's not replaced by the cover of another album later in this run either.
      // When the song could not be copied, the storage removed the album cover copied for it, or restored the cover it replaced.
      if (song_installed && !job.cover_dest_.isEmpty() && !destination_->LocalPath().isEmpty() && QFileInfo::exists(AlbumCoverDestination(job))) {
        ReserveAlbumCoverDestination(AlbumCoverDestination(job));
      }
    }

    // Clean up the temporary transcoded file
    if (!task.transcoded_filename_.isEmpty()) {
      QFile::remove(task.transcoded_filename_);
    }
    if (!task.albumcover_filename_.isEmpty()) {
      Utilities::RemoveFileAlsoReadOnly(task.albumcover_filename_);
    }

    tasks_complete_++;
  }
  SetSongProgress(0);

  if (!process_files_timer_->isActive()) {
    process_files_timer_->start();
  }


}

bool Organize::ShouldSkipFile(const QString &filename) const {

  if (overwrite_) {
    return false;
  }

  return QFile::exists(destination_->LocalPath() + QLatin1Char('/') + filename);

}

// Returns the innermost of the collection or device directories containing the file, empty directories left by moving it are removed up to that directory.
// Returns an empty string when none of them contain the file.
QString Organize::OriginalRoot(const QStringList &roots, const QString &filename) {

  // Use the innermost directory containing the file, in case a collection directory is inside another one.
  // The directory of the file is used, so a song which is a link to a file elsewhere gets the root of the link, not of the file it links to.
  // The directories are compared with links resolved, so a directory linked from inside another directory is used instead of the directory containing the link.
  const QString directory = QFileInfo(filename).absolutePath();
  QString original_root;
  for (const QString &root : roots) {
    if (!Utilities::PathIsSameOrInsideDirectory(directory, root)) continue;
    const QString canonical_root = QFileInfo(root).canonicalFilePath();
    if (canonical_root.length() > original_root.length()) {
      original_root = canonical_root;
    }
  }

  return original_root;

}

// Returns OriginalRoot() of the file, which is only found once for the songs in the same directory.
QString Organize::OriginalRootOfMovedSong(const QString &filename) {

  // OriginalRoot() uses the directory of the file, so the root is the same for all the files in the directory.
  const QString directory = QFileInfo(filename).absolutePath();
  QHash<QString, QString>::const_iterator it = original_root_by_directory_.constFind(directory);
  if (it == original_root_by_directory_.cend()) {
    it = original_root_by_directory_.insert(directory, OriginalRoot(original_roots_, filename));
  }

  return it.value();

}

// The current files of the songs in the destination are reserved, so other songs don't get their filename, which would overwrite them before they are organized.
Organize::UniqueFilenames::UniqueFilenames(const QString &root, const SongList &songs) {

  if (!root.isEmpty()) {
    root_ = QDir::cleanPath(root);
    root_key_ = Key(root_);
    if (!root_key_.endsWith(u'/')) root_key_.append(u'/');
  }

  for (const Song &song : songs) {
    const QString key = RootRelativeKey(song.url().toLocalFile());
    if (!key.isEmpty()) {
      ++reserved_[key];
    }
  }

}

// The filenames are compared case-insensitively and in the same Unicode normalization form, since they are the same files on filesystems which don't distinguish them.
QString Organize::UniqueFilenames::Key(const QString &filename) {

  return filename.normalized(QString::NormalizationForm_C).toCaseFolded();

}

QString Organize::UniqueFilenames::RootRelativeKey(const QString &source_filename) const {

  if (root_key_.isEmpty() || source_filename.isEmpty()) return QString();

  const QString key = Key(QDir::cleanPath(source_filename));
  if (!key.startsWith(root_key_)) return QString();

  return key.mid(root_key_.length());

}

// Releases the reservation of the current file of a song, when it was moved, so other songs can use its filename.
void Organize::UniqueFilenames::Release(const QString &source_filename) {

  const QString source_key = RootRelativeKey(source_filename);
  if (!source_key.isEmpty() && reserved_.contains(source_key)) {
    if (--reserved_[source_key] <= 0) {
      reserved_.remove(source_key);
    }
  }

}

bool Organize::UniqueFilenames::IsAvailable(const QString &filename, const QString &key, const QString &source_filename, const QString &source_key) const {

  if (used_.contains(key)) return false;
  if (!reserved_.contains(key)) return true;

  // The song can keep its own file, with the exact same path.
  // A path which only matches ignoring case, like when only the case of the filename changes, is only allowed when no other song has a file matching it, since that would be the file of another song on case-sensitive filesystems.
  // Its file stays reserved, since it's still needed until the song is organized, and when copying, the original file is kept.
  const bool own_file = !root_.isEmpty() && !source_filename.isEmpty() && QDir::cleanPath(root_ + u'/' + filename) == QDir::cleanPath(source_filename);
  const bool only_own_reservation = source_key == key && reserved_.value(key) == 1;

  return own_file || only_own_reservation;

}

// Returns the filename, or the filename with a number added when it's used by another song, like "foo(2).mp3".
// The song can keep its own current file, source_filename.
QString Organize::UniqueFilenames::Make(const QString &filename, const QString &source_filename) {

  const QString source_key = RootRelativeKey(source_filename);

  const QString key = Key(filename);
  if (IsAvailable(filename, key, source_filename, source_key)) {
    used_.insert(key);
    return filename;
  }

  const QFileInfo fileinfo(filename);
  const QString path_without_extension = Utilities::PathWithoutFilenameExtension(filename);
  const QString suffix = fileinfo.suffix().isEmpty() ? QString() : u'.' + fileinfo.suffix();

  // When the song's own file is a numbered filename of this filename, for example when it was organized before, it keeps it.
  // This is checked first, the number can be lower than the next number when the songs are organized in another order.
  const QString numbered_prefix_key = Key(path_without_extension + u'(');
  const QString numbered_suffix_key = Key(u')' + suffix);
  if (source_key.length() > numbered_prefix_key.length() + numbered_suffix_key.length() && source_key.startsWith(numbered_prefix_key) && source_key.endsWith(numbered_suffix_key)) {
    bool ok = false;
    const int number = source_key.mid(numbered_prefix_key.length(), source_key.length() - numbered_prefix_key.length() - numbered_suffix_key.length()).toInt(&ok);
    if (ok && number >= 2) {
      const QString own_filename = path_without_extension + u'(' + QString::number(number) + u')' + suffix;
      const QString own_key = Key(own_filename);
      if (IsAvailable(own_filename, own_key, source_filename, source_key)) {
        used_.insert(own_key);
        return own_filename;
      }
    }
  }

  // Continue with the next number for this filename, instead of trying all the numbers again for each song with the same filename.

  int number = next_number_.value(key, 2);
  QString unique_filename;
  QString unique_key;
  do {
    unique_filename = path_without_extension + u'(' + QString::number(number) + u')' + suffix;
    unique_key = Key(unique_filename);
    ++number;
  } while (!IsAvailable(unique_filename, unique_key, source_filename, source_key));
  next_number_[key] = number;

  used_.insert(unique_key);

  return unique_filename;

}

QString Organize::AlbumCoverTempDirectory() {

  if (!albumcover_temp_dir_) {
    albumcover_temp_dir_.reset(new QTemporaryDir());
    // A directory which could not be created is not kept, so it's created again for the next song, for example when there is free space again.
    if (!albumcover_temp_dir_->isValid()) {
      albumcover_temp_dir_.reset();
      return QString();
    }
  }

  return albumcover_temp_dir_->path();

}

bool Organize::ScaleAlbumCover(QImage &image) const {

  const int max_size = albumcover_options_.max_size;
  if (max_size <= 0 || image.isNull() || (image.width() <= max_size && image.height() <= max_size)) {
    return false;
  }

  image = image.scaled(max_size, max_size, Qt::KeepAspectRatio, Qt::SmoothTransformation);

  return true;

}

// Sets scaled_data to the cover data scaled to the maximum size as JPEG data, or to the data as it is when it doesn't need to be scaled.
// Returns false when the scaled cover could not be encoded, empty data would remove the embedded cover.
// With a maximum size, it also returns false when the cover can't be loaded as an image, since it's not known whether it's larger than the maximum size, for example an image which is too large to load.
bool Organize::ScaledAlbumCoverData(const QByteArray &data, QByteArray &scaled_data) const {

  if (data.isEmpty() || albumcover_options_.max_size <= 0) {
    scaled_data = data;
    return true;
  }

  QImage image;
  if (!image.loadFromData(data)) return false;

  if (!ScaleAlbumCover(image)) {
    scaled_data = data;
    return true;
  }

  scaled_data = ImageUtils::SaveImageToJpegData(image);

  return !scaled_data.isEmpty();

}

// Sets jpeg_data to the cover data as JPEG data scaled to the maximum size, JPEG data which doesn't need to be scaled is kept as it is.
// jpeg_data is empty when the cover can't be loaded, returns false when the cover could not be encoded.
bool Organize::AlbumCoverJpegData(const QByteArray &data, QByteArray &jpeg_data) const {

  QImage image;
  if (!image.loadFromData(data)) {
    jpeg_data.clear();
    return true;
  }

  if (!ScaleAlbumCover(image) && QMimeDatabase().mimeTypeForData(data).name() == "image/jpeg"_L1) {
    jpeg_data = data;
    return true;
  }

  jpeg_data = ImageUtils::SaveImageToJpegData(image);

  return !jpeg_data.isEmpty();

}

// Sets filename to the album cover file to copy to the destination, the cover file itself without a maximum size, otherwise a copy in the temporary directory, which is scaled when the cover is larger than the maximum size.
// A cover which doesn't need to be scaled is copied with the contents which were checked, in its own format, since the cover file can be replaced by a larger cover before it's copied to the destination.
// With a maximum size, filename is empty when the cover file can't be loaded as an image.
// Without a cover file, the embedded cover data is written as a JPEG file to the temporary directory, filename is empty when the embedded cover can't be loaded as an image.
// Returns false when the scaled cover or the embedded cover could not be written, then the cover would be copied without the changes the destination wants.
// cover_hash is set to the SHA-1 hash of the contents of the cover file which the copy is made from, so it can be found whether the cover file was replaced afterwards.
// With snapshot, a copy is also made without a maximum size, for a cover which replaces the embedded cover of the song, so the cover which is copied is the one which was checked, the cover file can be replaced by another image before it's copied.
bool Organize::AlbumCoverFile(const QString &cover_filename, const QByteArray &embedded_cover_data, QString &filename, QString &error_text, QByteArray *cover_hash, const bool snapshot) {

  // Without a maximum size, the cover file is copied as it is.
  if (!cover_filename.isEmpty() && albumcover_options_.max_size <= 0 && !snapshot) {
    filename = cover_filename;
    return true;
  }

  // The cover file is read once, and cached with the hash of the contents which were scaled, so a cover file which is replaced while organizing is scaled again, and the cached copy is never the copy of another cover.
  // Otherwise moving the last song of the album would remove the new cover file, since the cached copy of the old cover is at the destination.
  QByteArray cover_data;
  if (!cover_filename.isEmpty()) {
    QFile cover_file(cover_filename);
    if (cover_file.open(QIODevice::ReadOnly)) {
      cover_data = cover_file.readAll();
      if (cover_file.error() != QFileDevice::NoError) cover_data.clear();
    }
  }
  const QByteArray cover_data_hash = QCryptographicHash::hash(cover_filename.isEmpty() ? embedded_cover_data : cover_data, QCryptographicHash::Sha1);
  if (cover_hash && !cover_filename.isEmpty() && !cover_data.isEmpty()) *cover_hash = cover_data_hash;
  const QString key = cover_filename.isEmpty() ? QString::fromLatin1(cover_data_hash.toHex()) : cover_filename + u'|' + QString::fromLatin1(cover_data_hash.toHex());
  if (albumcover_files_.contains(key)) {
    filename = albumcover_files_.value(key);
    return true;
  }

  QByteArray data = embedded_cover_data;
  // The extension of the temporary file, a scaled cover and an embedded cover are written as JPEG files.
  QString suffix = u"jpg"_s;
  if (!cover_filename.isEmpty()) {
    QImage image;
    if (cover_data.isEmpty() || !image.loadFromData(cover_data)) {
      // The cover can't be scaled when it can't be loaded, so it's not copied, it could be larger than the maximum size.
      qLog(Error) << "Could not load album cover" << cover_filename << "for scaling it";
      filename.clear();
      return true;
    }
    if (ScaleAlbumCover(image)) {
      data = ImageUtils::SaveImageToJpegData(image);
      if (data.isEmpty()) {
        error_text = tr("Could not scale the album cover %1").arg(QDir::toNativeSeparators(cover_filename));
        return false;
      }
    }
    else {
      // The contents which were checked are copied, with the extension of the cover file, so the cover keeps its filename at the destination.
      data = cover_data;
      suffix = QFileInfo(cover_filename).suffix();
    }
  }
  else {
    // The file is copied as cover.jpg, so it must be a JPEG image, also when the embedded cover is another format.
    if (!AlbumCoverJpegData(embedded_cover_data, data)) {
      error_text = tr("Could not convert the embedded album cover to JPEG");
      return false;
    }
    if (data.isEmpty()) {
      qLog(Error) << "Could not load the embedded album cover as an image";
      filename.clear();
      return true;
    }
  }

  const QString temp_directory = AlbumCoverTempDirectory();
  if (temp_directory.isEmpty()) {
    error_text = tr("Could not create a temporary directory for the album cover %1").arg(QDir::toNativeSeparators(cover_filename));
    return false;
  }

  // The files are numbered by how many were written, not by how many there are, since the oldest are removed.
  const QString temp_filename = temp_directory + u"/cover-"_s + QString::number(albumcover_temp_count_++) + (suffix.isEmpty() ? QString() : u'.' + suffix);
  QFile file(temp_filename);
  if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.flush()) {
    error_text = tr("Could not write album cover %1: %2").arg(QDir::toNativeSeparators(temp_filename), file.errorString());
    file.close();
    QFile::remove(temp_filename);
    return false;
  }
  file.close();

  albumcover_files_.insert(key, temp_filename);
  albumcover_temp_keys_ << key;
  albumcover_temp_size_ += data.size();
  filename = temp_filename;

  // The oldest album cover files are removed when the files use too much space, they're written again when another song needs them, the songs of an album are usually organized together.
  // The file written now is kept, it's the cover of the song which is organized.
  // Storage which uses the cover files without a directory, like iPods, can use them until copying is finished, so they're all kept.
  const bool storage_keeps_cover_files = destination_->UsesAlbumCoverFiles() && destination_->LocalPath().isEmpty();
  // A file which can't be removed still uses the space, so it's kept in the list with its size, it can still be used for another song, and removing it is tried again when the next file is written.
  // The files are gone through once, so a file which can't be removed isn't tried again and again.
  for (qsizetype i = 0; !storage_keeps_cover_files && albumcover_temp_size_ > kAlbumCoverTempMaxSize && i < albumcover_temp_keys_.count() - 1;) {
    const QString oldest_key = albumcover_temp_keys_.value(i);
    const QString oldest_filename = albumcover_files_.value(oldest_key);
    const qint64 oldest_size = QFileInfo(oldest_filename).size();
    if (!QFile::remove(oldest_filename) && QFileInfo::exists(oldest_filename)) {
      qLog(Warning) << "Could not remove temporary album cover" << oldest_filename;
      ++i;
      continue;
    }
    albumcover_files_.remove(oldest_key);
    albumcover_temp_keys_.removeAt(i);
    albumcover_temp_size_ -= oldest_size;
  }

  return true;

}

// Returns true when the destination of the job is the original song, also through another path, like a link to it, or a path which only differs in case on a case-insensitive filesystem.
// When it can't be found whether it's the original, it's treated as the original, so the original is not replaced, the storage reports the error.
bool Organize::DestinationIsOriginal(const MusicStorage::CopyJob &job) const {

  const QString local_path = destination_->LocalPath();
  if (local_path.isEmpty()) return false;

  const QFileInfo original(job.original());
  const QFileInfo destination(local_path + u'/' + job.destination_);

  if (QDir::cleanPath(original.absoluteFilePath()) == QDir::cleanPath(destination.absoluteFilePath())) return true;
  if (!original.exists() || !destination.exists()) return false;
  if (original == destination) return true;

  return Utilities::CompareFiles(original.absoluteFilePath(), destination.absoluteFilePath()) != Utilities::FileIdentity::Different;

}

// Returns true when the destination already has another album cover than the cover of the job, which is not replaced, so it would be used instead.
// It can be the cover of another album in the same directory, or a cover larger than the maximum size, only a cover with the same contents is the cover of the job, like one copied with another song of the album.
QString Organize::AlbumCoverDestination(const MusicStorage::CopyJob &job) const {

  return QDir::cleanPath(destination_->LocalPath() + u'/' + job.cover_dest_);

}

// Adds the cover to the covers which songs organized in this run use.
void Organize::ReserveAlbumCoverDestination(const QString &cover_filename) {

  if (albumcover_destinations_.contains(cover_filename)) return;

  albumcover_destinations_.insert(cover_filename);
  albumcover_destinations_by_directory_.insert(Utilities::DirectoryKey(QFileInfo(cover_filename).absolutePath()), cover_filename);

  // A cover which is a link is also used through the file it links to, which can be in another directory, so that file is not replaced with another cover either.
  const QString canonical_filename = QFileInfo(cover_filename).canonicalFilePath();
  if (!canonical_filename.isEmpty() && canonical_filename != cover_filename && !albumcover_destinations_.contains(canonical_filename)) {
    albumcover_destinations_.insert(canonical_filename);
    albumcover_destinations_by_directory_.insert(Utilities::DirectoryKey(QFileInfo(canonical_filename).absolutePath()), canonical_filename);
  }

}

// Returns true when a song organized before in this run uses the cover, also when it was organized with another path to the same file, like through a link.
bool Organize::AlbumCoverDestinationIsUsed(const QString &cover_filename) const {

  if (albumcover_destinations_.contains(cover_filename)) return true;

  // Another path to the same file is in the same directory, so the cover is only compared with the covers in its directory, not with all covers, which is slow when many albums are organized.
  // The covers in directories without a key can be in the directory too, and without a key for the directory, the cover is compared with all covers.
  const QByteArray directory_key = Utilities::DirectoryKey(QFileInfo(cover_filename).absolutePath());
  const QStringList albumcover_destinations = directory_key.isEmpty() ? albumcover_destinations_.values() : albumcover_destinations_by_directory_.values(directory_key) + albumcover_destinations_by_directory_.values(QByteArray());
  for (const QString &albumcover_destination : albumcover_destinations) {
    if (Utilities::CompareFiles(albumcover_destination, cover_filename) != Utilities::FileIdentity::Different) return true;
  }

  return false;

}

bool Organize::ExistingAlbumCoverIsOther(const MusicStorage::CopyJob &job) const {

  if (job.cover_source_.isEmpty() || job.cover_dest_.isEmpty()) return false;

  const QString local_path = destination_->LocalPath();
  if (local_path.isEmpty()) return false;

  const QString existing_cover_filename = AlbumCoverDestination(job);
  if (!QFileInfo::exists(existing_cover_filename)) return false;

  // A cover with the same contents is the cover of the job, it's compared first, since finding whether the cover is used by a song organized before is slower.
  if (Utilities::FilesHaveSameContents(job.cover_source_, existing_cover_filename)) return false;

  // When overwriting, the existing cover is replaced, unless it's the original cover, which the storage doesn't replace with a scaled copy of it, or it's used by a song organized before in this run.
  // The original cover is found like the storage finds it, which also takes a link to the existing cover as the same file.
  const bool existing_cover_is_original = !job.cover_original().isEmpty() && (QFileInfo(existing_cover_filename) == QFileInfo(job.cover_original()) || Utilities::CompareFiles(existing_cover_filename, job.cover_original()) != Utilities::FileIdentity::Different);
  if (job.overwrite_ && !existing_cover_is_original && !AlbumCoverDestinationIsUsed(existing_cover_filename)) return false;

  return true;

}

// Changes the album cover of the job for the album cover options of the destination.
// The embedded cover is changed in a temporary copy of the file, or in the transcoded file, the original file is not changed.
// Returns false when the album cover could not be changed.
bool Organize::PrepareAlbumCover(Task &task, Song &song, MusicStorage::CopyJob &job, QString &error_text) {

  const bool copy_albumcover = albumcover_ && albumcover_options_.copy;
  job.albumcover_ = copy_albumcover;

  // The cover source can be replaced with a scaled copy, the original cover is removed when moving the last song of the album.
  job.cover_original_ = job.cover_source_;

  // When the song is copied to itself, the storage leaves it as it is, so the album cover isn't changed either.
  // Otherwise the changed temporary copy would replace the song, and when moving, the song would be removed as the original.
  // A transcoded song replaces the original, its album cover is changed in the transcoded file.
  if (task.transcoded_filename_.isEmpty() && DestinationIsOriginal(job)) {
    // The storage still copies the cover file when the destination is the song through another path, like a link, so another cover at the destination is not replaced, it can be the cover of a song organized before.
    if (!job.cover_source_.isEmpty() && !job.cover_dest_.isEmpty() && ExistingAlbumCoverIsOther(job)) {
      job.cover_dest_.clear();
    }
    return true;
  }

  const QString original_filename = task.song_info_.song_.url().toLocalFile();
  const bool has_embedded_cover = task.song_info_.song_.art_embedded();
  // Cover files can only be copied to storage with a directory, on other devices like MTP devices the cover is embedded instead, so songs with only a cover file have a cover.
  // Devices which use the cover file without a directory, like iPods which save it in their artwork database, get the cover as it is, so the song doesn't need to be changed.
  const bool cover_files_supported = !destination_->LocalPath().isEmpty();
  const MusicStorage::AlbumCoverType type = albumcover_options_.type == MusicStorage::AlbumCoverType::AlbumDirectory && !cover_files_supported ? (destination_->UsesAlbumCoverFiles() ? MusicStorage::AlbumCoverType::PreserveAsIs : MusicStorage::AlbumCoverType::Embedded) : albumcover_options_.type;

  if (!job.cover_image_.isNull()) {
    if (copy_albumcover) {
      ScaleAlbumCover(job.cover_image_);
    }
    else {
      job.cover_image_ = QImage();
    }
  }

  // The embedded cover is only loaded when it's needed.
  QByteArray embedded_cover_data;
  bool embedded_cover_loaded = false;
  // The file could not be read, which is not the same as a file without an embedded cover, the song can have one although it was not loaded.
  bool embedded_cover_read_failed = false;
  const auto load_embedded_cover = [this, &embedded_cover_data, &embedded_cover_loaded, &embedded_cover_read_failed, has_embedded_cover, &original_filename]() {
    if (!embedded_cover_loaded && has_embedded_cover && tagger_client_) {
      embedded_cover_loaded = true;
      const TaggerResult result = tagger_client_->LoadCoverDataBlocking(original_filename, embedded_cover_data);
      if (!result.success()) {
        qLog(Error) << "Could not load the embedded album cover from" << original_filename << result.error_string();
        embedded_cover_read_failed = result.error_code == TaggerResult::ErrorCode::FileOpenError || result.error_code == TaggerResult::ErrorCode::FileDoesNotExist;
      }
    }
    return embedded_cover_data;
  };

  // The new embedded cover, empty to remove it, nothing to keep the embedded cover as it is.
  std::optional<QByteArray> embedded_cover;
  // The cover file is embedded, so it's not copied as a file.
  bool cover_file_embedded = false;
  // The cover file is embedded because the destination has another cover with its filename, which is not replaced, so it can't be copied as a file instead.
  bool cover_dest_is_other_cover = false;

  // The embedded cover which is kept is scaled to the maximum size.
  // It's saved again in a transcoded file, since it isn't always kept when transcoding.
  // It's left as it is when it could not be loaded, since empty data would remove it.
  const auto keep_embedded_cover = [this, &task, &embedded_cover, &error_text, &load_embedded_cover, &embedded_cover_read_failed, has_embedded_cover, &original_filename]() {
    if (!has_embedded_cover || (albumcover_options_.max_size <= 0 && task.transcoded_filename_.isEmpty())) return true;
    const QByteArray data = load_embedded_cover();
    // With a maximum size, a cover which could not be read from the file is not taken as a cover which is not larger, the song would be copied with the cover as it is.
    if (embedded_cover_read_failed && albumcover_options_.max_size > 0) {
      error_text = tr("Could not read the embedded album cover of %1").arg(QDir::toNativeSeparators(original_filename));
      return false;
    }
    QByteArray scaled_data;
    if (!ScaledAlbumCoverData(data, scaled_data)) {
      error_text = tr("Could not scale the embedded album cover of %1").arg(QDir::toNativeSeparators(original_filename));
      return false;
    }
    if (!data.isEmpty() && (scaled_data != data || !task.transcoded_filename_.isEmpty())) {
      embedded_cover = scaled_data;
    }
    return true;
  };

  // A cover file which can't be loaded isn't copied with a maximum size, since it's not known whether it's larger than the maximum size, for example an image which is too large to load.
  // When it's the only cover of the song, the song would be copied without a cover, so it's reported instead, like an embedded cover which can't be loaded.
  const auto cover_file_loaded = [this, &error_text, has_embedded_cover](const QString &cover_source, const QString &cover_filename) {
    if (!cover_filename.isEmpty() || has_embedded_cover || albumcover_options_.max_size <= 0) return true;
    error_text = tr("Could not load the album cover %1 for scaling it").arg(QDir::toNativeSeparators(cover_source));
    return false;
  };

  // Embeds the cover file instead of copying it, when the destination has another cover, so a song without an embedded cover keeps its own cover.
  const auto embed_cover_file = [this, &job, &embedded_cover, &cover_file_embedded, &cover_dest_is_other_cover, &error_text]() {
    QFile cover_file(job.cover_source_);
    if (cover_file.open(QIODevice::ReadOnly)) {
      const QByteArray data = cover_file.readAll();
      if (!data.isEmpty() && !QImage::fromData(data).isNull()) {
        embedded_cover = data;
        cover_file_embedded = true;
        cover_dest_is_other_cover = true;
        return true;
      }
    }
    error_text = tr("Album cover %1 exists, but it's another cover, and not allowed to overwrite.").arg(QDir::toNativeSeparators(AlbumCoverDestination(job)));
    return false;
  };

  if (!copy_albumcover) {
    // When the destination doesn't want album covers, the embedded covers are removed.
    if (!albumcover_options_.copy && has_embedded_cover) {
      embedded_cover = QByteArray();
    }
  }
  else {
    switch (type) {
      case MusicStorage::AlbumCoverType::PreserveAsIs:{
        if (!job.cover_source_.isEmpty() && !job.cover_dest_.isEmpty()) {
          QString cover_filename;
          if (!AlbumCoverFile(job.cover_source_, QByteArray(), cover_filename, error_text, &job.cover_original_hash_)) return false;
          if (!cover_file_loaded(job.cover_source_, cover_filename)) return false;
          if (cover_filename.isEmpty()) {
            job.cover_dest_.clear();
          }
          else {
            job.cover_dest_ = AlbumCoverDestinationForFile(job.cover_dest_, cover_filename);
          }
          job.cover_source_ = cover_filename;
          if (!destination_->UsesAlbumCoverFiles() && !has_embedded_cover && !job.cover_source_.isEmpty()) {
            // Storage which doesn't use cover files, like MTP devices, only gets the song file, so a cover file which is the only cover of the song is embedded, otherwise the song would have no cover.
            // When it can't be read, or it's not an image, the song is copied as it is.
            QFile cover_file(job.cover_source_);
            const QByteArray data = cover_file.open(QIODevice::ReadOnly) ? cover_file.readAll() : QByteArray();
            if (!data.isEmpty() && !QImage::fromData(data).isNull()) {
              embedded_cover = data;
              cover_file_embedded = true;
            }
            else {
              qLog(Error) << "Could not load album cover" << job.cover_source_ << "for embedding it";
            }
          }
          // Another cover at the destination, which is not replaced, would be used instead, also a cover with the filename of a scaled cover, which is a JPEG file.
          // The song keeps its embedded cover, or the cover file is embedded when it has none.
          // The cover file is only embedded for devices, songs organized in the collection are not changed, they are copied without the cover file, like when the cover exists.
          else if (ExistingAlbumCoverIsOther(job)) {
            if (has_embedded_cover || destination_->source() != Song::Source::Device) {
              job.cover_dest_.clear();
            }
            else if (!embed_cover_file()) {
              return false;
            }
          }
          // A cover file changed for the maximum size, which is the only cover of the song, must be copied with the song on devices with a directory.
          // Otherwise the song would be copied without a cover when the cover can't be copied, for example when a scaled cover, which is a JPEG file, has the filename of a directory at the destination.
          // Without a maximum size, the cover file is not required, since it's not known whether it's an image.
          if (albumcover_options_.max_size > 0 && !has_embedded_cover && !embedded_cover.has_value() && !job.cover_source_.isEmpty() && !job.cover_dest_.isEmpty() && destination_->source() == Song::Source::Device && cover_files_supported) {
            job.cover_required_ = true;
          }
        }
        if (!embedded_cover.has_value() && !keep_embedded_cover()) return false;
        break;
      }
      case MusicStorage::AlbumCoverType::Embedded:{
        // The album cover is embedded in the file instead of copied as a file, it's the cover file of the album when there is one.
        if (!job.cover_source_.isEmpty()) {
          QString cover_filename;
          if (!AlbumCoverFile(job.cover_source_, QByteArray(), cover_filename, error_text, &job.cover_original_hash_)) return false;
          if (!cover_file_loaded(job.cover_source_, cover_filename)) return false;
          job.cover_source_ = cover_filename;
          if (job.cover_source_.isEmpty()) {
            job.cover_dest_.clear();
          }
          else if (!job.cover_dest_.isEmpty()) {
            // The cover file is copied as a file when it can't be embedded, then a scaled cover, which is a JPEG file, has the extension of one.
            job.cover_dest_ = AlbumCoverDestinationForFile(job.cover_dest_, cover_filename);
          }
          // When the cover file can't be read, or it's not an image, the embedded cover is kept, since the tag reader would not save it.
          // It's not copied as a file either, it would replace the cover at the destination, which can be the cover of a song organized before.
          QFile cover_file(job.cover_source_);
          if (job.cover_source_.isEmpty()) {
            // The cover file can't be loaded for scaling it, it's not copied.
          }
          else if (cover_file.open(QIODevice::ReadOnly)) {
            const QByteArray data = cover_file.readAll();
            if (data.isEmpty()) {
              qLog(Error) << "Could not read album cover" << job.cover_source_ << cover_file.errorString();
            }
            else if (QImage::fromData(data).isNull()) {
              qLog(Error) << "Album cover" << job.cover_source_ << "is not an image";
            }
            else {
              embedded_cover = data;
              cover_file_embedded = true;
            }
          }
          else {
            qLog(Error) << "Could not open album cover" << job.cover_source_ << cover_file.errorString();
          }
        }
        // Without a cover file which could be read, the embedded cover is kept.
        if (!cover_file_embedded) job.cover_dest_.clear();
        if (!embedded_cover.has_value() && !keep_embedded_cover()) return false;
        break;
      }
      case MusicStorage::AlbumCoverType::AlbumDirectory:{
        // The album cover is copied as a file to the album directory, the embedded cover is removed.
        if (job.cover_source_.isEmpty() && has_embedded_cover) {
          const QByteArray data = load_embedded_cover();
          if (!data.isEmpty()) {
            if (!AlbumCoverFile(QString(), data, job.cover_source_, error_text)) return false;
            if (!job.cover_source_.isEmpty()) {
              job.cover_dest_ = QFileInfo(job.destination_).path() + u"/cover.jpg"_s;
            }
          }
        }
        else if (!job.cover_source_.isEmpty() && !job.cover_dest_.isEmpty()) {
          QString cover_filename;
          if (!AlbumCoverFile(job.cover_source_, QByteArray(), cover_filename, error_text, &job.cover_original_hash_, true)) return false;
          if (!cover_file_loaded(job.cover_source_, cover_filename)) return false;
          if (cover_filename.isEmpty()) {
            job.cover_dest_.clear();
          }
          else {
            job.cover_dest_ = AlbumCoverDestinationForFile(job.cover_dest_, cover_filename);
          }
          job.cover_source_ = cover_filename;
        }
        // The embedded cover is kept when it could not be written to a file, or when the cover file is not an image, so the song doesn't lose its cover.
        // It's also kept when another cover exists at the destination, which is not overwritten, like the cover of another album in the same directory, or a cover larger than the maximum size, since that cover would be used instead.
        // Otherwise the cover file must be copied with the song, or the song has no cover.
        // The image is decoded, since a damaged image can have a valid header.
        // A cover file which is the only cover of the song is also required, so the song isn't copied without a cover, when the cover can't be copied.
        const bool cover_file_usable = !job.cover_source_.isEmpty() && !job.cover_dest_.isEmpty() && !QImageReader(job.cover_source_).read().isNull();
        const bool existing_cover_is_other = cover_file_usable && ExistingAlbumCoverIsOther(job);
        if (cover_file_usable && !existing_cover_is_other) {
          if (has_embedded_cover) embedded_cover = QByteArray();
          job.cover_required_ = true;
        }
        else if (existing_cover_is_other && !has_embedded_cover) {
          // The song has no embedded cover to keep instead of the other cover, so the cover file is embedded, the song keeps its own cover.
          if (!embed_cover_file()) return false;
        }
        else {
          // The other cover is not replaced, also when overwriting, since it's the original cover, or the cover of a song organized before.
          // A cover file which is not an image is not copied either, it would replace the cover at the destination, which can be the cover of a song organized before.
          job.cover_dest_.clear();
          if (!keep_embedded_cover()) return false;
        }
        break;
      }
    }
  }

  if (!embedded_cover.has_value()) return true;

  if (!tagger_client_) {
    error_text = tr("Could not change the album cover of %1 without a tag reader.").arg(QDir::toNativeSeparators(original_filename));
    return false;
  }

  // The transcoded file is a temporary file, it's changed itself, otherwise the file is copied to the temporary directory first.
  QString filename = task.transcoded_filename_;
  // The permissions of the original file, which the temporary copy gets back when its album cover is changed, since the storage copies the song with its permissions.
  std::optional<QFileDevice::Permissions> original_permissions;
  if (filename.isEmpty()) {
    const QString temp_directory = AlbumCoverTempDirectory();
    if (temp_directory.isEmpty()) {
      error_text = tr("Could not create a temporary directory for changing the album cover of %1").arg(QDir::toNativeSeparators(original_filename));
      return false;
    }
    // The file keeps its extension, the tag reader uses it to find the type of the file.
    filename = temp_directory + u"/song-"_s + QString::number(tasks_complete_) + u'.' + QFileInfo(original_filename).suffix();
    Utilities::RemoveFileAlsoReadOnly(filename);
    if (!QFile::copy(job.source_, filename)) {
      error_text = tr("Could not copy %1 for changing the album cover").arg(QDir::toNativeSeparators(original_filename));
      return false;
    }
    // The original can be read-only, so the copy is made writable for changing the album cover.
    // The permissions are from the original, QFile::copy() sets the permissions for the current user as the permissions of the owner, so a copy made as root is writable.
    original_permissions = Utilities::FilePermissions(job.source_);
    if (original_permissions.has_value()) {
      QFile::setPermissions(filename, original_permissions.value() | QFileDevice::WriteOwner);
    }
    task.albumcover_filename_ = filename;
  }

  const TaggerResult result = tagger_client_->SaveCoverBlocking(filename, SaveTagCoverData(embedded_cover.value()));
  // When the format doesn't support saving album covers, the song is copied as it is, the album cover options don't prevent copying it.
  if (result.error_code == TaggerResult::ErrorCode::Unsupported) {
    qLog(Warning) << "Could not change the album cover of" << original_filename << "since saving album covers is not supported for the format";
    // The song keeps the embedded cover it has, which can't be scaled, so with a maximum size the song is only copied when that cover is not larger, otherwise the device would get a cover larger than the maximum size.
    // The maximum size is not used when album covers are not copied, then the embedded cover could not be removed, and the song is copied with it.
    if (copy_albumcover && has_embedded_cover && albumcover_options_.max_size > 0) {
      const QByteArray data = load_embedded_cover();
      QByteArray scaled_data;
      if (!ScaledAlbumCoverData(data, scaled_data) || scaled_data != data) {
        error_text = tr("Could not scale the embedded album cover of %1, saving album covers is not supported for the format.").arg(QDir::toNativeSeparators(original_filename));
        return false;
      }
    }
    // A cover file which could not be embedded, and is the only cover of the song, can't be copied as a file to storage which only gets the song file, like MTP devices, the song is copied without a cover.
    if (cover_file_embedded && !has_embedded_cover && !destination_->UsesAlbumCoverFiles()) {
      qLog(Warning) << "Song" << original_filename << "is copied without an album cover, the device can't use album cover files";
    }
    // The cover file which could not be embedded is copied as a file instead, unless the destination has another cover with its filename, which is not replaced.
    // That can also be the cover of a song organized before in this run, which was copied as a file for the same reason.
    if (cover_dest_is_other_cover || ExistingAlbumCoverIsOther(job)) {
      qLog(Warning) << "Album cover" << job.cover_source_ << "is not copied, the destination has another album cover with its filename";
      job.cover_dest_.clear();
    }
    // A song which still has its embedded cover can be copied without the cover file.
    // A cover file which could not be embedded, and is the only cover of the song, must be copied with the song on devices with a directory, otherwise the song would be copied without a cover when the cover file can't be copied.
    job.cover_required_ = cover_file_embedded && !has_embedded_cover && !job.cover_source_.isEmpty() && !job.cover_dest_.isEmpty() && destination_->source() == Song::Source::Device && cover_files_supported;
    return true;
  }
  if (!result.success()) {
    error_text = tr("Could not change the album cover of %1: %2").arg(QDir::toNativeSeparators(original_filename), result.error_string());
    return false;
  }

  if (original_permissions.has_value() && Utilities::FilePermissions(filename) != original_permissions.value()) {
    QFile::setPermissions(filename, original_permissions.value());
  }

  job.source_ = filename;
  song.set_art_embedded(!embedded_cover->isEmpty());
  song.set_filesize(QFileInfo(filename).size());

  // The cover is embedded instead of copied as a file, the cover file is only dropped when it was embedded, otherwise it's copied as a file.
  if (cover_file_embedded) {
    // The hash of the original cover file, so it's only removed with the last song when it wasn't replaced since it was embedded.
    // When a copy of the cover file was embedded, like a scaled copy, it's the hash of the contents the copy was made from, the cover file can already be replaced now.
    if (job.cover_source_ == job.cover_original()) {
      job.cover_embedded_hash_ = QCryptographicHash::hash(embedded_cover.value(), QCryptographicHash::Sha1);
    }
    else {
      job.cover_embedded_hash_ = job.cover_original_hash_.isEmpty() ? Utilities::FileSha1(job.cover_original()) : job.cover_original_hash_;
    }
    job.cover_dest_.clear();
    job.cover_embedded_ = true;
  }

  return true;

}

Song::FileType Organize::CheckTranscode(const Song::FileType original_type) const {

  if (original_type == Song::FileType::Stream) return Song::FileType::Unknown;

  switch (transcode_mode_) {
    case MusicStorage::TranscodeMode::Transcode_Never:
      return Song::FileType::Unknown;

    case MusicStorage::TranscodeMode::Transcode_Always:
      if (original_type == transcode_format_) return Song::FileType::Unknown;
      return transcode_format_;

    case MusicStorage::TranscodeMode::Transcode_Unsupported:
      if (supported_filetypes_.isEmpty() || supported_filetypes_.contains(original_type)) return Song::FileType::Unknown;

      if (transcode_format_ != Song::FileType::Unknown) return transcode_format_;

      // The user hasn't visited the device properties page yet to set a preferred format for the device, so we have to pick the best available one.
      return Transcoder::PickBestFormat(supported_filetypes_);
  }
  return Song::FileType::Unknown;

}

void Organize::SetSongProgress(const float progress, const bool transcoded) {

  const int max = transcoded ? 50 : 100;
  current_copy_progress_ = (transcoded ? 50 : 0) + std::clamp(static_cast<int>(progress * static_cast<float>(max)), 0, max - 1);
  UpdateProgress();

}

void Organize::UpdateProgress() {

  const quint64 total = task_count_ * 100;

  // Update transcoding progress
  QMap<QString, float> transcode_progress = transcoder_->GetProgress();
  const QStringList filenames = transcode_progress.keys();
  for (const QString &filename : filenames) {
    if (!tasks_transcoding_.contains(filename)) continue;
    tasks_transcoding_[filename].transcode_progress_ = transcode_progress[filename];
  }

  // Count the progress of all tasks that are in the queue.
  // Files that need transcoding total 50 for the transcode and 50 for the copy, files that only need to be copied total 100.
  int progress = tasks_complete_ * 100;

  for (const Task &task : std::as_const(tasks_pending_)) {
    progress += std::clamp(static_cast<int>(task.transcode_progress_ * 50), 0, 50);
  }

  const QList<Task> tasks_transcoding = tasks_transcoding_.values();
  for (const Task &task : tasks_transcoding) {
    progress += std::clamp(static_cast<int>(task.transcode_progress_ * 50), 0, 50);
  }

  // Add the progress of the track that's currently copying
  progress += current_copy_progress_;

  task_manager_->SetTaskProgress(task_id_, static_cast<quint64>(progress), total);

}

void Organize::FileTranscoded(const QString &input, const QString &output, const bool success) {

  Q_UNUSED(output);

  qLog(Info) << "File finished" << input << success;
  transcode_progress_timer_.stop();

  Task task = tasks_transcoding_.take(input);
  if (!success) {
    files_with_errors_ << input;
  }
  else {
    tasks_pending_ << task;
  }

  if (!process_files_timer_->isActive()) {
    process_files_timer_->start();
  }

}

void Organize::timerEvent(QTimerEvent *e) {

  QObject::timerEvent(e);

  if (e->timerId() == transcode_progress_timer_.timerId()) {
    UpdateProgress();
  }

}

void Organize::LogLine(const QString &message) {

  QString date(QDateTime::currentDateTime().toString(Qt::TextDate));
  log_.append(QStringLiteral("%1: %2").arg(date, message));

}
