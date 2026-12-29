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

#include "gtest_include.h"

#include <atomic>
#include <memory>

#include <QString>
#include <QSemaphore>
#include <QElapsedTimer>
#include <QTest>

#include "credentialsmanager/credentialsblockingbackend.h"
#include "credentialsmanager/credentialsblockingbackendinterface.h"
#include "credentialsmanager/credentialsresult.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// The state of the fake backend, kept by the test, since the backend can be deleted after the test.
struct FakeBackendState {
  // Released to let a read finish, like when the user answers the keychain prompt.
  QSemaphore read_released;
  std::atomic<bool> read_started = false;
  std::atomic<int> saved_count = 0;
  std::atomic<bool> deleted = false;
};

// A blocking backend where reading waits for the user.
class FakeBlockingBackend : public CredentialsBlockingBackendInterface {
 public:
  explicit FakeBlockingBackend(const std::shared_ptr<FakeBackendState> &state) : state_(state) {}
  ~FakeBlockingBackend() override { state_->deleted = true; }

  QString name() const override { return u"Fake"_s; }
  bool IsAvailable() override { return true; }

  CredentialsResult ReadPassword(const QString &service) override {

    Q_UNUSED(service)
    state_->read_started = true;
    state_->read_released.acquire();
    return CredentialsResult(CredentialsResult::Status::Success, u"password"_s);

  }

  CredentialsResult SavePassword(const QString &service, const QString &password) override {

    Q_UNUSED(service)
    Q_UNUSED(password)
    QTest::qSleep(100);
    ++state_->saved_count;
    return CredentialsResult(CredentialsResult::Status::Success);

  }

  CredentialsResult DeletePassword(const QString &service) override {

    Q_UNUSED(service)
    return CredentialsResult(CredentialsResult::Status::Success);

  }

 private:
  std::shared_ptr<FakeBackendState> state_;
};

// Regression test: deleting the backend, like when exiting, waited until the user answered the keychain prompt.
TEST(CredentialsBlockingBackendTest, DeletingDoesNotWaitForCallWaitingForUser) {

  std::shared_ptr<FakeBackendState> state = std::make_shared<FakeBackendState>();
  CredentialsBlockingBackend *backend = new CredentialsBlockingBackend(new FakeBlockingBackend(state));
  bool read_callback_called = false;
  backend->ReadPassword(u"service"_s, [&read_callback_called](const CredentialsResult &result) { Q_UNUSED(result) read_callback_called = true; });
  backend->SavePassword(u"service"_s, u"password"_s, [](const CredentialsResult &result) { Q_UNUSED(result) });
  if (!QTest::qWaitFor([&state]() { return state->read_started.load(); }, 5000)) {
    // Let the read finish when it starts, so deleting the backend doesn't wait for it, and the read doesn't block forever.
    state->read_released.release();
    delete backend;
    FAIL() << "The read was not started";
  }

  QElapsedTimer timer;
  timer.start();
  delete backend;
  // The backend waits for 5 seconds.
  EXPECT_LT(timer.elapsed(), 7000);
  EXPECT_FALSE(state->deleted);

  // The user answers after the backend was deleted, the read finishes, and the backend is deleted, the save after it was not started.
  state->read_released.release();
  EXPECT_TRUE(QTest::qWaitFor([&state]() { return state->deleted.load(); }, 5000));
  EXPECT_EQ(0, state->saved_count);
  QTest::qWait(100);
  EXPECT_FALSE(read_callback_called);

}

// A password being saved when the backend is deleted is still saved, and so is a password queued after it.
TEST(CredentialsBlockingBackendTest, DeletingWaitsForQuickCalls) {

  std::shared_ptr<FakeBackendState> state = std::make_shared<FakeBackendState>();
  CredentialsBlockingBackend *backend = new CredentialsBlockingBackend(new FakeBlockingBackend(state));
  backend->SavePassword(u"service"_s, u"password"_s, [](const CredentialsResult &result) { Q_UNUSED(result) });
  backend->SavePassword(u"service"_s, u"password"_s, [](const CredentialsResult &result) { Q_UNUSED(result) });

  delete backend;
  EXPECT_EQ(2, state->saved_count);
  EXPECT_TRUE(state->deleted);

}

}  // namespace
