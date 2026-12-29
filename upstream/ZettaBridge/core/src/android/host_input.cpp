#include "zb/host_input.h"

#include <cstring>

#include "zb/guest_memory.h"
#include "zb/input_hostcalls.h"
#include "zb/log.h"
#include "zb/runtime_report.h"

namespace zb {

namespace {

inline void* as_pointer(std::uint64_t value) {
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(value));
}

inline std::uint64_t from_pointer(const void* value) {
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(value));
}

// android/input.h and keycodes.h, which the host build does not have.
constexpr std::int32_t kTypeKey = 1;
constexpr std::int32_t kSourceKeyboard = 0x101;
constexpr std::int32_t kSourceGamepad = 0x401;

// The buttons of a gamepad, and the keys one may have besides.
bool is_gamepad_key(std::int32_t key) {
    return (key >= 19 && key <= 23)          // the d-pad
           || (key >= 96 && key <= 110)      // BUTTON_A to BUTTON_MODE
           || (key >= 188 && key <= 203)     // BUTTON_1 to BUTTON_16
           || key == 4 || key == 82;         // back, menu
}

}  // namespace

std::uint32_t HostInput::add_queue(void* queue) {
    if (queue == nullptr) return 0;
    return queues_.add(from_pointer(queue));
}

std::size_t HostInput::remove_queue(std::uint32_t handle) {
    const std::optional<std::uint64_t> value = queues_.remove(handle);
    if (!value) return 0;
    std::size_t outstanding = 0;
    std::vector<std::uint32_t> orphans;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& [event, owner] : live_events_) {
            if (owner == handle) orphans.push_back(event);
        }
        for (std::uint32_t event : orphans) live_events_.erase(event);
        outstanding = orphans.size();
    }
    for (std::uint32_t event : orphans) events_.remove(event);
    if (outstanding != 0) {
        log("input queue destroyed with %zu events the guest never finished", outstanding);
        runtime_report().note_jni_detail("input-events-dropped", std::to_string(outstanding), true);
        report_queue_state();
    }
    return outstanding;
}

void* HostInput::queue_for(std::uint32_t handle) const {
    const std::optional<std::uint64_t> value = queues_.get(handle);
    return value && *value != 0 ? as_pointer(*value) : nullptr;
}

const void* HostInput::live_event(std::uint32_t handle) const {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (live_events_.count(handle) == 0) return nullptr;
    }
    const std::optional<std::uint64_t> value = events_.get(handle);
    return value && *value != 0 ? as_pointer(*value) : nullptr;
}

void* HostInput::live_queue(std::uint32_t handle) const {
    return queue_for(handle);
}

void HostInput::report_queue_state() {
    std::size_t gotten;
    std::size_t pre_dispatched;
    std::size_t finished;
    std::size_t released;
    std::size_t outstanding;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        gotten = events_gotten_;
        pre_dispatched = events_pre_dispatched_;
        finished = events_finished_;
        released = events_released_;
        outstanding = live_events_.size();
    }
    runtime_report().note_jni_detail(
        "input-queue", "get=" + std::to_string(gotten) +
                           " pre-dispatched=" + std::to_string(pre_dispatched) +
                           " finish=" + std::to_string(finished) +
                           " release=" + std::to_string(released) +
                           " outstanding=" + std::to_string(outstanding), true);
}

std::optional<HostInput::Ready> HostInput::ready_on(std::uint64_t real_looper) {
    if (real_looper == 0) return std::nullopt;
    std::vector<std::pair<std::uint32_t, Attachment>> candidates;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& [handle, attachment] : attachments_) {
            if (attachment.real_looper == real_looper) candidates.emplace_back(handle, attachment);
        }
    }
    // The backend is asked outside the lock: it is the platform, and nothing guest-facing should
    // wait on this unit's own mutex.
    for (const auto& [handle, attachment] : candidates) {
        void* queue = queue_for(handle);
        if (queue == nullptr) continue;
        if (backend_.queue_has_events(queue) > 0) return Ready{attachment.ident, attachment.data};
    }
    return std::nullopt;
}

void HostInput::set_mouse_sink(MouseSink sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    mouse_sink_ = std::move(sink);
}

bool HostInput::take_mouse_event(const void* event) {
    MouseSink sink;
    std::vector<MouseAction> actions;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mouse_sink_ || !mouse_.translate(backend_, event, pointer_grabbed(), actions)) return false;
        if (mouse_events_++ == 0) log("input: a mouse, handed to the game's own mouse code");
        sink = mouse_sink_;
    }
    // Outside the lock: the sink runs guest code.
    for (const MouseAction& action : actions) sink(action);
    return true;
}

void HostInput::release_mouse_buttons() {
    MouseSink sink;
    std::vector<MouseAction> actions;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mouse_sink_) return;
        mouse_.release_buttons(actions);
        sink = mouse_sink_;
    }
    for (const MouseAction& action : actions) sink(action);
}

