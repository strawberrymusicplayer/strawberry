/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <windows.h>
#include <winstring.h>
#include <roapi.h>
#include <inspectable.h>
#include <eventtoken.h>
#include <windows.foundation.h>
#include <windows.media.h>
#include <windows.storage.streams.h>
#if __has_include(<wrl.h>)
#  include <wrl.h>
#else
#  include <wrl/client.h>
#  include <wrl/event.h>
#endif

#include <systemmediatransportcontrolsinterop.h>

#include <QCoreApplication>
#include <QObject>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QString>
#include <QImage>
#include <QBuffer>
#include <QUrl>
#include <QTimer>

#include "core/logging.h"
#include "core/song.h"
#include "core/player.h"
#include "engine/enginebase.h"
#include "covermanager/albumcoverloaderresult.h"
#include "winsystemmediatransportcontrols.h"

using namespace ABI::Windows::Media;
using namespace ABI::Windows::Foundation;
using namespace ABI::Windows::Storage::Streams;

using std::make_shared;

namespace {

// Helper: create an HSTRING from a QString, caller must WindowsDeleteString() it.
HRESULT CreateHString(const QString &str, HSTRING *out) {
  const std::wstring w = str.toStdWString();
  return WindowsCreateString(w.c_str(), static_cast<UINT32>(w.size()), out);
}

using SmtcBtnHandlerType = ITypedEventHandler<SystemMediaTransportControls*, SystemMediaTransportControlsButtonPressedEventArgs*>;

}  // namespace

WinSystemMediaTransportControls::WinSystemMediaTransportControls(SharedPtr<Player> player, QObject *parent)
    : QObject(parent),
      player_(player),
      ro_initialized_(false),
      smtc_(nullptr),
      smtc2_(nullptr),
      updater_(nullptr),
      button_handler_(nullptr),
      button_pressed_token_(0),
      state_(EngineBase::State::Empty),
      current_duration_nanosec_(0),
      timeline_timer_(new QTimer(this)),
      thumbnail_id_(0),
      handler_gate_(make_shared<HandlerGate>()),
      thumbnail_store_operation_(nullptr) {

  timeline_timer_->setInterval(1000);
  QObject::connect(timeline_timer_, &QTimer::timeout, this, &WinSystemMediaTransportControls::UpdateTimeline);

}

WinSystemMediaTransportControls::~WinSystemMediaTransportControls() {

  // Button and thumbnail store completion handlers which run after this must not queue calls to this object.
  {
    QMutexLocker locker(&handler_gate_->mutex);
    handler_gate_->open = false;
  }

  // Queued thumbnail calls hold a reference to the stream, they are removed here so the stream is released before RoUninitialize().
  QCoreApplication::removePostedEvents(this);

  ISystemMediaTransportControls *smtc = static_cast<ISystemMediaTransportControls*>(smtc_);

  if (smtc && button_pressed_token_) {
    EventRegistrationToken token;
    token.value = button_pressed_token_;
    smtc->remove_ButtonPressed(token);
  }

  if (button_handler_) {
    static_cast<IUnknown*>(button_handler_)->Release();
    button_handler_ = nullptr;
  }

  if (thumbnail_store_operation_) {
    static_cast<IUnknown*>(thumbnail_store_operation_)->Release();
    thumbnail_store_operation_ = nullptr;
  }

  if (updater_) {
    static_cast<ISystemMediaTransportControlsDisplayUpdater*>(updater_)->Release();
    updater_ = nullptr;
  }

  if (smtc2_) {
    static_cast<ABI::Windows::Media::ISystemMediaTransportControls2*>(smtc2_)->Release();
    smtc2_ = nullptr;
  }

  if (smtc) {
    smtc->put_IsEnabled(false);
    smtc->Release();
    smtc_ = nullptr;
  }

  if (ro_initialized_) {
    RoUninitialize();
  }

}

