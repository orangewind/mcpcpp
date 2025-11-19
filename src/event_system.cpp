#include "event_system.h"

#include <event2/util.h>

#include <atomic>
#include <memory>
#include <thread>
#include <type_traits>
#include <unordered_map>

namespace mcp {

namespace {

using EventMask = std::underlying_type_t<EventType>;

// Translate the internal EventType bitmask into libevent flags.
short toLibeventFlags(EventType events) {
    const EventMask mask = static_cast<EventMask>(events);
    short flags = 0;

    if (mask & static_cast<EventMask>(EventType::READ)) {
        flags |= EV_READ;
    }
    if (mask & static_cast<EventMask>(EventType::WRITE)) {
        flags |= EV_WRITE;
    }
    if (mask & static_cast<EventMask>(EventType::TIMEOUT)) {
        flags |= EV_TIMEOUT;
    }
    if (mask & static_cast<EventMask>(EventType::SIGNAL)) {
        flags |= EV_SIGNAL;
    }

    // Persist by default for I/O and signal watchers (backward compatible),
    // and also honor explicit PERSIST for any event (notably timers).
    if ((flags & (EV_READ | EV_WRITE | EV_SIGNAL)) ||
        (mask & static_cast<EventMask>(EventType::PERSIST))) {
        flags |= EV_PERSIST;
    }

    return flags;
}

std::once_flag& threadInitOnceFlag() {
    static std::once_flag flag;
    return flag;
}

void ensureLibeventThreadSupport() {
    std::call_once(threadInitOnceFlag(), []() {
#ifdef _WIN32
        evthread_use_windows_threads();
#else
        evthread_use_pthreads();
#endif
    });
}

// Convert a timeout in milliseconds to timeval.
// Returns pointer to tv when timeoutMs > 0, otherwise nullptr.
const timeval* toTimeval(long timeoutMs, timeval& tv) {
    if (timeoutMs <= 0) {
        return nullptr;
    }
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = static_cast<long>((timeoutMs % 1000) * 1000);
    return &tv;
}

} // namespace

struct EventSystem::Impl {
    struct EventData {
        int id{0};
        EventCallback callback;
        void* userArg{nullptr};
        EventSystem* owner{nullptr};
        std::unique_ptr<event, decltype(&event_free)> handle{nullptr, &event_free};
        short flags{0};
        bool persistent{false};

        static void eventCallbackAdapter(evutil_socket_t fd, short events, void* arg) {
            auto* data = static_cast<EventSystem::Impl::EventData*>(arg);
            if (!data) {
                return;
            }

            const bool persistent = data->persistent;
            EventSystem* owner = data->owner;
            const int id = data->id;
            EventCallback callback = data->callback;
            void* userArg = data->userArg;

            if (callback) {
                callback(static_cast<int>(fd), events, userArg);
            }

            if (!persistent && owner) {
                owner->removeEvent(id);
            }
        }
    };

    explicit Impl(bool threadEnabled)
        : enableThreadSupport(threadEnabled) {}

    ~Impl() {
        if (eventThread.joinable()) {
            eventThread.join();
        }
    }

    bool enableThreadSupport{false};
    std::atomic<int> nextEventId{1};
    std::unordered_map<int, std::unique_ptr<EventData>> events;
    std::thread eventThread;
};

EventSystem::EventSystem(bool enableThreadSupport)
    : impl_(std::make_unique<Impl>(enableThreadSupport)) {}

EventSystem::~EventSystem() {
    stop();

    std::unordered_map<int, std::unique_ptr<Impl::EventData>> events;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        events.swap(impl_->events);
    }

    for (auto& entry : events) {
        if (entry.second && entry.second->handle) {
            event_del(entry.second->handle.get());
            entry.second->handle.reset();
        }
    }

    if (event_base_) {
        event_base_free(event_base_);
        event_base_ = nullptr;
    }
}

bool EventSystem::init() {
    std::lock_guard<std::mutex> lock(mutex_);

    if (event_base_) {
        return true;
    }

    if (impl_->enableThreadSupport) {
        ensureLibeventThreadSupport();
    }

    event_base_ = event_base_new();
    return event_base_ != nullptr;
}

int EventSystem::addEvent(int fd, EventType events, EventCallback callback, void* arg, long timeoutMs) {
    if (!event_base_) {
        return -1;
    }

    const short flags = toLibeventFlags(events);
    if (flags == 0 || !callback) {
        return -1;
    }

    auto data = std::make_unique<Impl::EventData>();
    data->id = impl_->nextEventId.fetch_add(1);
    data->callback = std::move(callback);
    data->userArg = arg;
    data->owner = this;
    data->flags = flags;
    data->persistent = (flags & EV_PERSIST) != 0;

    event* ev = event_new(event_base_, fd, flags, &Impl::EventData::eventCallbackAdapter, data.get());
    if (!ev) {
        return -1;
    }

    data->handle.reset(ev);

    timeval tv{};
    if (event_add(ev, toTimeval(timeoutMs, tv)) != 0) {
        data->handle.reset();
        return -1;
    }

    const int assignedId = data->id;
    impl_->events.emplace(assignedId, std::move(data));
    return assignedId;
}

int EventSystem::addTimer(long timeoutMs, EventCallback callback, void* arg, bool repeat) {
    if (timeoutMs <= 0) {
        return -1;
    }

    EventType type = EventType::TIMEOUT;
    if (repeat) {
        type = static_cast<EventType>(static_cast<int>(type) | static_cast<int>(EventType::PERSIST));
    }
    // For pure timer, fd = -1 per libevent convention.
    return addEvent(-1, type, std::move(callback), arg, timeoutMs);
}

bool EventSystem::removeEvent(int eventId) {
    std::unique_ptr<Impl::EventData> data;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = impl_->events.find(eventId);
        if (it == impl_->events.end()) {
            return false;
        }
        data = std::move(it->second);
        impl_->events.erase(it);
    }

    if (data && data->handle) {
        event_del(data->handle.get());
        data->handle.reset();
    }

    return true;
}

void EventSystem::start(bool run_in_background) {
    if (!event_base_) {
        return;
    }

    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) {
        return; // already running
    }

    if (run_in_background) {
        if (impl_->eventThread.joinable()) {
            impl_->eventThread.join();
        }

        impl_->eventThread = std::thread([this]() {
            event_base_dispatch(event_base_);
            running_.store(false);
        });
    } else {
        event_base_dispatch(event_base_);
        running_.store(false);
    }
}

void EventSystem::stop() {
    if (!event_base_) {
        return;
    }

    if (!running_.exchange(false)) {
        // already stopped
        return;
    }

    event_base_loopbreak(event_base_);

    if (impl_->eventThread.joinable()) {
        impl_->eventThread.join();
    }
}

struct event_base* EventSystem::getEventBase() const {
    return event_base_;
}

} // namespace mcp
