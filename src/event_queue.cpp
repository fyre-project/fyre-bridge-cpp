#include "fyre/bridge/event_queue.hpp"

#include "fyre/bridge/engine_host.hpp"

#include <utility>

namespace fyre::bridge {

bool HostEventQueue::push(HostEvent event) {
    {
        std::lock_guard lock(m_mutex);
        if (m_closed) {
            return false;
        }
        if (m_maxCapacity > 0 && m_queue.size() >= m_maxCapacity) {
            return false;
        }
        m_queue.push_back(std::move(event));
    }
    m_cv.notify_one();
    return true;
}

std::optional<HostEvent> HostEventQueue::tryPop() {
    std::lock_guard lock(m_mutex);
    if (m_queue.empty()) {
        return std::nullopt;
    }
    HostEvent ev = std::move(m_queue.front());
    m_queue.pop_front();
    return ev;
}

std::optional<HostEvent> HostEventQueue::waitPop(std::chrono::milliseconds timeout) {
    std::unique_lock lock(m_mutex);
    m_cv.wait_for(lock, timeout, [this] { return !m_queue.empty() || m_closed; });
    if (m_queue.empty()) {
        return std::nullopt;
    }
    HostEvent ev = std::move(m_queue.front());
    m_queue.pop_front();
    return ev;
}

std::vector<HostEvent> HostEventQueue::drain() {
    std::vector<HostEvent> out;
    std::lock_guard lock(m_mutex);
    out.reserve(m_queue.size());
    while (!m_queue.empty()) {
        out.push_back(std::move(m_queue.front()));
        m_queue.pop_front();
    }
    return out;
}

size_t HostEventQueue::drainTo(FyreEngineHostDelegate& delegate) {
    auto events = drain();
    for (const auto& ev : events) {
        switch (ev.kind) {
        case HostEventKind::RenderCommit:
            if (const auto* commit = std::get_if<RenderCommit>(&ev.payload)) {
                delegate.onRenderCommit(*commit);
            }
            break;
        case HostEventKind::Navigation:
            if (const auto* nav = std::get_if<NavigationEvent>(&ev.payload)) {
                delegate.onNavigationEvent(*nav);
            }
            break;
        case HostEventKind::DialogRequest:
            if (const auto* req = std::get_if<DialogRequest>(&ev.payload)) {
                delegate.onDialogRequest(*req);
            }
            break;
        case HostEventKind::Console:
            if (const auto* msg = std::get_if<ConsoleMessage>(&ev.payload)) {
                delegate.onConsoleMessage(*msg);
            }
            break;
        case HostEventKind::NavigationFailure:
            if (const auto* fail = std::get_if<NavigationFailure>(&ev.payload)) {
                delegate.onNavigationFailure(*fail);
            }
            break;
        case HostEventKind::ConnectionState:
            if (const auto* state = std::get_if<ConnectionState>(&ev.payload)) {
                delegate.onConnectionStateChanged(ev.tabId, *state);
            }
            break;
        case HostEventKind::FontFace:
            if (const auto* ff = std::get_if<FontFacePayload>(&ev.payload)) {
                delegate.onFontFace(ev.tabId, *ff);
            }
            break;
        }
    }
    return events.size();
}

size_t HostEventQueue::size() const {
    std::lock_guard lock(m_mutex);
    return m_queue.size();
}

bool HostEventQueue::empty() const {
    std::lock_guard lock(m_mutex);
    return m_queue.empty();
}

void HostEventQueue::clear() {
    std::lock_guard lock(m_mutex);
    m_queue.clear();
}

void HostEventQueue::close() {
    {
        std::lock_guard lock(m_mutex);
        m_closed = true;
    }
    m_cv.notify_all();
}

void HostEventQueue::reopen() {
    std::lock_guard lock(m_mutex);
    m_closed = false;
}

bool HostEventQueue::isClosed() const {
    std::lock_guard lock(m_mutex);
    return m_closed;
}

} // namespace fyre::bridge
