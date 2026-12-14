/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "sysdeps.h"
#include "peripheral_clock.h"
#include "hardware.h"
#include "cpu_emulation.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <thread>

namespace {
using Clock = std::chrono::steady_clock;
constexpr auto never = std::numeric_limits<std::uint64_t>::max();
std::uint64_t host_time(void *)
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now().time_since_epoch()).count();
}
PeripheralClockSource clock_source = host_time;
void *clock_opaque;
std::uint64_t origin = 0, elapsed = 0, source_base = 0;
std::uint64_t service_time = 0, last_service_time = 0;
bool initialized = false, servicing = false;
std::mutex wake_mutex;
std::condition_variable wake_condition;
std::thread wake_thread;
Clock::time_point wake_deadline = Clock::time_point::max();
std::uint64_t wake_generation = 0;
bool stopping = false;
std::uint64_t scheduled_guest_deadline = never;
std::atomic<bool> schedule_valid{false};
bool cleanup_registered = false;

void schedule_wakeup(std::uint64_t deadline, std::uint64_t now)
{
    if (schedule_valid.load(std::memory_order_acquire) && scheduled_guest_deadline > now &&
        (scheduled_guest_deadline == deadline ||
         (deadline != never && scheduled_guest_deadline <= deadline)))
        return;
    scheduled_guest_deadline = deadline;
    auto host_deadline = deadline == never || clock_source != host_time ?
        Clock::time_point::max() : Clock::time_point(std::chrono::duration_cast<Clock::duration>(
        std::chrono::nanoseconds(origin + (deadline > source_base ? deadline - source_base : 0))));
    if (deadline != never && clock_source == host_time) {
        const auto current = Clock::now();
        if (host_deadline <= current) {
            const auto delay = deadline > now ? deadline - now : 0;
            host_deadline = current + std::chrono::duration_cast<Clock::duration>(
                std::chrono::nanoseconds(delay));
        }
    }
    std::lock_guard<std::mutex> lock(wake_mutex);
    schedule_valid.store(true, std::memory_order_release);
    wake_deadline = host_deadline;
    ++wake_generation;
    wake_condition.notify_one();
}

void wake_loop()
{
    std::unique_lock<std::mutex> lock(wake_mutex);
    while (!stopping) {
        const auto generation = wake_generation;
        if (wake_deadline == Clock::time_point::max()) {
            wake_condition.wait(lock, [&] { return stopping || generation != wake_generation; });
        } else if (!wake_condition.wait_until(lock, wake_deadline,
                   [&] { return stopping || generation != wake_generation; })) {
            wake_deadline = Clock::time_point::max();
            schedule_valid.store(false, std::memory_order_release);
            lock.unlock();
            TriggerInternalIRQ();
            lock.lock();
        }
    }
}
}

unsigned peripheral_instruction_budget = 64;

/* When the CPU thread has been held up (a slow host display update, for
   instance), the devices are behind by several timer periods. Advancing them
   in one go would merge each timer's interrupts into one, and a sequencer
   timed by them would lose time. The clock instead stops before a timer runs
   out again while the CPU has not finished with its last interrupt, and goes
   on when it has, so the interrupts come late but none is lost. It falls
   behind the host by at most max_catch_up_ns. If the CPU has not taken the
   interrupt after max_hold_ns of host time, the guest is keeping it masked:
   the clock stops holding back until the CPU takes an MFP interrupt again,
   and the guest loses interrupts as on the real machine. */
static constexpr std::uint64_t max_catch_up_ns = 50000000;
static constexpr std::uint64_t max_hold_ns = 500000;
static bool lagging = false, waiting_for_cpu = false, hold_refused = false;
static std::uint64_t held_at = never, held_since = 0;

bool peripheral_clock_lagging()
{
    return lagging;
}

void peripheral_clock_interrupt_taken()
{
    hold_refused = false;
    if (lagging)
        TriggerInternalIRQ();
}

static std::uint64_t source_time_ns()
{
    if (servicing)
        return service_time;
    const auto sample = clock_source(clock_opaque);
    if (!initialized) {
        origin = sample;
        initialized = true;
    }
    if (sample >= origin)
        elapsed = std::max(elapsed, source_base + sample - origin);
    return elapsed;
}

std::uint64_t peripheral_clock_now_ns()
{
    return servicing ? service_time : last_service_time;
}

std::uint64_t peripheral_clock_last_event_ns()
{
    return servicing ? service_time : last_service_time;
}

std::uint64_t peripheral_clock_event_time_ns()
{
    if (servicing) return service_time;
    peripheral_clock_service();
    return last_service_time;
}

void peripheral_clock_reset()
{
    origin = clock_source(clock_opaque);
    source_base = elapsed = 0;
    service_time = last_service_time = 0;
    initialized = true;
    lagging = waiting_for_cpu = hold_refused = false;
    held_at = never;
    peripheral_instruction_budget = 64;
    schedule_valid.store(false, std::memory_order_release);
    schedule_wakeup(never, 0);
}

