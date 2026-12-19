// ghwor - the game's threads wait without spinning.
//
// Three loops of the game wait by checking a condition again and again, which on the console costs a
// hardware thread each and nothing else. Here each one kept a core at 100 % (5.51 cores at the main menu before
// this, measured with recomp-tools' threadcpu.ps1; the same loops as GH5's, GH Van Halen's and GH Metallica's, each
// found here by a function matcher over GH5's and this game's instruction indexes and checked side by side):
// - The job system's three workers (sub_825FF2B8 -> sub_82646D80): while the job queue is empty
//   (sub_825FF208), they call WaitForSingleObject(event, 0) on the event the game pulses when it queues a job,
//   a check that returns at once.
// - The main thread (sub_8242C450), at the start of each frame: while (sub_825528E0(0x82A81CF8) != 0) {},
//   a getter of the object's field 136 (GH5's 128), without a pause; and before it (sub_8242AD60 -> sub_8242ABE8)
//   while (frames[24] == frames[20]) {} on 0x829BB2F0, until the render thread has finished a frame (it counts
//   them in sub_8242ACE0). In the menus the render thread is ahead and this wait is short; in a song it is not.
// - The render thread (sub_824333F8 -> sub_82433138 -> sub_823D9778 -> sub_825840F0, the frame's
//   presentation), waiting for the vertical blank twice per frame: until the counter sub_8239FDC0 returns
//   (0x8298C1F0) reaches the next value, and until sub_8239FDD0's (0x8298C1E0) reaches the frame's last one;
//   the counters are advanced by the game's vertical blank interrupt.
// The hooks in ghwor_functions.toml leave each loop as it is and slow its checks down: a wait first
// spins briefly (short waits are unchanged), and then the thread sleeps in short slices between checks.
//
// Sleeping in slices still woke each waiting thread thousands of times a second, and each wake costs the kernel a
// timer and a context switch: in a song the waiting threads spent more time in the kernel than in the game. So the
// waits that can are smarter (GH Metallica's docs/technical/fixes-from-gh-metallica.md):
// - A job worker with an empty queue blocks on the job event itself, which the game pulses (NtPulseEvent) when it
//   queues a job: it wakes at once for a job instead of within a slice, and otherwise once a millisecond. The event is
//   a manual-reset one, so each pulse woke every waiting worker for one job; the job queue's pulse now wakes one
//   (2026-11-08, as GH Metallica's).
// - The main thread waiting for a group of jobs to finish (sub_82551028: while (queued + running != 0) run the
//   group's jobs, sub_82646D80) took the queue's critical section again and again while the workers ran them, the
//   lock they need to finish: between its passes it now watches the counts without the lock.
// - The render thread sleeps in one go until shortly before the vertical blank it waits for, which comes at the video
//   mode's refresh rate (1/60 s by default). Then it blocks on an event the game's two callbacks set when they
//   advance the counters (hooks right after each advance): it wakes some tens of microseconds after the counter, not
//   up to half a millisecond after (a slice of a high resolution timer), and a variable refresh rate display shows
//   each frame as regularly as the vertical blanks come (GH Metallica's, 2026-11-04).
//
// The D3D library's waits for the GPU (six loops: sub_822DB150, sub_822DB1E8, sub_822DB898 the fences, sub_822E5E10
// in the present, sub_822E78B8, sub_822E72A8; each fills a record with sub_822D5C50 and calls sub_822D5D60 for every
// check, a delay of 32 db16cyc and a hang check) spun too, like Kameo's, GRAW's and POTCAWE's: rarely at 60 FPS, but
// at 120 the render thread spent half its time in the present's (measured in GH Van Halen in a song with
// NativeXRenderer: 47 % of its samples there). They spin and sleep in slices like the loops above.

#include "settings.h"
#include <rex/ppc/context.h>
#include <rex/kernel/object/event_object.h>
#include <rex/kernel/object/kernel_thread.h>
#include <rex/kernel/object/object_table.h>
#include <rex/kernel/title_runtime.h>
#include <rex/platform/sync.h>
#include <rex/platform/thread.h>

#include <immintrin.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <memory>
#endif


namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

// A check that comes more than this long after the previous one on the same thread starts a new wait: the loop
// did other work in between (or the thread went on with something else and came back).
constexpr auto kNewWaitGap = std::chrono::milliseconds(1);

