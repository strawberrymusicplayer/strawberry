/*
 * Strawberry Music Player
 * Copyright 2026, Strawberry contributors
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

#include "gtest_include.h"
#include "gmock_include.h"

#include <QFile>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QThread>
#include <QCoreApplication>
#include <QSignalSpy>

#ifdef Q_OS_LINUX
#  include <unistd.h>
#  include <sys/syscall.h>
#endif

#include "gststartup_test_utils.h"
#include "gststall_test_utils.h"
#include "engine/gstiopriority.h"
#include "waveform/waveformpipeline.h"

#include "test_utils.h"

using namespace Qt::Literals::StringLiterals;

namespace {

#ifdef Q_OS_LINUX
struct IOPriorities {
  long enter = -1;
  long leave = -1;
};

// Runs a pipeline with the bus handler which sets the idle I/O priority, and returns the I/O priority of the streaming thread when it entered and left the task.
IOPriorities StreamingThreadIOPriorities() {

  InitializeGStreamer();

  IOPriorities io_priorities;

  // The I/O priority of the streaming thread is read in the thread itself, after the helper handled the message.
  const GstBusSyncHandler sync_handler = [](GstBus *bus, GstMessage *message, gpointer data) {
    GstStreamingThreadIOPriorityBusSyncHandler(bus, message, GINT_TO_POINTER(static_cast<int>(Utilities::IoPriority::IOPRIO_CLASS_IDLE)));
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_STREAM_STATUS) {
      GstStreamStatusType type = GST_STREAM_STATUS_TYPE_CREATE;
      GstElement *owner = nullptr;
      gst_message_parse_stream_status(message, &type, &owner);
      IOPriorities *priorities = static_cast<IOPriorities*>(data);
      // ioprio_get() for the calling thread, the class is in the bits from 13.
      const long io_priority = syscall(SYS_ioprio_get, 1, 0);
      if (type == GST_STREAM_STATUS_TYPE_ENTER) priorities->enter = io_priority;
      if (type == GST_STREAM_STATUS_TYPE_LEAVE) priorities->leave = io_priority;
    }
    return GST_BUS_PASS;
  };

  GstElement *pipeline = gst_parse_launch("audiotestsrc num-buffers=10 ! fakesink", nullptr);
  EXPECT_TRUE(pipeline);
  if (!pipeline) return io_priorities;
  GstBus *bus = gst_element_get_bus(pipeline);
  gst_bus_set_sync_handler(bus, sync_handler, &io_priorities, nullptr);
  gst_element_set_state(pipeline, GST_STATE_PLAYING);
  GstMessage *message = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
  if (message) gst_message_unref(message);
  gst_element_set_state(pipeline, GST_STATE_NULL);
  gst_bus_set_sync_handler(bus, nullptr, nullptr, nullptr);
  gst_object_unref(bus);
  gst_object_unref(pipeline);

  return io_priorities;

}

// Regression test: the idle I/O priority was only set on the thread starting the pipeline, the files are read by the GStreamer streaming threads, which are from a thread pool shared with playback.
TEST(WaveformPipelineTest, StreamingThreadsGetTheIOPriorityWhileStreaming) {

  const long main_thread_io_priority = syscall(SYS_ioprio_get, 1, getpid());
  ASSERT_GE(main_thread_io_priority, 0);

  const IOPriorities io_priorities = StreamingThreadIOPriorities();

  // The streaming thread has the idle class while streaming, and the priority of the main thread when it leaves.
  EXPECT_EQ(static_cast<long>(Utilities::IoPriority::IOPRIO_CLASS_IDLE), io_priorities.enter >> 13);
  EXPECT_EQ(main_thread_io_priority, io_priorities.leave);

}

// Regression test: when it left, the streaming thread got no I/O priority, not the priority Strawberry was started with, like with "ionice -c2 -n7".
TEST(WaveformPipelineTest, StreamingThreadsGetTheStartupIOPriorityWhenLeaving) {

  // The test runs in the main thread, its I/O priority is set like ionice does for the process, the best effort class with level 7.
  ASSERT_EQ(getpid(), syscall(SYS_gettid));
  const long main_thread_io_priority = syscall(SYS_ioprio_get, 1, 0);
  ASSERT_GE(main_thread_io_priority, 0);
  const long startup_io_priority = (static_cast<long>(Utilities::IoPriority::IOPRIO_CLASS_BE) << 13) | 7;
  ASSERT_EQ(0, syscall(SYS_ioprio_set, 1, 0, startup_io_priority));

  const IOPriorities io_priorities = StreamingThreadIOPriorities();

  ASSERT_EQ(0, syscall(SYS_ioprio_set, 1, 0, main_thread_io_priority));

  EXPECT_EQ(static_cast<long>(Utilities::IoPriority::IOPRIO_CLASS_IDLE), io_priorities.enter >> 13);
  EXPECT_EQ(startup_io_priority, io_priorities.leave);

}
#endif  // Q_OS_LINUX

// Decodes the bundled WAV through the real GStreamer pipeline on a dedicated worker thread (the pipeline asserts it does not run on the qApp thread) and confirms a versioned magic blob is produced on EOS.
TEST(WaveformPipelineTest, DecodesWavToMagicBlob) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  WaveformPipeline pipeline(url);
  QSignalSpy spy(&pipeline, &WaveformPipeline::Finished);

  // Start() asserts QThread::currentThread() != qApp->thread(), so drive it from a dedicated worker thread, mirroring MoodbarLoader.
  QThread worker_thread;
  pipeline.moveToThread(&worker_thread);
  worker_thread.start();

  QMetaObject::invokeMethod(&pipeline, &WaveformPipeline::Start, Qt::QueuedConnection);

  const bool finished = spy.wait(10000);
  worker_thread.quit();
  worker_thread.wait();
  ASSERT_TRUE(finished);

  EXPECT_EQ(spy.count(), 1);
  EXPECT_TRUE(pipeline.success());

  const QByteArray data = pipeline.data();
  EXPECT_GT(data.size(), 16);
  EXPECT_EQ(data.left(4), QByteArray("SWVF"));

}

// Regression test: a request for a pipeline which finished before the request connected to Finished never got the result.
TEST(WaveformPipelineTest, NotifyFinishedCallsBackOnce) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  WaveformPipeline pipeline(url);
  QSignalSpy spy(&pipeline, &WaveformPipeline::Finished);

  QObject context;
  int calls_before = 0;
  int calls_after = 0;
  pipeline.NotifyFinished(&context, [&calls_before]() { ++calls_before; });

  QThread worker_thread;
  pipeline.moveToThread(&worker_thread);
  worker_thread.start();

  QMetaObject::invokeMethod(&pipeline, &WaveformPipeline::Start, Qt::QueuedConnection);

  const bool finished = spy.wait(10000);
  worker_thread.quit();
  worker_thread.wait();
  ASSERT_TRUE(finished);

  // Registering after the pipeline finished still calls back.
  pipeline.NotifyFinished(&context, [&calls_after]() { ++calls_after; });
  QCoreApplication::processEvents();
  QCoreApplication::processEvents();

  EXPECT_EQ(1, calls_before);
  EXPECT_EQ(1, calls_after);

}

// Regression test: loading an AIFF file sometimes stopped, usually without an error, so the pipeline never finished.
TEST(WaveformPipelineTest, FinishesWhenLoadingStops) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  const auto create_data = [&url]() {
    WaveformPipeline pipeline(url);
    QSignalSpy spy(&pipeline, &WaveformPipeline::Finished);
    QThread worker_thread;
    pipeline.moveToThread(&worker_thread);
    worker_thread.start();
    QMetaObject::invokeMethod(&pipeline, &WaveformPipeline::Start, Qt::QueuedConnection);
    const bool finished = spy.wait(10000);
    QMetaObject::invokeMethod(&pipeline, &WaveformPipeline::Shutdown, Qt::BlockingQueuedConnection);
    worker_thread.quit();
    worker_thread.wait();
    EXPECT_TRUE(finished);
    EXPECT_TRUE(pipeline.success());
    return pipeline.data();
  };

  const QByteArray expected_data = create_data();
  ASSERT_FALSE(expected_data.isEmpty());

  // The audio is dropped until the pipeline is flushed by a seek, or started again when the file ends.
  for (const bool drop_eos : { true, false }) {
    const WavParserStaller staller(drop_eos);
    EXPECT_EQ(expected_data, create_data());
    EXPECT_EQ(1, staller.stalled());
  }

}

}  // namespace
