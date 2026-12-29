/*
 * Strawberry Music Player
 * This code was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <utility>

#include <QAbstractListModel>
#include <QVariant>
#include <QStringList>
#include <QMimeData>
#include <QSettings>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/iconloader.h"
#include "core/simpletreemodel.h"
#include "core/settings.h"
#include "collection/collectionbackend.h"

#include "smartplaylistsitem.h"
#include "smartplaylistsmodel.h"
#include "smartplaylistsearch.h"
#include "playlistgenerator.h"
#include "playlistgeneratormimedata.h"
#include "playlistquerygenerator.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char kName[] = "name";
constexpr char kType[] = "type";
constexpr char kData[] = "data";
}  // namespace

const char *SmartPlaylistsModel::kSettingsGroup = "SerializedSmartPlaylists";
const int SmartPlaylistsModel::kSmartPlaylistsVersion = 1;

SmartPlaylistsModel::SmartPlaylistsModel(SharedPtr<CollectionBackend> collection_backend, QObject *parent)
    : SimpleTreeModel<SmartPlaylistsItem>(new SmartPlaylistsItem(this), parent),
      collection_backend_(collection_backend),
      icon_(IconLoader::Load(u"view-media-playlist"_s)) {}

SmartPlaylistsModel::~SmartPlaylistsModel() { delete root_; }

void SmartPlaylistsModel::Init() {

  default_smart_playlists_ =
    SmartPlaylistsModel::DefaultGenerators()
    << (SmartPlaylistsModel::GeneratorList()
          << PlaylistGeneratorPtr(
              new PlaylistQueryGenerator(
              QStringLiteral(QT_TRANSLATE_NOOP("SmartPlaylists", "Newest tracks")),
              SmartPlaylistSearch(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(),
              SmartPlaylistSearch::SortType::FieldDesc,
              SmartPlaylistSearchTerm::Field::DateCreated)
            )
          )
          << PlaylistGeneratorPtr(new PlaylistQueryGenerator(
              QStringLiteral(QT_TRANSLATE_NOOP("SmartPlaylists", "50 random tracks")),
              SmartPlaylistSearch(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::Random, SmartPlaylistSearchTerm::Field::Title, 50)
            )
          )
          << PlaylistGeneratorPtr(
              new PlaylistQueryGenerator(
              QStringLiteral(QT_TRANSLATE_NOOP("SmartPlaylists", "Ever played")),
              SmartPlaylistSearch(SmartPlaylistSearch::SearchType::And, SmartPlaylistSearch::TermList() << SmartPlaylistSearchTerm( SmartPlaylistSearchTerm::Field::PlayCount, SmartPlaylistSearchTerm::Operator::GreaterThan, 0), SmartPlaylistSearch::SortType::Random, SmartPlaylistSearchTerm::Field::Title)
            )
          )
          << PlaylistGeneratorPtr(
             new PlaylistQueryGenerator(
             QStringLiteral(QT_TRANSLATE_NOOP("SmartPlaylists", "Never played")),
             SmartPlaylistSearch(SmartPlaylistSearch::SearchType::And, SmartPlaylistSearch::TermList() << SmartPlaylistSearchTerm(SmartPlaylistSearchTerm::Field::PlayCount, SmartPlaylistSearchTerm::Operator::Equals, 0), SmartPlaylistSearch::SortType::Random, SmartPlaylistSearchTerm::Field::Title)
            )
          )
          << PlaylistGeneratorPtr(
             new PlaylistQueryGenerator(
             QStringLiteral(QT_TRANSLATE_NOOP("SmartPlaylists", "Last played")),
             SmartPlaylistSearch(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::FieldDesc, SmartPlaylistSearchTerm::Field::LastPlayed)
            )
          )
          << PlaylistGeneratorPtr(
             new PlaylistQueryGenerator(
             QStringLiteral(QT_TRANSLATE_NOOP("SmartPlaylists", "Most played")),
             SmartPlaylistSearch(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::FieldDesc, SmartPlaylistSearchTerm::Field::PlayCount)
            )
          )
          << PlaylistGeneratorPtr(
             new PlaylistQueryGenerator(
             QStringLiteral(QT_TRANSLATE_NOOP("SmartPlaylists", "Favourite tracks")),
             SmartPlaylistSearch(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::FieldDesc, SmartPlaylistSearchTerm::Field::Rating)
            )
          )
          << PlaylistGeneratorPtr(
             new PlaylistQueryGenerator(
             QStringLiteral(QT_TRANSLATE_NOOP("Library", "Least favourite tracks")),
                 SmartPlaylistSearch(SmartPlaylistSearch::SearchType::Or, SmartPlaylistSearch::TermList()
                 << SmartPlaylistSearchTerm(SmartPlaylistSearchTerm::Field::Rating, SmartPlaylistSearchTerm::Operator::LessThan, 0.5)
                 << SmartPlaylistSearchTerm(SmartPlaylistSearchTerm::Field::SkipCount, SmartPlaylistSearchTerm::Operator::GreaterThan, 4), SmartPlaylistSearch::SortType::FieldDesc, SmartPlaylistSearchTerm::Field::SkipCount)
             )
           )
         )
    << (SmartPlaylistsModel::GeneratorList() << PlaylistGeneratorPtr(new PlaylistQueryGenerator(QStringLiteral(QT_TRANSLATE_NOOP("SmartPlaylists", "All tracks")), SmartPlaylistSearch(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::FieldAsc, SmartPlaylistSearchTerm::Field::Artist, -1))))
    << (SmartPlaylistsModel::GeneratorList() << PlaylistGeneratorPtr(new PlaylistQueryGenerator(QStringLiteral(QT_TRANSLATE_NOOP("SmartPlaylists", "Dynamic random mix")), SmartPlaylistSearch(SmartPlaylistSearch::SearchType::All, SmartPlaylistSearch::TermList(), SmartPlaylistSearch::SortType::Random, SmartPlaylistSearchTerm::Field::Title), true)));

  Settings s;
  s.beginGroup(kSettingsGroup);
  int version = s.value(collection_backend_->songs_table() + u"_version"_s, 0).toInt();

  // How many defaults do we have to write?
  int unwritten_defaults = 0;
  for (int i = version; i < default_smart_playlists_.count(); ++i) {
    unwritten_defaults += static_cast<int>(default_smart_playlists_.value(i).count());
  }

  // Save the defaults if there are any unwritten ones
  if (unwritten_defaults > 0) {
    // How many items are stored already?
    int playlist_index = s.beginReadArray(collection_backend_->songs_table());
    s.endArray();

    // Append the new ones
    s.beginWriteArray(collection_backend_->songs_table(), playlist_index + unwritten_defaults);
    WriteDefaultsToSettings(&s, version, playlist_index);
    s.endArray();

    version = static_cast<int>(default_smart_playlists_.count());
    s.setValue(collection_backend_->songs_table() + u"_version"_s, version);
  }

  const int count = s.beginReadArray(collection_backend_->songs_table());
  for (int i = 0; i < count; ++i) {
    s.setArrayIndex(i);
    ItemFromSmartPlaylist(s, false);
  }
  s.endArray();
  s.endGroup();

}

void SmartPlaylistsModel::ItemFromSmartPlaylist(const Settings &s, const bool notify) {

  SmartPlaylistsItem *item = new SmartPlaylistsItem(SmartPlaylistsItem::Type::SmartPlaylist, notify ? nullptr : root_);
  item->display_text = tr(qUtf8Printable(s.value(kName).toString()));
  item->sort_text = item->display_text;
  item->smart_playlist_type = PlaylistGenerator::Type(s.value(kType).toInt());
  item->smart_playlist_data = s.value(kData).toByteArray();

  if (notify) item->InsertNotify(root_);

}

void SmartPlaylistsModel::AddGenerator(PlaylistGeneratorPtr gen) {

  Settings s;
  s.beginGroup(kSettingsGroup);

  // Count the existing items
  const int count = s.beginReadArray(collection_backend_->songs_table());
  s.endArray();

  // Add this one to the end
  s.beginWriteArray(collection_backend_->songs_table(), count + 1);
  SaveGenerator(&s, count, gen);

  // Add it to the model
  ItemFromSmartPlaylist(s, true);

  s.endArray();
  s.endGroup();

}

void SmartPlaylistsModel::UpdateGenerator(const QModelIndex &idx, PlaylistGeneratorPtr gen) {

  if (idx.parent() != ItemToIndex(root_)) return;
  SmartPlaylistsItem *item = IndexToItem(idx);
  if (!item) return;

  // Update the config
  Settings s;
  s.beginGroup(kSettingsGroup);

  // Count the existing items
  const int count = s.beginReadArray(collection_backend_->songs_table());
  s.endArray();

  s.beginWriteArray(collection_backend_->songs_table(), count);
  SaveGenerator(&s, idx.row(), gen);

  s.endArray();
  s.endGroup();

  // Update the text of the item
  item->display_text = gen->name();
  item->sort_text = item->display_text;
  item->smart_playlist_type = gen->type();
  item->smart_playlist_data = gen->Save();
  item->ChangedNotify();

}

void SmartPlaylistsModel::DeleteGenerator(const QModelIndex &idx) {

  if (idx.parent() != ItemToIndex(root_)) return;

  // Remove the item from the tree
  root_->DeleteNotify(idx.row());

  SaveGenerators();

}

// Moves the smart playlist in source_row before the smart playlist in destination_row, or to the end when destination_row is the number of smart playlists.
bool SmartPlaylistsModel::MoveGenerator(const int source_row, const int destination_row) {

  const int count = static_cast<int>(root_->children.count());
  if (source_row < 0 || source_row >= count || destination_row < 0 || destination_row > count) return false;

  // Moving the smart playlist before itself or before the one below it doesn't change the order.
  if (destination_row == source_row || destination_row == source_row + 1) return true;

  if (!beginMoveRows(QModelIndex(), source_row, source_row, QModelIndex(), destination_row)) return false;

  // The destination row is the row before the move, the smart playlists below the moved one are one row higher after it's taken out.
  root_->children.move(source_row, destination_row > source_row ? destination_row - 1 : destination_row);
  for (int i = 0; i < count; ++i) {
    root_->children[i]->row = i;
  }

  endMoveRows();

  SaveGenerators();

  return true;

}

// Writes all the smart playlists to the settings in the order of the model.
void SmartPlaylistsModel::SaveGenerators() {

  Settings s;
  s.beginGroup(kSettingsGroup);

  // Rewrite all the items to the settings
  s.beginWriteArray(collection_backend_->songs_table(), static_cast<int>(root_->children.count()));
  int i = 0;
  const QList<SmartPlaylistsItem*> children = root_->children;
  for (SmartPlaylistsItem *item : children) {
    s.setArrayIndex(i++);
    s.setValue(kName, item->display_text);
    s.setValue(kType, static_cast<int>(item->smart_playlist_type));
    s.setValue(kData, item->smart_playlist_data);
  }
  s.endArray();
  s.endGroup();

}

void SmartPlaylistsModel::SaveGenerator(Settings *s, const int i, PlaylistGeneratorPtr generator) {

  s->setArrayIndex(i);
  s->setValue(kName, generator->name());
  s->setValue(kType, static_cast<int>(generator->type()));
  s->setValue(kData, generator->Save());

}

PlaylistGeneratorPtr SmartPlaylistsModel::CreateGenerator(const QModelIndex &idx) const {

  PlaylistGeneratorPtr ret;

  const SmartPlaylistsItem *item = IndexToItem(idx);
  if (!item || item->type != SmartPlaylistsItem::Type::SmartPlaylist) return ret;

  ret = PlaylistGenerator::Create(item->smart_playlist_type);
  if (!ret) return ret;

  ret->set_name(item->display_text);
  ret->set_collection_backend(collection_backend_);
  ret->Load(item->smart_playlist_data);

  return ret;

}

void SmartPlaylistsModel::WriteDefaultsToSettings(Settings *s, const int start_version, const int start_index) {

  int playlist_index = start_index;
  for (int version = start_version; version < default_smart_playlists_.count(); ++version) {
    const GeneratorList generators = default_smart_playlists_.value(version);
    for (int i = 0; i < generators.count(); i++) {
      PlaylistGeneratorPtr gen = generators.at(i);
      SaveGenerator(s, playlist_index++, gen);
    }
  }

}

void SmartPlaylistsModel::RestoreDefaults() {

  root_->ClearNotify();

  Settings s;
  s.beginGroup(kSettingsGroup);

  int total_defaults = 0;
  for (const GeneratorList &generators : std::as_const(default_smart_playlists_)) {
    total_defaults += static_cast<int>(generators.count());
  }

  s.beginWriteArray(collection_backend_->songs_table(), total_defaults);
  WriteDefaultsToSettings(&s, 0, 0);
  s.endArray();

  s.setValue(collection_backend_->songs_table() + u"_version"_s, default_smart_playlists_.count());

  const int count = s.beginReadArray(collection_backend_->songs_table());
  for (int i = 0; i < count; ++i) {
    s.setArrayIndex(i);
    ItemFromSmartPlaylist(s, true);
  }
  s.endArray();
  s.endGroup();

}

QVariant SmartPlaylistsModel::data(const QModelIndex &idx, const int role) const {

  if (!idx.isValid()) return QVariant();
  const SmartPlaylistsItem *item = IndexToItem(idx);
  if (!item) return QVariant();

  switch (role) {
    case Qt::DecorationRole:
      return icon_;
    case Qt::DisplayRole:
    case Qt::ToolTipRole:
      return item->DisplayText();
    default:
      return QVariant();
  }

}

Qt::ItemFlags SmartPlaylistsModel::flags(const QModelIndex &idx) const {

  // Smart playlists are dropped between the smart playlists to change the order, not on them.
  if (!idx.isValid()) return Qt::ItemIsDropEnabled;

  return Qt::ItemIsSelectable | Qt::ItemIsEnabled | Qt::ItemIsDragEnabled;

}

QStringList SmartPlaylistsModel::mimeTypes() const {
  return QStringList() << QLatin1String(PlaylistGeneratorMimeData::kMimeType);
}

QMimeData *SmartPlaylistsModel::mimeData(const QModelIndexList &indexes) const {

  if (indexes.isEmpty()) return nullptr;

  PlaylistGeneratorPtr generator = CreateGenerator(indexes.first());
  if (!generator) return nullptr;

  PlaylistGeneratorMimeData *mimedata = new PlaylistGeneratorMimeData(generator);
  // The row is used to move the smart playlist when it's dropped in the list of smart playlists.
  mimedata->setData(QLatin1String(PlaylistGeneratorMimeData::kMimeType), QByteArray::number(indexes.first().row()));
  mimedata->name_for_new_playlist_ = data(indexes.first()).toString();
  return mimedata;

}

bool SmartPlaylistsModel::canDropMimeData(const QMimeData *data, const Qt::DropAction action, const int row, const int column, const QModelIndex &parent) const {

  Q_UNUSED(row)
  Q_UNUSED(column)
  Q_UNUSED(parent)

  // Only smart playlists dragged from this model are dropped, the row of a smart playlist from another instance is a different smart playlist.
  const PlaylistGeneratorMimeData *generator_mimedata = qobject_cast<const PlaylistGeneratorMimeData*>(data);
  return generator_mimedata && action == Qt::CopyAction && generator_mimedata->hasFormat(QLatin1String(PlaylistGeneratorMimeData::kMimeType));

}

bool SmartPlaylistsModel::dropMimeData(const QMimeData *data, const Qt::DropAction action, const int row, const int column, const QModelIndex &parent) {

  if (!canDropMimeData(data, action, row, column, parent)) return false;

  bool ok = false;
  const int source_row = data->data(QLatin1String(PlaylistGeneratorMimeData::kMimeType)).toInt(&ok);
  if (!ok) return false;

  // A smart playlist dropped below the last one, or on a smart playlist, has no row, then it's moved to the end, or before the smart playlist it's dropped on.
  int destination_row = row;
  if (destination_row < 0) {
    destination_row = parent.isValid() ? parent.row() : static_cast<int>(root_->children.count());
  }

  return MoveGenerator(source_row, destination_row);

}