std::int32_t HostInput::source_of(const void* event) {
    const std::int32_t source = backend_.AInputEvent_getSource(event);
    // Android gives a key all the sources of its device, and some keyboards count as a gamepad too,
    // for a few extra buttons. Minecraft PE takes every key of a gamepad for one of its buttons, so
    // on such a keyboard no letter did anything.
    constexpr std::int32_t kBoth = kSourceKeyboard | kSourceGamepad;
    if ((source & kBoth) != kBoth || backend_.AInputEvent_getType(event) != kTypeKey) return source;
    if (is_gamepad_key(backend_.AKeyEvent_getKeyCode(event))) return source;
    return source & ~(kSourceGamepad & ~kSourceKeyboard);
}

bool HostInput::reject(const char* function, std::uint32_t handle) {
    std::uint64_t count;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        count = ++rejections_;
        if (first_rejection_.empty()) {
            first_rejection_ = std::string(function) + " handle " + std::to_string(handle);
            runtime_report().note_jni_detail("input-rejected", first_rejection_, true);
        }
    }
    // A guest that loops on a dead handle calls this millions of times a second; logging each one
    // flooded logcat until the whole log of the run was gone. The first few name their caller.
    if (count <= 20 || count % 100000 == 0) {
        GuestThread* thread = Process::current_thread();
        const std::uint32_t caller = thread != nullptr ? thread->regs()[14] : 0;
        log("input call %s rejected: handle %u is not live (rejection %llu, called from 0x%08x %s)", function,
            handle, static_cast<unsigned long long>(count), caller, Process::describe_guest_address(caller).c_str());
        // The first one also names the code addresses on the guest stack: a poor man's backtrace
        // that shows who handed the dead handle to the caller.
        if (count == 1 && thread != nullptr) {
            const std::uint32_t sp = thread->regs()[13];
            for (std::uint32_t i = 0; i < 64; ++i) {
                const std::uint8_t* word = runtime_.memory().host_ptr(sp + 4 * i, 4, kPageRead);
                if (word == nullptr) break;
                std::uint32_t value = 0;
                std::memcpy(&value, word, 4);
                const std::string where = Process::describe_guest_address(value);
                if (where != "?") log("  [sp+%u] 0x%08x %s", 4 * i, value, where.c_str());
            }
        }
    }
    return true;
}