void peripheral_clock_set_source(PeripheralClockSource source, void *opaque)
{
    const auto now = peripheral_clock_now_ns();
    clock_source = source ? source : host_time;
    clock_opaque = opaque;
    origin = clock_source(clock_opaque);
    source_base = elapsed = now;
    initialized = true;
    lagging = waiting_for_cpu = hold_refused = false;
    held_at = never;
    schedule_valid.store(false, std::memory_order_release);
    schedule_wakeup(never, now);
}

namespace {
std::uint64_t next_device_deadline()
{
    auto deadline = never;
    if (auto *device = getMFP()) deadline = std::min(deadline, device->next_deadline_ns());
    if (auto *device = getMIDI()) deadline = std::min(deadline, device->next_deadline_ns());
    if (auto *device = getDSP()) deadline = std::min(deadline, device->next_deadline_ns());
    if (auto *device = getCROSSBAR()) deadline = std::min(deadline, device->next_deadline_ns());
    return deadline;
}
}

void peripheral_clock_service()
{
    if (servicing)
        return;
    waiting_for_cpu = false;
    const auto target = source_time_ns();
    auto *midi = getMIDI();
    const bool live_receive = midi && midi->live_portmidi_input();
    auto *dma = getAUDIODMA();
    const bool bounded = clock_source == host_time &&
        (!live_receive || (dma && (dma->playback_active() || dma->recording_active())));
    const auto started_at = bounded ? Clock::now() : Clock::time_point{};
    const auto yield_at = started_at + std::chrono::milliseconds(1);
    const auto initial_time = last_service_time;
    if (midi) midi->poll_host(live_receive ? target : last_service_time);
    servicing = true;
    for (;;) {
        service_time = std::max(last_service_time, std::min(target, next_device_deadline()));
        bool hold = false;
        if (clock_source == host_time && !hold_refused && target - last_service_time <= max_catch_up_ns && getMFP()) {
            const auto busy = getMFP()->busy_timer_deadline_ns();
            if (busy <= service_time) {
                const auto at = std::max(last_service_time, busy - 1);
                const auto host_now = host_time(nullptr);
                if (at != held_at) {
                    held_at = at;
                    held_since = host_now;
                }
                if (host_now - held_since <= max_hold_ns) {
                    service_time = at;
                    hold = true;
                } else {
                    hold_refused = true;
                }
            }
        }
        if (getCROSSBAR()) getCROSSBAR()->service(service_time);
        if (getMFP()) getMFP()->service(service_time);
        if (getMIDI()) getMIDI()->service(service_time, false);
        if (getDSP()) getDSP()->service(service_time);
        last_service_time = service_time;
        if (hold) {
            waiting_for_cpu = true;
            break;
        }
        if (service_time >= target)
            break;
        if (bounded) {
            const auto current = Clock::now();
            const auto advanced = service_time - initial_time;
            const auto spent = std::chrono::duration_cast<std::chrono::nanoseconds>(
                current - started_at).count();
            if (current >= yield_at || (advanced >= 32000 &&
                spent >= 0 && static_cast<std::uint64_t>(spent) >= advanced))
                break;
        }
    }
    servicing = false;
    lagging = last_service_time < target;
    peripheral_clock_reschedule();
}

void peripheral_clock_reschedule()
{
    if (servicing) return;
    const auto now = last_service_time;
    auto deadline = never;
    if (auto *device = getMFP()) deadline = std::min(deadline, device->next_deadline_ns());
    if (auto *device = getMIDI()) deadline = std::min(deadline, device->next_deadline_ns());
    if (auto *device = getDSP()) deadline = std::min(deadline, device->next_deadline_ns());
    if (auto *device = getCROSSBAR()) {
        const auto batch = now + std::min<std::uint64_t>(500000, never - now);
        deadline = std::min(deadline, std::max(batch, device->next_deadline_ns()));
    }
    /* The CPU taking the interrupt or ending it resumes the clock (see
       MFP::doInterrupt and MFP::handleWrite); until then look again now and
       then, not at every instruction. */
    if (waiting_for_cpu)
        deadline = std::max(deadline, now + 200000);
    schedule_wakeup(deadline, now);
}

void peripheral_clock_start()
{
    if (wake_thread.joinable())
        return;
    {
        std::lock_guard<std::mutex> lock(wake_mutex);
        stopping = false;
    }
    wake_thread = std::thread(wake_loop);
    if (!cleanup_registered) {
        std::atexit(peripheral_clock_shutdown);
        cleanup_registered = true;
    }
    peripheral_clock_service();
}

void peripheral_clock_shutdown()
{
    {
        std::lock_guard<std::mutex> lock(wake_mutex);
        stopping = true;
        wake_condition.notify_one();
    }
    if (wake_thread.joinable())
        wake_thread.join();
}
