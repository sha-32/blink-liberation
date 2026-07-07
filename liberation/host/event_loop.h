// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_EVENT_LOOP_H_
#define LIBERATION_HOST_EVENT_LOOP_H_

#include <memory>

#include "base/memory/scoped_refptr.h"

namespace base {
class RunLoop;
class SingleThreadTaskRunner;
namespace sequence_manager {
class SequenceManager;
}
}  // namespace base

namespace blink {
namespace scheduler {
class WebThreadScheduler;
}
}  // namespace blink

namespace liberation {

// The host's main-thread task system. Owns Blink's real main-thread
// WebThreadScheduler (a MainThreadSchedulerImpl over a MessagePumpType::IO
// pump), which installs the thread's sequence manager and default task runner.
//
// This replaced the earlier bare base::SingleThreadTaskExecutor in Phase 4.13a:
// a main-frame WebView needs a real WebThreadScheduler for page/frame/agent
// scheduling (WebThreadScheduler::MainThreadScheduler() CHECK-fails without
// one), and RuntimeInit hands this scheduler to blink::Initialize(). Workers
// (Phases 4.10–4.12) carry their own schedulers and were happy with the bare
// executor; the main frame is the first thing that needs the real one.
//
// One instance per process; created during RuntimeInit() on the thread that
// becomes Blink's main thread. The IO pump lets net::URLRequest socket I/O run
// on this thread (net DCHECKs an IO pump in SocketPosix::Connect).
class EventLoop {
 public:
  EventLoop();
  EventLoop(const EventLoop&) = delete;
  EventLoop& operator=(const EventLoop&) = delete;
  ~EventLoop();

  // The Blink main-thread scheduler. Handed to blink::Initialize() by
  // RuntimeInit; outlives the engine, so it is never shut down here.
  blink::scheduler::WebThreadScheduler* scheduler() { return scheduler_.get(); }

  // Task runner for the main thread.
  scoped_refptr<base::SingleThreadTaskRunner> task_runner() const;

  // Runs until Quit() is called. Must be called on the construction thread.
  void Run();
  void Quit();

 private:
  // Declared before scheduler_ so it outlives it: the scheduler is built via
  // CreateMainThreadSchedulerForTesting, which does NOT take ownership of the
  // SequenceManager.
  std::unique_ptr<base::sequence_manager::SequenceManager> sequence_manager_;
  std::unique_ptr<blink::scheduler::WebThreadScheduler> scheduler_;
  std::unique_ptr<base::RunLoop> run_loop_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_EVENT_LOOP_H_