bool HostInput::handle_host_call(std::uint32_t index, GuestThread& thread) {
    if (index < ZB_INPUT_HC_FIRST || index > ZB_INPUT_HC_LAST) return false;
    auto& regs = thread.regs();
    if (index == ZB_INPUT_HC_AInputEvent_getSource) {
        if (const void* event = live_event(regs[0])) {
            regs[0] = static_cast<std::uint32_t>(source_of(event));
            return true;
        }
    }
    switch (index) {
    case ZB_INPUT_HC_AInputQueue_hasEvents: {
        void* queue = live_queue(regs[0]);
        if (queue == nullptr) { const std::uint32_t dead = regs[0]; regs[0] = 0; return reject("AInputQueue_hasEvents", dead); }
        regs[0] = static_cast<std::uint32_t>(backend_.queue_has_events(queue));
        return true;
    }
    case ZB_INPUT_HC_AInputQueue_getEvent: {
        void* queue = live_queue(regs[0]);
        if (queue == nullptr) { const std::uint32_t dead = regs[0]; regs[0] = 0; return reject("AInputQueue_getEvent", dead); }
        // The guest gets the event as a handle written through its own pointer, which must be
        // writable before the backend is asked for an event we would then have to drop.
        std::uint8_t* out = runtime_.memory().host_ptr(regs[1], 4, kPageRead | kPageWrite);
        if (out == nullptr) {
            regs[0] = static_cast<std::uint32_t>(-1);
            return reject("AInputQueue_getEvent output", regs[1]);
        }
        if (take_button_release_request()) release_mouse_buttons();
        std::int32_t status = 0;
        void* event = backend_.queue_get_event(queue, status);
        while (event != nullptr && take_mouse_event(event)) {
            backend_.queue_finish_event(queue, event, 1);
            event = backend_.queue_get_event(queue, status);
        }
        std::uint32_t handle = 0;
        if (event != nullptr) {
            handle = events_.add(from_pointer(event));
            std::lock_guard<std::mutex> lock(mutex_);
            live_events_[handle] = regs[0];
            ++events_gotten_;
        }
        std::memcpy(out, &handle, sizeof handle);
        regs[0] = static_cast<std::uint32_t>(status);
        if (event != nullptr) report_queue_state();
        return true;
    }
    case ZB_INPUT_HC_AInputQueue_preDispatchEvent: {
        void* queue = live_queue(regs[0]);
        const void* event = live_event(regs[1]);
        if (queue == nullptr) { const std::uint32_t dead = regs[0]; regs[0] = 0; return reject("AInputQueue_preDispatchEvent", dead); }
        if (event == nullptr) { const std::uint32_t dead = regs[1]; regs[0] = 0; return reject("AInputQueue_preDispatchEvent event", dead); }
        const std::int32_t handled = backend_.queue_pre_dispatch(queue, const_cast<void*>(event));
        // A pre-dispatched event belongs to the framework now (the soft keyboard path): the guest
        // must not finish it, so its handle ends here.
        if (handled != 0) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                live_events_.erase(regs[1]);
                ++events_pre_dispatched_;
            }
            events_.remove(regs[1]);
            report_queue_state();
        }
        regs[0] = static_cast<std::uint32_t>(handled);
        return true;
    }
    case ZB_INPUT_HC_AInputQueue_finishEvent: {
        void* queue = live_queue(regs[0]);
        const void* event = live_event(regs[1]);
        if (queue == nullptr) { const std::uint32_t dead = regs[0]; regs[0] = 0; return reject("AInputQueue_finishEvent", dead); }
        if (event == nullptr) { const std::uint32_t dead = regs[1]; regs[0] = 0; return reject("AInputQueue_finishEvent event", dead); }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            live_events_.erase(regs[1]);
            ++events_finished_;
        }
        events_.remove(regs[1]);
        backend_.queue_finish_event(queue, const_cast<void*>(event), static_cast<std::int32_t>(regs[2]));
        report_queue_state();
        regs[0] = 0;
        return true;
    }
    case ZB_INPUT_HC_AInputEvent_release: {
        const void* event = live_event(regs[0]);
        if (event == nullptr) { const std::uint32_t dead = regs[0]; regs[0] = 0; return reject("AInputEvent_release", dead); }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            live_events_.erase(regs[0]);
            ++events_released_;
        }
        events_.remove(regs[0]);
        report_queue_state();
        regs[0] = 0;
        return true;
    }
    case ZB_INPUT_HC_AInputQueue_attachLooper: {
        void* queue = live_queue(regs[0]);
        if (queue == nullptr) { const std::uint32_t dead = regs[0]; regs[0] = 0; return reject("AInputQueue_attachLooper", dead); }
        // regs[1] is the guest's looper, regs[2] the ident, regs[3] the callback. `data` is the
        // fifth argument, and AAPCS passes a fifth argument on the stack, not in r4: r4 holds
        // whatever the caller kept there (Minecraft PE: its android_app*, which then came back
        // out of ALooper_pollAll as the poll source, and the game called its input handler as
        // the source's process function every frame). A host AInputQueue has no descriptor we
        // could poll, so this thread must first have a real Android looper; the queue then goes
        // to it and the guest's own poll picks it up.
        std::uint32_t data = 0;
        const std::uint8_t* stack = runtime_.memory().host_ptr(regs[13], 4, kPageRead);
        if (stack == nullptr) { const std::uint32_t dead = regs[13]; regs[0] = 0; return reject("AInputQueue_attachLooper data", dead); }
        std::memcpy(&data, stack, sizeof data);
        std::uint64_t real_looper = 0;
        const bool ready = real_looper_ ? real_looper_(thread, regs[1], real_looper) : false;
        if (!ready) {
            runtime_report().note_jni_detail("input-attach", "no real looper on this thread", true);
            log("AInputQueue_attachLooper: this thread has no real looper, so the queue will not "
                "deliver");
        }
        if (regs[3] != 0) {
            // The guest wants its own callback run by the looper. Unity's glue passes none and
            // polls for the ident instead, which is the path served here; a callback would need
            // the looper's nested re-entry and is recorded rather than silently ignored.
            runtime_report().note_jni_detail("input-attach", "guest callback is not served yet", true);
        }
        // The guest's data travels as an opaque value and comes back from the poll unchanged, so
        // the guest recognizes its own source. Nothing of the host crosses here.
        backend_.queue_attach_looper(queue, static_cast<std::int32_t>(regs[2]),
                                     reinterpret_cast<void*>(static_cast<std::uintptr_t>(data)), real_looper);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            attachments_[regs[0]] = Attachment{real_looper, static_cast<std::int32_t>(regs[2]), data};
        }
        char detail[160];
        std::snprintf(detail, sizeof detail, "ident %u looper 0x%08x owner-tid %d caller-tid %d%s",
                      regs[2], regs[1], looper_owner_ ? looper_owner_(regs[1]) : 0, thread.tid,
                      real_looper != 0 ? "" : " (no real looper)");
        runtime_report().note_jni_detail("input-attach", detail, true);
        regs[0] = 0;
        return true;
    }
    case ZB_INPUT_HC_AInputQueue_detachLooper: {
        void* queue = live_queue(regs[0]);
        if (queue == nullptr) { const std::uint32_t dead = regs[0]; regs[0] = 0; return reject("AInputQueue_detachLooper", dead); }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            attachments_.erase(regs[0]);
        }
        backend_.queue_detach_looper(queue);
        regs[0] = 0;
        return true;
    }
    // The JNI conversions hand a Java object to or from native code. A guest that asks for one
    // would receive a host jobject, which it cannot use; it is told there is none, which is what
    // a device without that API level answers.
    case ZB_INPUT_HC_AInputEvent_toJava:
    case ZB_INPUT_HC_AInputQueue_fromJava:
    case ZB_INPUT_HC_AKeyEvent_fromJava:
    case ZB_INPUT_HC_AMotionEvent_fromJava:
        runtime_report().note_jni_detail("input-unsupported", "JNI event conversion", false);
        regs[0] = 0;
        return true;

#include "gen/input_dispatch.inc"

    default:
        return false;
    }
}

}  // namespace zb
