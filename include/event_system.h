#ifndef MCP_EVENT_SYSTEM_H
#define MCP_EVENT_SYSTEM_H

#include <functional>
#include <memory>
#include <vector>
#include <mutex>
#include <atomic>

#include <event2/event.h>
#include <event2/thread.h>

namespace mcp
{

    /**
     * @brief Event types supported by the EventSystem.
     */
    enum class EventType
    {
        READ = 0x01,
        WRITE = 0x02,
        TIMEOUT = 0x04,
        SIGNAL = 0x08,
        PERSIST = 0x10,
    };

    // Enable bitwise ops for EventType (strong enum) so callers can combine flags.
    inline constexpr EventType operator|(EventType lhs, EventType rhs) noexcept {
        return static_cast<EventType>(static_cast<int>(lhs) | static_cast<int>(rhs));
    }
    inline constexpr EventType operator&(EventType lhs, EventType rhs) noexcept {
        return static_cast<EventType>(static_cast<int>(lhs) & static_cast<int>(rhs));
    }
    inline constexpr EventType operator~(EventType v) noexcept {
        return static_cast<EventType>(~static_cast<int>(v));
    }
    inline EventType &operator|=(EventType &lhs, EventType rhs) noexcept {
        lhs = lhs | rhs;
        return lhs;
    }
    inline EventType &operator&=(EventType &lhs, EventType rhs) noexcept {
        lhs = lhs & rhs;
        return lhs;
    }

    /**
     * @brief Callback function type for event notifications
     */
    using EventCallback = std::function<void(int fd, short events, void *arg)>;

    /**
     * @brief EventSystem class for managing events using libevent.
     */
    class EventSystem
    {
    public:
        explicit EventSystem(bool enableThreadSupport = true);
        ~EventSystem();

        // Non-copyable, non-movable
        EventSystem(const EventSystem &) = delete;
        EventSystem &operator=(const EventSystem &) = delete;

        /**
         * @brief Initialize the event system.
         * @return true if initialization is successful, false otherwise.
         */
        bool init();

    /**
     * @brief Add an event (I/O, signal, or timeout).
     * @param fd File descriptor to monitor (use -1 for pure timer events).
     * @param events Bitmask of EventType flags. Use EventType::PERSIST to make the event persistent.
     * @callback Callback function to invoke on event.
     * @param arg User-defined argument passed to the callback.
     * @param timeoutMs Optional timeout in milliseconds. For TIMEOUT events, sets the (re)trigger interval.
     * @return Event ID if successful, -1 otherwise.
     */
        int addEvent(int fd, EventType events, EventCallback callback, void *arg, long timeoutMs = 0);

    /**
     * @brief Add a timer-only event.
     * @param timeoutMs Timeout interval in milliseconds (>0).
     * @param callback Callback invoked when the timer fires.
     * @param arg User-defined argument passed to the callback.
     * @param repeat If true, the timer is periodic (persistent); otherwise one-shot.
     * @return Event ID if successful, -1 otherwise.
     */
    int addTimer(long timeoutMs, EventCallback callback, void *arg, bool repeat = false);

        /**
         * @brief Remove an event by its ID.
         * @param eventId ID of the event to remove.
         * @return true if successful, false otherwise.
         */
        bool removeEvent(int eventId);

        /**
         * @brief Start the event loop.
         * @param run_in_background If true, runs the loop in a background thread.
         */
        void start(bool run_in_background = false);

        /**
         * @brief Stop the event loop.
         */
        void stop();

        /**
         * @brief Get the underlying event base.
         * @return Pointer to the event_base structure.
         */
        struct event_base *getEventBase() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
        std::mutex mutex_;
        std::atomic<bool> running_{false};
        struct event_base *event_base_{nullptr};
    };

} // namespace mcp

#endif // MCP_EVENT_SYSTEM_H