bool WinSystemMediaTransportControls::Initialize(const HWND hwnd) {

  const HRESULT hr_init = RoInitialize(RO_INIT_SINGLETHREADED);
  if (hr_init != S_OK && hr_init != S_FALSE) {
    qLog(Error) << "WinSystemMediaTransportControls: RoInitialize failed" << Qt::hex << static_cast<DWORD>(hr_init);
    return false;
  }
  ro_initialized_ = true;

  // Obtain the Win32 interop factory for SystemMediaTransportControls
  HSTRING h_class = nullptr;
  static const wchar_t kSmtcClass[] = L"Windows.Media.SystemMediaTransportControls";
  WindowsCreateString(kSmtcClass, static_cast<UINT32>(wcslen(kSmtcClass)), &h_class);

  ISystemMediaTransportControlsInterop *interop = nullptr;
  HRESULT hr = RoGetActivationFactory(h_class, __uuidof(ISystemMediaTransportControlsInterop), reinterpret_cast<void**>(&interop));
  WindowsDeleteString(h_class);

  if (FAILED(hr) || !interop) {
    qLog(Error) << "WinSystemMediaTransportControls: Failed to get SMTC interop factory" << Qt::hex << static_cast<DWORD>(hr);
    return false;
  }

  // Get SMTC bound to our window handle
  ISystemMediaTransportControls *smtc = nullptr;
  hr = interop->GetForWindow(hwnd, __uuidof(ISystemMediaTransportControls), reinterpret_cast<void**>(&smtc));
  interop->Release();

  if (FAILED(hr) || !smtc) {
    qLog(Error) << "WinSystemMediaTransportControls: GetForWindow failed" << Qt::hex << static_cast<DWORD>(hr);
    return false;
  }

  smtc->put_IsEnabled(true);
  smtc->put_IsPlayEnabled(true);
  smtc->put_IsPauseEnabled(true);
  smtc->put_IsStopEnabled(true);
  smtc->put_IsNextEnabled(true);
  smtc->put_IsPreviousEnabled(true);

  // Register button-pressed handler using WRL Callback
  Microsoft::WRL::ComPtr<SmtcBtnHandlerType> handler = Microsoft::WRL::Callback<SmtcBtnHandlerType>([this, gate = handler_gate_](ISystemMediaTransportControls*, ISystemMediaTransportControlsButtonPressedEventArgs *args) -> HRESULT {
    SystemMediaTransportControlsButton btn;
    if (SUCCEEDED(args->get_Button(&btn))) {
      // The handler runs on another thread, also while this object is destroyed, since unregistering it doesn't wait for a handler which is already running.
      QMutexLocker locker(&gate->mutex);
      if (!gate->open) return S_OK;
      QMetaObject::invokeMethod(this, "HandleButtonPressed", Qt::QueuedConnection, Q_ARG(const int, static_cast<const int>(btn)));
    }
    return S_OK;
  });

  EventRegistrationToken token{};
  hr = smtc->add_ButtonPressed(handler.Get(), &token);
  if (FAILED(hr)) {
    qLog(Error) << "WinSystemMediaTransportControls: Failed to register button handler" << Qt::hex << static_cast<DWORD>(hr);
    smtc->put_IsEnabled(false);
    smtc->Release();
    return false;
  }

  ISystemMediaTransportControlsDisplayUpdater *updater = nullptr;
  hr = smtc->get_DisplayUpdater(&updater);
  if (FAILED(hr) || !updater) {
    qLog(Error) << "WinSystemMediaTransportControls: Failed to get display updater" << Qt::hex << static_cast<DWORD>(hr);
    smtc->remove_ButtonPressed(token);
    smtc->put_IsEnabled(false);
    smtc->Release();
    return false;
  }

  handler->AddRef();
  button_handler_ = handler.Get();
  button_pressed_token_ = token.value;
  smtc_ = smtc;
  updater_ = updater;

  ABI::Windows::Media::ISystemMediaTransportControls2 *smtc2 = nullptr;
  if (SUCCEEDED(smtc->QueryInterface(__uuidof(ABI::Windows::Media::ISystemMediaTransportControls2), reinterpret_cast<void**>(&smtc2)))) {
    smtc2_ = smtc2;
  }
  else {
    qLog(Warning) << "WinSystemMediaTransportControls: ISystemMediaTransportControls2 unavailable, timeline disabled";
  }

  qLog(Info) << "WinSystemMediaTransportControls: Initialized";

  return true;

}

void WinSystemMediaTransportControls::EngineStateChanged(const EngineBase::State state) {

  state_ = state;
  UpdatePlaybackStatus(state);

  if (state == EngineBase::State::Playing) {
    timeline_timer_->start();
  }
  else {
    timeline_timer_->stop();
    UpdateTimeline();
  }

}

void WinSystemMediaTransportControls::CurrentSongChanged(const Song &song) {

  // A thumbnail of the previous song which is still being stored must not be shown for this song.
  ++thumbnail_id_;

  current_song_url_ = song.url();
  current_duration_nanosec_ = song.length_nanosec();
  UpdateMetadata(song);

  // The song is changed before the player starts loading or playing it, so the position is updated after that.
  QMetaObject::invokeMethod(this, &WinSystemMediaTransportControls::UpdateTimeline, Qt::QueuedConnection);

}