struct WaitState {
  Clock::time_point start;
  Clock::time_point last;
};

bool Smart() { return ghwor::GetSettings().wait_smart.Get() && ghwor::GetSettings().wait_sleep_us.Get() > 0; }

uint8_t* GuestBase() {
  rex::kernel::TitleRuntime* runtime = REX_RUNTIME();
  return runtime ? runtime->GetMembase().GetBase() : nullptr;
}

// When the title ends the game makes no more progress, and a thread waiting here, mostly asleep or spinning in host
// code, cannot be stopped from outside (the SDK redirects only a thread in recompiled code): it asks itself, and leaves
// as the SDK stops a guest thread (TBRBRecomp's src/gpu_wait.cpp and src/audio_barrier.cpp).
void StopIfPending() {
  if (rex::kernel::KernelThread::IsStopPending()) {
    rex::kernel::KernelThread::CheckStop();
  }
}

uint32_t LoadWord(const uint8_t* base, uint32_t address) {
  uint32_t value;
  std::memcpy(&value, base + address, 4);
  return __builtin_bswap32(value);
}

// One check of a wait whose condition is still false.
void SpinOrSleep(WaitState& state) {
  StopIfPending();
  const int32_t sleep_us = ghwor::GetSettings().wait_sleep_us.Get();
  if (sleep_us <= 0) {
    return;
  }
  const Clock::time_point now = Clock::now();
  if (now - state.last > kNewWaitGap) {
    state.start = now;
  }
  state.last = now;
  const int32_t spin_us = std::max(0, ghwor::GetSettings().wait_spin_us.Get());
  if (now - state.start < std::chrono::microseconds(spin_us)) {
    _mm_pause();
    return;
  }
  // On the timer alone (the old SDK's PreciseSleep): SleepFor would spin its last 250 us.
  rex::platform::SleepOnTimer(std::chrono::microseconds(sleep_us));
  state.last = Clock::now();
}

thread_local WaitState t_job_wait;
thread_local WaitState t_frame_wait;
thread_local WaitState t_render_wait;
thread_local WaitState t_vblank_wait;
thread_local WaitState t_gpu_wait;

// The job queue's event: sub_825FF208 loads its handle with lwz r3,-7012(r29), r29 = 0x82A80000.
constexpr uint32_t kJobEventHandle = 0x82A7E49C;
// The longest a worker blocks on it: a pulse that comes between its check of the queue and its wait is missed,
// and the job then waits this long for it (or the main thread, waiting for its group, runs it itself).
constexpr auto kJobEventTimeout = 1ms;

#ifdef _WIN32
struct JobWait {
  HANDLE timer = nullptr;  // high resolution: a plain wait's timeout has the system timer's 15.6 ms steps
  int immediate = 0;       // waits the event ended at once in a row
  ~JobWait() {
    if (timer) {
      CloseHandle(timer);
    }
  }
};
thread_local JobWait t_job_event;

// The workers' wake-up when ghwor_job_wake_one is on: auto-reset, so each job queued releases one waiting worker, and a
// job queued while none is waiting yet (between its check of the queue and its wait) leaves it set for the next one to
// wait, where the game's pulse was lost then.
HANDLE JobWakeEvent() {
  static const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  return event;
}

void SetJobWakeEvent() { SetEvent(JobWakeEvent()); }

