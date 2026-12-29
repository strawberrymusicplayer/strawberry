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

#include <functional>

#include <QObject>
#include <QString>
#include <QThreadPool>
#include <QMutex>
#include <QMutexLocker>
#include <QFuture>
#include <QFutureWatcher>
#include <QtConcurrentRun>

#include "core/logging.h"
#include "credentialsblockingbackend.h"
#include "credentialsblockingbackendinterface.h"
#include "credentialsresult.h"

const int CredentialsBlockingBackend::kWaitForDoneTimeoutMsec = 5000;

// Shared with the calls, so a call which is left running when this object is deleted knows it.
struct CredentialsBlockingBackend::CallsState {
  QMutex mutex;
  // Set when this object is deleted while a call is running, the calls which are not started yet are not run.
  bool abandoned = false;
  bool running = false;
  QThreadPool *thread_pool = nullptr;
};

// Takes ownership of the backend.
CredentialsBlockingBackend::CredentialsBlockingBackend(CredentialsBlockingBackendInterface *backend, QObject *parent)
    : CredentialsBackendInterface(parent),
      backend_(backend),
      thread_pool_(new QThreadPool),
      calls_state_(new CallsState) {

  thread_pool_->setMaxThreadCount(1);
  calls_state_->thread_pool = thread_pool_;

}

CredentialsBlockingBackend::~CredentialsBlockingBackend() {

  // Wait for the calls, so a password being saved or deleted when exiting is still saved or deleted.
  if (thread_pool_->waitForDone(kWaitForDoneTimeoutMsec)) {
    delete thread_pool_;
    return;
  }

  // A call can wait for the user, like when the keychain asks to allow access, so it's left running, the calls after it are not run, also when they start after this.
  bool call_running = false;
  {
    QMutexLocker locker(&calls_state_->mutex);
    calls_state_->abandoned = true;
    call_running = calls_state_->running;
  }
  thread_pool_->clear();

  // The call finished in the meantime, the calls after it return without using the backend, so deleting the thread pool doesn't wait long.
  if (!call_running) {
    delete thread_pool_;
    return;
  }

  // Deleting the thread pool waits for the running call, so it's deleted when the call finishes.
  // When exiting, the event loop doesn't run any more, so the thread pool is not deleted before the process exits.
  qLog(Warning) << "Credentials backend" << backend_->name() << "is still busy, not waiting for it.";

}

QString CredentialsBlockingBackend::name() const {
  return backend_->name();
}

bool CredentialsBlockingBackend::secure() const {
  return backend_->secure();
}

// Runs the task in the thread pool, and calls the callback with its result in the thread of this object.
template<typename T>
void CredentialsBlockingBackend::Run(const std::function<T()> &task, const std::function<void(const T&)> &callback) {

  // The watcher is deleted with this object, so the callback is not called after this object is deleted.
  QFutureWatcher<T> *watcher = new QFutureWatcher<T>(this);
  QObject::connect(watcher, &QFutureWatcher<T>::finished, this, [watcher, callback]() {
    watcher->deleteLater();
    callback(watcher->result());
  });
  SharedPtr<CallsState> calls_state = calls_state_;
  const std::function<T()> call = [calls_state, task]() {
    {
      QMutexLocker locker(&calls_state->mutex);
      // The result is not used, the watcher was deleted with this object, so the callback is not called.
      if (calls_state->abandoned) return T();
      calls_state->running = true;
    }
    const T result = task();
    QMutexLocker locker(&calls_state->mutex);
    calls_state->running = false;
    // This object was deleted while the call was running, the thread pool is deleted in its own thread, which waits for this call to return.
    // This needs the event loop of that thread, so when exiting, the thread pool is not deleted before the process exits.
    if (calls_state->abandoned) {
      calls_state->thread_pool->deleteLater();
    }
    return result;
  };
  watcher->setFuture(QtConcurrent::run(thread_pool_, call));

}

void CredentialsBlockingBackend::CheckAvailable(const AvailableCallback &available_callback) {

  SharedPtr<CredentialsBlockingBackendInterface> backend = backend_;
  Run<bool>([backend]() { return backend->IsAvailable(); }, available_callback);

}

void CredentialsBlockingBackend::ReadPassword(const QString &service, const ResultCallback &callback) {

  SharedPtr<CredentialsBlockingBackendInterface> backend = backend_;
  Run<CredentialsResult>([backend, service]() { return backend->ReadPassword(service); }, callback);

}

void CredentialsBlockingBackend::SavePassword(const QString &service, const QString &password, const ResultCallback &callback) {

  SharedPtr<CredentialsBlockingBackendInterface> backend = backend_;
  Run<CredentialsResult>([backend, service, password]() { return backend->SavePassword(service, password); }, callback);

}

void CredentialsBlockingBackend::DeletePassword(const QString &service, const ResultCallback &callback) {

  SharedPtr<CredentialsBlockingBackendInterface> backend = backend_;
  Run<CredentialsResult>([backend, service]() { return backend->DeletePassword(service); }, callback);

}