void WinSystemMediaTransportControls::AlbumCoverLoaded(const Song &song, const AlbumCoverLoaderResult &result) {

  if (song.url() != current_song_url_) return;

  if (result.success && !result.album_cover.image.isNull()) {
    SetThumbnail(result.album_cover.image);
  }
  else {
    ClearThumbnail();
  }

}

void WinSystemMediaTransportControls::Seeked(const qint64 microseconds) {

  // The engine can still report the position before the seek, so the position of the seek is used, also by starting the timer again.
  SetTimelinePosition(microseconds * 1000);

  if (timeline_timer_->isActive()) {
    timeline_timer_->start();
  }

}

// While the URL of the current song is loading, the engine still has the previous song, unless the song is loaded again because its stream URL can be expired.
bool WinSystemMediaTransportControls::EngineHasCurrentSong() const {

  return !player_->is_current_track_loading() || player_->engine()->media_url() == current_song_url_;

}

void WinSystemMediaTransportControls::UpdateTimeline() {

  if (!smtc2_) return;

  SetTimelinePosition(EngineHasCurrentSong() ? player_->engine()->position_nanosec() : 0);

}

void WinSystemMediaTransportControls::SetTimelinePosition(const qint64 position_nanosec) {

  if (!smtc2_) return;

  ABI::Windows::Media::ISystemMediaTransportControls2 *smtc2 = static_cast<ABI::Windows::Media::ISystemMediaTransportControls2*>(smtc2_);

  HSTRING h_class = nullptr;
  static const wchar_t kClass[] = L"Windows.Media.SystemMediaTransportControlsTimelineProperties";
  WindowsCreateString(kClass, static_cast<UINT32>(wcslen(kClass)), &h_class);

  IInspectable *insp = nullptr;
  const HRESULT hr = RoActivateInstance(h_class, &insp);
  WindowsDeleteString(h_class);
  if (FAILED(hr) || !insp) return;

  ABI::Windows::Media::ISystemMediaTransportControlsTimelineProperties *props = nullptr;
  if (FAILED(insp->QueryInterface(__uuidof(ABI::Windows::Media::ISystemMediaTransportControlsTimelineProperties), reinterpret_cast<void**>(&props))) || !props) {
    insp->Release();
    return;
  }
  insp->Release();

  qint64 dur_ns = current_duration_nanosec_;
  if (dur_ns <= 0) {
    dur_ns = EngineHasCurrentSong() ? player_->engine()->length_nanosec() : 0;
  }

  ABI::Windows::Foundation::TimeSpan zero_ts = {};
  ABI::Windows::Foundation::TimeSpan pos_ts = { position_nanosec / 100 };
  ABI::Windows::Foundation::TimeSpan dur_ts = { dur_ns / 100 };

  props->put_StartTime(zero_ts);
  props->put_EndTime(dur_ts);
  props->put_MinSeekTime(zero_ts);
  props->put_MaxSeekTime(dur_ts);
  props->put_Position(pos_ts);

  smtc2->UpdateTimelineProperties(props);
  props->Release();

}

void WinSystemMediaTransportControls::UpdatePlaybackStatus(const EngineBase::State state) {

  if (!smtc_) return;

  ISystemMediaTransportControls *smtc = static_cast<ISystemMediaTransportControls*>(smtc_);

  ABI::Windows::Media::MediaPlaybackStatus playback_status;
  switch (state) {
    case EngineBase::State::Playing:
      playback_status = ABI::Windows::Media::MediaPlaybackStatus_Playing;
      break;
    case EngineBase::State::Paused:
      playback_status = ABI::Windows::Media::MediaPlaybackStatus_Paused;
      break;
    default:
      playback_status = ABI::Windows::Media::MediaPlaybackStatus_Stopped;
      break;
  }

  smtc->put_PlaybackStatus(playback_status);

}