// Blocks until the game pulses the job event or kJobEventTimeout passes. False if it cannot (the caller sleeps a
// slice instead), or now and then when the event stays signaled, which would end every wait at once.
bool WaitForJob(JobWait& state) {
  rex::kernel::TitleRuntime* runtime = REX_RUNTIME();
  uint8_t* base = GuestBase();
  if (!runtime || !base) {
    return false;
  }
  if (state.immediate >= 8) {
    state.immediate = 0;
    return false;
  }
  // The event's host event (EventObject::event; the pin keeps the object alive through the wait).
  auto event = runtime->GetObjectTable().Get<rex::kernel::EventObject>(LoadWord(base, kJobEventHandle));
  rex::platform::Event* wait = event ? event->event.get() : nullptr;
  if (!wait) {
    return false;
  }
  if (!state.timer) {
    state.timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!state.timer) {
      return false;
    }
  }
  LARGE_INTEGER due;
  due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(kJobEventTimeout).count() / 100;
  if (!SetWaitableTimerEx(state.timer, &due, 0, nullptr, nullptr, nullptr, 0)) {
    return false;
  }
  // The game's event still ends the wait: its own pulse with ghwor_job_wake_one off, and its NtSetEvent when the job
  // system shuts down.
  HANDLE handles[3] = {static_cast<HANDLE>(wait->GetNativeHandle()), state.timer, JobWakeEvent()};
  const DWORD count = handles[2] ? 3 : 2;
  const Clock::time_point start = Clock::now();
  const DWORD result = WaitForMultipleObjects(count, handles, FALSE, INFINITE);
  if (result == WAIT_OBJECT_0 && Clock::now() - start < 5us) {
    ++state.immediate;
  } else {
    state.immediate = 0;
  }
  return result >= WAIT_OBJECT_0 && result < WAIT_OBJECT_0 + count;
}
#else  // POSIX: the SDK's portable events (rex/platform/sync.h), whose waits take a timeout of their own.

struct JobWait {
  int immediate = 0;  // waits the event ended at once in a row
};
thread_local JobWait t_job_event;

// As the Windows one above: auto-reset, each job queued releases one waiting worker.
rex::platform::Event* JobWakeEvent() {
  static const std::unique_ptr<rex::platform::Event> event = rex::platform::Event::CreateAutoResetEvent(false);
  return event.get();
}

void SetJobWakeEvent() { JobWakeEvent()->Set(); }

// As the Windows one above, with the wait's own timeout in place of the high resolution timer.
bool WaitForJob(JobWait& state) {
  rex::kernel::TitleRuntime* runtime = REX_RUNTIME();
  uint8_t* base = GuestBase();
  if (!runtime || !base) {
    return false;
  }
  if (state.immediate >= 8) {
    state.immediate = 0;
    return false;
  }
  auto event = runtime->GetObjectTable().Get<rex::kernel::EventObject>(LoadWord(base, kJobEventHandle));
  rex::platform::Event* wait = event ? event->event.get() : nullptr;
  if (!wait) {
    return false;
  }
  rex::platform::WaitHandle* handles[2] = {wait, JobWakeEvent()};
  const size_t count = handles[1] ? 2 : 1;
  const Clock::time_point start = Clock::now();
  const auto [result, index] = rex::platform::WaitAny(
      handles, count, false, std::chrono::duration_cast<std::chrono::milliseconds>(kJobEventTimeout));
  if (result == rex::platform::WaitResult::kSuccess && index == 0 && Clock::now() - start < 5us) {
    ++state.immediate;
  } else {
    state.immediate = 0;
  }
  return result == rex::platform::WaitResult::kSuccess || result == rex::platform::WaitResult::kTimeout;
}
#endif

// A vertical blank counter's last advance seen while the render thread was checking it closely, the anchor of
// when the next ones come: the SDK's vblank thread advances it once a period (VblankPeriod), within a millisecond
// (it checks the time every millisecond). The first version took 1/60 s for any rate: at 120 Hz it slept through
// every other vblank (about 67 FPS), and with the counter far past a stale anchor it slept for seconds.
struct Vblank {
  uint64_t value = 0;
  Clock::time_point checked;   // the previous check
  uint64_t anchor_value = 0;   // 0: no anchor yet
  Clock::time_point anchor_time;
  WaitState wait;
};
thread_local Vblank t_vblank[2];

// Set by the game's callbacks right after they advance the counters: 0 the swap counter (0x8298C1F0, sub_8239FB98),
// 1 the vertical blank counter (0x8298C1E0, sub_8239FB20). Auto-reset: a waiter that finds one set from an earlier
// advance checks its counter again and blocks again.
#ifdef _WIN32
HANDLE g_counter_event[2] = {CreateEventW(nullptr, FALSE, FALSE, nullptr), CreateEventW(nullptr, FALSE, FALSE, nullptr)};
void SetCounterEvent(int index) { SetEvent(g_counter_event[index]); }
void WaitCounterEvent(int index, DWORD timeout_ms) { WaitForSingleObject(g_counter_event[index], timeout_ms); }
#else
std::unique_ptr<rex::platform::Event> g_counter_event[2] = {rex::platform::Event::CreateAutoResetEvent(false),
                                                            rex::platform::Event::CreateAutoResetEvent(false)};
