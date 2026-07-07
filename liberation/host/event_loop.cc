// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/event_loop.h"

#include <utility>

#include "base/message_loop/message_pump.h"
#include "base/message_loop/message_pump_type.h"
#include "base/run_loop.h"
#include "base/task/sequence_manager/sequence_manager.h"
#include "base/task/single_thread_task_runner.h"
#include "third_party/blink/public/platform/scheduler/web_thread_scheduler.h"

namespace liberation {

// The main thread must be MessagePumpType::IO-typed: the host runs
// net::URLRequest socket I/O on it (4.10d.2), and net DCHECKs
// CurrentIOThread in SocketPosix::Connect. But blink's stock
// WebThreadScheduler::CreateMainThreadScheduler() hardcodes the sequence
// manager to MessagePumpType::DEFAULT (a real renderer runs net off-thread, so
// its main thread is DEFAULT). So build an IO-typed SequenceManager ourselves
// and adopt it via CreateMainThreadSchedulerForTesting — giving one IO main
// thread that satisfies both Blink (a real MainThreadSchedulerImpl) and net.
// The "ForTesting" factory does not own the SequenceManager; we keep it.
EventLoop::EventLoop() {
  auto settings =
      base::sequence_manager::SequenceManager::Settings::Builder()
          .SetMessagePumpType(base::MessagePumpType::IO)
          .SetPrioritySettings(blink::scheduler::WebThreadScheduler::
                                   CreatePrioritySettingsForTesting())
          .SetShouldReportLockMetrics(true)
          .SetIsMainThread(true)
          .Build();
  sequence_manager_ =
      base::sequence_manager::CreateSequenceManagerOnCurrentThreadWithPump(
          base::MessagePump::Create(base::MessagePumpType::IO),
          std::move(settings));
  scheduler_ =
      blink::scheduler::WebThreadScheduler::CreateMainThreadSchedulerForTesting(
          sequence_manager_.get());
}

EventLoop::~EventLoop() = default;

scoped_refptr<base::SingleThreadTaskRunner> EventLoop::task_runner() const {
  return scheduler_->DeprecatedDefaultTaskRunner();
}

void EventLoop::Run() {
  run_loop_ = std::make_unique<base::RunLoop>();
  run_loop_->Run();
  run_loop_.reset();
}

void EventLoop::Quit() {
  if (run_loop_) {
    run_loop_->Quit();
  }
}

}  // namespace liberation