void WinSystemMediaTransportControls::UpdateMetadata(const Song &song) {

  if (!updater_) return;

  ISystemMediaTransportControlsDisplayUpdater *updater = static_cast<ISystemMediaTransportControlsDisplayUpdater*>(updater_);

  if (!song.is_valid()) {
    updater->ClearAll();
    updater->Update();
    return;
  }

  updater->put_Type(ABI::Windows::Media::MediaPlaybackType_Music);

  ABI::Windows::Media::IMusicDisplayProperties *music_props = nullptr;
  if (SUCCEEDED(updater->get_MusicProperties(&music_props)) && music_props) {

    HSTRING h = nullptr;
    if (SUCCEEDED(CreateHString(song.PrettyTitle(), &h))) {
      music_props->put_Title(h);
      WindowsDeleteString(h);
      h = nullptr;
    }

    if (SUCCEEDED(CreateHString(song.artist(), &h))) {
      music_props->put_Artist(h);
      WindowsDeleteString(h);
      h = nullptr;
    }

    if (SUCCEEDED(CreateHString(song.effective_albumartist(), &h))) {
      music_props->put_AlbumArtist(h);
      WindowsDeleteString(h);
      h = nullptr;
    }

    // AlbumTitle is exposed on IMusicDisplayProperties2 (not v1)
    ABI::Windows::Media::IMusicDisplayProperties2 *music_props2 = nullptr;
    if (SUCCEEDED(music_props->QueryInterface(__uuidof(ABI::Windows::Media::IMusicDisplayProperties2), reinterpret_cast<void**>(&music_props2)))) {
      if (SUCCEEDED(CreateHString(song.album(), &h))) {
        music_props2->put_AlbumTitle(h);
        WindowsDeleteString(h);
      }
      music_props2->Release();
    }

    music_props->Release();
  }

  updater->Update();

}

void WinSystemMediaTransportControls::SetThumbnail(const QImage &image) {

  if (!updater_) return;

  const quint64 thumbnail_id = ++thumbnail_id_;
  if (thumbnail_store_operation_) {
    static_cast<IUnknown*>(thumbnail_store_operation_)->Release();
    thumbnail_store_operation_ = nullptr;
  }

  // Encode image to JPEG bytes in memory
  QByteArray jpeg_data;
  {
    QBuffer buf(&jpeg_data);
    buf.open(QIODevice::WriteOnly);
    if (!image.save(&buf, "JPEG", 90)) {
      qLog(Warning) << "WinSystemMediaTransportControls: Failed to encode thumbnail";
      ClearThumbnail();
      return;
    }
  }

  // Create InMemoryRandomAccessStream — an agile (free-threaded) WinRT type.
  // Unlike CreateRandomAccessStreamOverStream, it has no STA affinity, so the SMTC background MTA thread can call OpenReadAsync without marshaling back to the GUI STA.
  IRandomAccessStream *ra_stream = nullptr;
  {
    HSTRING h = nullptr;
    static const wchar_t kImsClass[] = L"Windows.Storage.Streams.InMemoryRandomAccessStream";
    WindowsCreateString(kImsClass, static_cast<UINT32>(wcslen(kImsClass)), &h);
    IInspectable *insp = nullptr;
    const HRESULT hr = RoActivateInstance(h, &insp);
    WindowsDeleteString(h);
    if (FAILED(hr) || !insp) {
      ClearThumbnail();
      return;
    }
    insp->QueryInterface(__uuidof(IRandomAccessStream), reinterpret_cast<void**>(&ra_stream));
    insp->Release();
  }
  if (!ra_stream) {
    ClearThumbnail();
    return;
  }

  // Write JPEG bytes into the stream via DataWriter
  {
    IOutputStream *out = nullptr;
    ra_stream->GetOutputStreamAt(0, &out);
    if (!out) {
      ra_stream->Release();
      ClearThumbnail();
      return;
    }

    IDataWriterFactory *dwf = nullptr;
    {
      HSTRING h = nullptr;
      static const wchar_t kDwClass[] = L"Windows.Storage.Streams.DataWriter";
      WindowsCreateString(kDwClass, static_cast<UINT32>(wcslen(kDwClass)), &h);
      RoGetActivationFactory(h, __uuidof(IDataWriterFactory), reinterpret_cast<void**>(&dwf));
      WindowsDeleteString(h);
    }
    if (!dwf) {
      out->Release();
      ra_stream->Release();
      ClearThumbnail();
      return;
    }

    IDataWriter *dw = nullptr;
    dwf->CreateDataWriter(out, &dw);
    dwf->Release();
    out->Release();
    if (!dw) {
      ra_stream->Release();
      ClearThumbnail();
      return;
    }

    // WriteBytes buffers data synchronously into DataWriter's internal buffer
    dw->WriteBytes(static_cast<UINT32>(jpeg_data.size()), reinterpret_cast<BYTE*>(const_cast<char*>(jpeg_data.constData())));

    // StoreAsync flushes to the InMemoryRandomAccessStream, it's not waited for, since that would block the GUI thread.
    // The completion handler runs on an MTA thread pool thread, the thumbnail is set from the stream on the GUI thread.
    using StoreOp = __FIAsyncOperation_1_UINT32_t;
    using StoreHandler = __FIAsyncOperationCompletedHandler_1_UINT32_t;
    StoreOp *store_op = nullptr;
    dw->StoreAsync(&store_op);
    if (!store_op) {
      dw->Release();
      ra_stream->Release();
      ClearThumbnail();
      return;
    }

    // The handler keeps the data writer and the stream until the store has finished.
    Microsoft::WRL::ComPtr<IDataWriter> data_writer;
    data_writer.Attach(dw);
    Microsoft::WRL::ComPtr<IRandomAccessStream> stream;
    stream.Attach(ra_stream);
    auto handler = Microsoft::WRL::Callback<StoreHandler>([this, gate = handler_gate_, data_writer, stream, thumbnail_id](StoreOp *operation, const AsyncStatus status) -> HRESULT {
      Q_UNUSED(operation);
      IOutputStream *detached = nullptr;
      data_writer->DetachStream(&detached);
      if (detached) detached->Release();
      const bool success = status == AsyncStatus::Completed;
      // This object exists while the gate is open, the queued call is discarded if it's destroyed before the call is run.
      QMutexLocker locker(&gate->mutex);
      if (!gate->open) return S_OK;
      QMetaObject::invokeMethod(this, [this, stream, thumbnail_id, success]() {
        if (success) {
          SetThumbnailFromStream(thumbnail_id, stream.Get());
        }
        else if (thumbnail_id == thumbnail_id_) {
          qLog(Warning) << "WinSystemMediaTransportControls: Failed to store thumbnail";
          ClearThumbnail();
        }
      }, Qt::QueuedConnection);
      return S_OK;
    });

    // The handler is called at once if the store has already finished.
    const HRESULT hr = handler ? store_op->put_Completed(handler.Get()) : E_OUTOFMEMORY;
    if (FAILED(hr)) {
      qLog(Warning) << "WinSystemMediaTransportControls: Failed to set thumbnail store handler" << Qt::hex << static_cast<DWORD>(hr);
      store_op->Release();
      ClearThumbnail();
      return;
    }
    thumbnail_store_operation_ = store_op;
  }

}

