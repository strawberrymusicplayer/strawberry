// SPDX-License-Identifier: GPL-3.0-or-later

#include "player.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "engine/gstengine.h"
#include "playlist/playlistmanager.h"

void Player::SwitchAndroidOutput(const std::optional<UpnpRenderer> &renderer, std::function<void(bool)> callback) {
  const auto engine = std::static_pointer_cast<GstEngine>(engine_);
  if (engine->AndroidOutputSwitching()) {
    Q_EMIT Error(tr("Wait until the output switch has finished."));
    if (callback) callback(false);
    return;
  }
  if (!renderer && !engine->HasAndroidNetworkOutput()) {
    if (callback) callback(true);
    return;
  }
  if (renderer && renderer->udn == engine->AndroidOutputId()) {
    if (callback) callback(true);
    return;
  }
  const EngineBase::State state = engine->state();
  const bool playing = state == EngineBase::State::Playing || state == EngineBase::State::Paused;
  const quint64 position = static_cast<quint64>(std::max<qint64>(0, engine->position_nanosec()));
  const PlaylistItemPtr item = current_item_;
  Playlist *playlist = playlist_manager_->active();
  const int playlist_id = playlist ? playlist->id() : -1;
  const int row = playlist ? playlist->current_row() : -1;
  if (renderer && playing && item && (!item->EffectiveUrl().isLocalFile() || !item->EffectiveUrl().host().isEmpty())) {
    Q_EMIT Error(tr("This source cannot yet be played on a network player. Only local and NAS audio files are supported."));
    if (callback) callback(false);
    return;
  }
  const quint64 generation = ++android_output_switch_generation_;
  android_output_switch_callback_ = std::move(callback);
  const auto finish = [this, engine, renderer, playing, state, position, item, playlist_id, row, generation](const bool stopped) {
    if (generation != android_output_switch_generation_) return;
    auto callback = std::move(android_output_switch_callback_);
    android_output_switch_callback_ = {};
    if (!stopped) {
      if (callback) callback(false);
      return;
    }
    if (renderer) engine->ConnectAndroidOutput(*renderer);
    Q_EMIT AndroidOutputChanged();
    if (playing && !engine->AndroidOutputSwitchCancelled() && playlist_manager_->active() &&
        playlist_manager_->active()->id() == playlist_id && playlist_manager_->active()->current_row() == row && current_item_ == item) {
      PlayAt(row, state == EngineBase::State::Paused, position, EngineBase::TrackChangeType::Restart, Playlist::AutoScroll::Maybe, false, false);
    }
    if (renderer) engine->ReadAndroidOutputVolume();
    if (callback) callback(true);
  };
  if (engine->HasAndroidNetworkOutput()) engine->DisconnectAndroidOutput(false, finish);
  else finish(true);
}

void Player::UsePhoneForAndroidAlarm() {
  ++android_output_switch_generation_;
  auto callback = std::move(android_output_switch_callback_);
  android_output_switch_callback_ = {};
  const auto engine = std::static_pointer_cast<GstEngine>(engine_);
  if (engine->HasAndroidNetworkOutput()) engine->DisconnectAndroidOutput(true, {});
  Q_EMIT AndroidOutputChanged();
  if (callback) callback(false);
}

QString Player::AndroidOutputName() const {
  return std::static_pointer_cast<GstEngine>(engine_)->AndroidOutputName();
}

QString Player::AndroidOutputId() const {
  return std::static_pointer_cast<GstEngine>(engine_)->AndroidOutputId();
}

bool Player::HasAndroidNetworkOutput() const {
  return std::static_pointer_cast<GstEngine>(engine_)->HasAndroidNetworkOutput();
}
