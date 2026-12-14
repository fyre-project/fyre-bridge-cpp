#pragma once

#include "fyre/bridge/types.hpp"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <variant>
#include <vector>

namespace fyre::bridge {

class FyreEngineHostDelegate;

enum class HostEventKind : uint32_t {
    RenderCommit = 1,
    Navigation = 2,
    DialogRequest = 3,
    Console = 4,
    NavigationFailure = 5,
    ConnectionState = 6,
    FontFace = 7,
};

struct HostEvent {
    using Payload = std::variant<
        RenderCommit,
        NavigationEvent,
        DialogRequest,
        ConsoleMessage,
        NavigationFailure,
        ConnectionState,
        FontFacePayload>;

    HostEventKind kind = HostEventKind::Console;
    TabId tabId = kInvalidTabId;
    Payload payload;

    [[nodiscard]] static HostEvent renderCommit(TabId tid, RenderCommit commit) {
        return HostEvent{HostEventKind::RenderCommit, tid, Payload{std::move(commit)}};
    }

    [[nodiscard]] static HostEvent navigation(TabId tid, NavigationEvent nav) {
        return HostEvent{HostEventKind::Navigation, tid, Payload{std::move(nav)}};
    }

    [[nodiscard]] static HostEvent dialogRequest(TabId tid, DialogRequest req) {
        return HostEvent{HostEventKind::DialogRequest, tid, Payload{std::move(req)}};
    }

    [[nodiscard]] static HostEvent consoleMessage(TabId tid, ConsoleMessage msg) {
        return HostEvent{HostEventKind::Console, tid, Payload{std::move(msg)}};
    }

    [[nodiscard]] static HostEvent navigationFailure(TabId tid, NavigationFailure fail) {
        return HostEvent{HostEventKind::NavigationFailure, tid, Payload{std::move(fail)}};
    }

    [[nodiscard]] static HostEvent connectionState(TabId tid, ConnectionState state) {
        return HostEvent{HostEventKind::ConnectionState, tid, Payload{std::move(state)}};
    }

    [[nodiscard]] static HostEvent fontFace(TabId tid, FontFacePayload ff) {
        return HostEvent{HostEventKind::FontFace, tid, Payload{std::move(ff)}};
    }
};

// Thread-safe FIFO event queue decoupling engine callbacks from UI threads (SPEC.md §4.3).
class HostEventQueue {
public:
    explicit HostEventQueue(size_t maxCapacity = 0) noexcept : m_maxCapacity(maxCapacity) {}

    // Enqueues an owned event; returns false if the queue is closed or full.
    bool push(HostEvent event);

    [[nodiscard]] std::optional<HostEvent> tryPop();
    [[nodiscard]] std::optional<HostEvent> waitPop(std::chrono::milliseconds timeout);

    // Atomically drains all queued events in FIFO order for UI frame processing.
    [[nodiscard]] std::vector<HostEvent> drain();

    // Drains all queued events and dispatches them to `delegate` on the calling thread.
    size_t drainTo(FyreEngineHostDelegate& delegate);

    [[nodiscard]] size_t size() const;
    [[nodiscard]] bool empty() const;
    void clear();

    // Closes the queue and wakes all waiting consumers cleanly during teardown.
    void close();
    void reopen();
    [[nodiscard]] bool isClosed() const;

private:
    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<HostEvent> m_queue;
    size_t m_maxCapacity = 0; // 0 = unbounded
    bool m_closed = false;
};

} // namespace fyre::bridge