void WinSystemMediaTransportControls::SetThumbnailFromStream(const quint64 thumbnail_id, void *stream) {

  if (!updater_ || thumbnail_id != thumbnail_id_) return;

  ISystemMediaTransportControlsDisplayUpdater *updater = static_cast<ISystemMediaTransportControlsDisplayUpdater*>(updater_);
  IRandomAccessStream *ra_stream = static_cast<IRandomAccessStream*>(stream);

  // Create a RandomAccessStreamReference from the agile stream
  IRandomAccessStreamReference *stream_ref = nullptr;
  {
    HSTRING h = nullptr;
    static const wchar_t kSrClass[] = L"Windows.Storage.Streams.RandomAccessStreamReference";
    WindowsCreateString(kSrClass, static_cast<UINT32>(wcslen(kSrClass)), &h);
    IRandomAccessStreamReferenceStatics *statics = nullptr;
    RoGetActivationFactory(h, __uuidof(IRandomAccessStreamReferenceStatics), reinterpret_cast<void**>(&statics));
    WindowsDeleteString(h);
    if (statics) {
      statics->CreateFromStream(ra_stream, &stream_ref);
      statics->Release();
    }
  }
  if (!stream_ref) {
    ClearThumbnail();
    return;
  }

  updater->put_Thumbnail(stream_ref);
  stream_ref->Release();
  updater->Update();

}

void WinSystemMediaTransportControls::ClearThumbnail() {

  if (!updater_) return;

  // A thumbnail which is still being stored must not replace the cleared thumbnail.
  ++thumbnail_id_;
  ISystemMediaTransportControlsDisplayUpdater *updater = static_cast<ISystemMediaTransportControlsDisplayUpdater*>(updater_);
  updater->put_Thumbnail(nullptr);
  updater->Update();

}

void WinSystemMediaTransportControls::HandleButtonPressed(const int button) {

  switch (static_cast<ABI::Windows::Media::SystemMediaTransportControlsButton>(button)) {
    case ABI::Windows::Media::SystemMediaTransportControlsButton_Play:
      player_->Play();
      break;
    case ABI::Windows::Media::SystemMediaTransportControlsButton_Pause:
      player_->Pause();
      break;
    case ABI::Windows::Media::SystemMediaTransportControlsButton_Stop:
      player_->Stop();
      break;
    case ABI::Windows::Media::SystemMediaTransportControlsButton_Next:
      player_->Next();
      break;
    case ABI::Windows::Media::SystemMediaTransportControlsButton_Previous:
      player_->Previous();
      break;
    default:
      break;
  }

}