void SetCounterEvent(int index) { g_counter_event[index]->Set(); }
void WaitCounterEvent(int index, uint32_t timeout_ms) {
  rex::platform::Wait(g_counter_event[index].get(), false, std::chrono::milliseconds(timeout_ms));
}
#endif
std::atomic<bool> g_counter_signaled[2];

void SignalCounter(int index) {
  g_counter_signaled[index].store(true, std::memory_order_relaxed);
  SetCounterEvent(index);
}

// How long before the expected advance the long sleep ends, for the vblank thread's millisecond and the sleep's
// own lateness; checked in slices from there.
constexpr auto kVblankMargin = 2ms;

// The vertical blank's period as the SDK's vblank thread keeps it: with vsync 1 / gpu.vblank_rate, or 1 /
// ui.video_mode_refresh_rate when it is 0 (60 Hz by default; SDK 0.13 takes a higher frame rate in gpu.vblank_rate,
// src/framerate.cpp), or none without vsync (a vblank every millisecond: nothing to predict). Read once a second.
std::chrono::nanoseconds VblankPeriod() {
  thread_local std::chrono::nanoseconds period{0};
  thread_local Clock::time_point read;
  const Clock::time_point now = Clock::now();
  if (read == Clock::time_point{} || now - read > 1s) {
    read = now;
    const double vblank = ghwor::SettingValue<double>("gpu.vblank_rate", 0.0);
    const double hz = std::clamp(vblank > 0.0 ? vblank : ghwor::SettingValue<double>("ui.video_mode_refresh_rate", 0.0),
                                 24.0, 1000.0);
    period = ghwor::SettingValue<bool>("gpu.vsync", false) ? std::chrono::nanoseconds(int64_t(1e9 / hz)) : std::chrono::nanoseconds(0);
  }
  return period;
}

void VblankWait(Vblank& state, int index, uint64_t counter, uint64_t target) {
  StopIfPending();
  const Clock::time_point now = Clock::now();
  if (counter != state.value) {
    // An advance seen within a slice of the previous check is a good anchor; one found after other work is not
    // (it may have come long before).
    if (now - state.checked < 500us) {
      state.anchor_value = counter;
      state.anchor_time = now;
    }
    state.value = counter;
  }
  state.checked = now;
  if (counter >= target) {
    return;
  }
  // Once the callback's hook has signaled the counter: until its next advance (a few milliseconds at most; the timeout
  // only in case an advance came some other way).
  if (Smart() && g_counter_event[index] && g_counter_signaled[index].load(std::memory_order_relaxed)) {
    WaitCounterEvent(index, 4);
    state.checked = state.wait.last = Clock::now();
    return;
  }
  // Predicted only from a recent anchor a few vblanks before the target: one found long ago, or with the counter far
  // ahead of it, says nothing about the next advance. And never more than a period in one sleep.
  const std::chrono::nanoseconds period = Smart() ? VblankPeriod() : std::chrono::nanoseconds(0);
  if (period.count() > 0 && state.anchor_value && target > state.anchor_value &&
      target - state.anchor_value <= 4 && now - state.anchor_time < 8 * period) {
    const Clock::time_point due = state.anchor_time + int64_t(target - state.anchor_value) * period;
    // Above 250 Hz the margin and the least sleep shrink with the period, or no sleep would ever be predicted.
    const auto margin = std::min<std::chrono::nanoseconds>(kVblankMargin, period / 2);
    const auto sleep = std::min<std::chrono::nanoseconds>(due - now - margin, period);
    if (sleep > std::min<std::chrono::nanoseconds>(1ms, period / 4)) {
      rex::platform::SleepOnTimer(std::chrono::duration_cast<std::chrono::microseconds>(sleep));
      state.checked = state.wait.last = Clock::now();
      return;
    }
  }
  SpinOrSleep(state.wait);
  state.checked = Clock::now();
}

}  // namespace

// [[midasm_hook]] 0x825FF264 (sub_825FF208, a job worker with an empty queue): before "li r4,0" and the
// WaitForSingleObject(event, 0) that follows, once per check of the queue.
void GHWoRJobWaitHook() {
  StopIfPending();
  if (Smart() && WaitForJob(t_job_event)) {
    return;
  }
  SpinOrSleep(t_job_wait);
}

// [[midasm_hook]] 0x82550CA0 (sub_82550CA0, return_on_true: the job event's pulse, sub_826C31D8 = PulseEvent on the
// manual-reset event at 0x82A7E49C; GH Metallica's sub_822BA9C0). The job queue pulses it when a worker waits: every
// waiting worker woke for each job, saw the queue not empty (it reads it without the lock) and ran for the lock, and
// all but one found the job taken and slept again. Here one waiting worker is woken.
bool GHWoRJobPulseHook() {
  if (!Smart() || !ghwor::GetSettings().job_wake_one.Get() || !JobWakeEvent()) {
    return false;
  }
  SetJobWakeEvent();
  return true;
}

// [[midasm_hook]] 0x825510C4 (sub_82551028, the main thread waiting for a job group: while the sum of the group's
// two counts is not 0, sub_82646D80 runs its queued jobs): after a pass, r31 and r30 = the counts' addresses (every
// group, -1: +248 of the job system 0x8286B210, the count its workers test for queued jobs, and +252; a group: its
// entry and +28 of it). GH Van Halen's kept one count per group. While the workers run the jobs, the counts are
// watched without the queue's critical section, for up to 20 us or until one changes; then the next pass.
void GHWoRJobGroupWaitHook(PPCRegister& r31, PPCRegister& r30) {
  uint8_t* base = GuestBase();
  if (!base || !Smart()) {
    return;
  }
  const uint32_t first_address = r31.u32;
  const uint32_t second_address = r30.u32;
  const uint32_t first = LoadWord(base, first_address);
  const uint32_t second = LoadWord(base, second_address);
  if (first + second == 0) {
    return;
  }
  StopIfPending();
  const Clock::time_point start = Clock::now();
  while (LoadWord(base, first_address) == first && LoadWord(base, second_address) == second &&
         Clock::now() - start < 20us) {
    _mm_pause();
  }
}

// [[midasm_hook]] 0x8242C51C (sub_8242C450, the main thread's frame): before "cmplwi cr6,r3,0", r3 = the
// field the loop waits on (0 = go on).
void GHWoRFrameWaitHook(PPCRegister& r3) {
  if (r3.u32 != 0) {
    SpinOrSleep(t_frame_wait);
  }
}

// [[midasm_hook]] 0x8242AC1C (sub_8242ABE8, the main thread waiting for the render thread): before
// "cmplw cr6,r11,r10", r11 and r10 = the frame counters (go on once they differ).
void GHWoRRenderWaitHook(PPCRegister& r11, PPCRegister& r10) {
  if (r11.u32 == r10.u32) {
    SpinOrSleep(t_render_wait);
  }
}

// [[midasm_hook]] 0x825841B0 (sub_825840F0, the render thread presenting a frame): before "cmpld cr6,r3,r11",
// r3 = the vertical blank counter 0x8298C1F0 just read and r11 the value it waits for (go on once r3 reaches it).
void GHWoRVblankWaitHook(PPCRegister& r3, PPCRegister& r11) { VblankWait(t_vblank[0], 0, r3.u64, r11.u64); }

// [[midasm_hook]] 0x825842F8 (sub_825840F0): before "cmpld cr6,r3,r30", r3 = the counter 0x8298C1E0 and r30 the
// frame's last vertical blank.
void GHWoRVblankWait2Hook(PPCRegister& r3, PPCRegister& r30) { VblankWait(t_vblank[1], 1, r3.u64, r30.u64); }

// [[midasm_hook]] 0x8239FBD8 (sub_8239FB98, the swap callback): after "std r10,584(r11)", the swap counter's
// (0x8298C1F0) advance.
void GHWoRSwapSignalHook() { SignalCounter(0); }

// [[midasm_hook]] 0x8239FB80 (sub_8239FB20, the vertical blank callback): after "std r5,568(r11)", the vertical blank
// counter's (0x8298C1E0) advance.
void GHWoRVblankSignalHook() { SignalCounter(1); }

// [[midasm_hook]] at the entry of sub_822D5D60: a check of a D3D wait for the GPU whose condition is still false.
void GHWoRGpuWaitHook() { SpinOrSleep(t_gpu_wait); }
