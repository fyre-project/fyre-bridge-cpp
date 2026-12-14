#include "fyre/bridge/geometry.hpp"

#include "crane_mock.h"

#include <mutex>
#include <utility>

namespace fyre::bridge {

namespace {

crane_rect_t toCraneRect(const Rect& r) noexcept {
    return {r.x, r.y, r.width, r.height};
}

Rect fromCraneRect(const crane_rect_t& r) noexcept {
    return {r.x, r.y, r.width, r.height};
}

crane_scroll_metrics_t toCraneScroll(const ScrollMetrics& s) noexcept {
    return {
        s.offsetX,
        s.offsetY,
        s.contentWidth,
        s.contentHeight,
        s.viewportWidth,
        s.viewportHeight,
    };
}

ScrollMetrics fromCraneScroll(const crane_scroll_metrics_t& s) noexcept {
    return {
        s.offset_x,
        s.offset_y,
        s.content_width,
        s.content_height,
        s.viewport_width,
        s.viewport_height,
    };
}

crane_viewport_metrics_t toCraneViewport(const ViewportMetrics& v) noexcept {
    return {v.width, v.height, v.scaleFactor, v.refreshRateHz};
}

ViewportMetrics fromCraneViewport(const crane_viewport_metrics_t& v) noexcept {
    return {v.width, v.height, v.scale_factor, v.refresh_rate_hz};
}

} // namespace

GeometrySnapshot::GeometrySnapshot() : m_handle(crane_geometry_create()) {}

GeometrySnapshot::~GeometrySnapshot() {
    destroy();
}

GeometrySnapshot::GeometrySnapshot(GeometrySnapshot&& other) noexcept {
    std::unique_lock lock(other.m_mutex);
    m_handle = std::exchange(other.m_handle, nullptr);
}

GeometrySnapshot& GeometrySnapshot::operator=(GeometrySnapshot&& other) noexcept {
    if (this != &other) {
        crane_geometry* oldHandle = nullptr;
        {
            std::scoped_lock lock(m_mutex, other.m_mutex);
            oldHandle = std::exchange(m_handle, std::exchange(other.m_handle, nullptr));
        }
        if (oldHandle != nullptr) {
            crane_geometry_destroy(oldHandle);
        }
    }
    return *this;
}

void GeometrySnapshot::destroy() noexcept {
    crane_geometry* oldHandle = nullptr;
    {
        std::unique_lock lock(m_mutex);
        oldHandle = std::exchange(m_handle, nullptr);
    }
    if (oldHandle != nullptr) {
        crane_geometry_destroy(oldHandle);
    }
}

void GeometrySnapshot::reset() {
    std::shared_lock lock(m_mutex);
    if (m_handle != nullptr) {
        crane_geometry_reset(m_handle);
    }
}

void GeometrySnapshot::updateNode(
    NodeId nodeId,
    const Rect& frame,
    bool isRendered,
    int64_t zOrder,
    const std::optional<ScrollMetrics>& scroll,
    const std::optional<std::string_view>& renderedText) {
    std::shared_lock lock(m_mutex);
    if (m_handle == nullptr) {
        return;
    }
    const crane_scroll_metrics_t rawScroll =
        scroll.has_value() ? toCraneScroll(*scroll) : crane_scroll_metrics_t{};
    crane_bytes_t rawText{nullptr, 0};
    if (renderedText.has_value() && !renderedText->empty()) {
        rawText.ptr = reinterpret_cast<const uint8_t*>(renderedText->data());
        rawText.len = renderedText->size();
    }
    crane_geometry_update_node(
        m_handle,
        nodeId,
        toCraneRect(frame),
        isRendered,
        zOrder,
        scroll.has_value(),
        rawScroll,
        renderedText.has_value(),
        rawText);
}

void GeometrySnapshot::updateScroll(NodeId nodeId, const ScrollMetrics& metrics) {
    std::shared_lock lock(m_mutex);
    if (m_handle != nullptr) {
        crane_geometry_update_scroll(m_handle, nodeId, toCraneScroll(metrics));
    }
}

void GeometrySnapshot::removeNode(NodeId nodeId) {
    std::shared_lock lock(m_mutex);
    if (m_handle != nullptr) {
        crane_geometry_remove_node(m_handle, nodeId);
    }
}

void GeometrySnapshot::updateViewport(const ViewportMetrics& viewport) {
    std::shared_lock lock(m_mutex);
    if (m_handle != nullptr) {
        crane_geometry_update_viewport(m_handle, toCraneViewport(viewport));
    }
}

ViewportMetrics GeometrySnapshot::viewport() const {
    std::shared_lock lock(m_mutex);
    if (m_handle == nullptr) {
        return {};
    }
    return fromCraneViewport(crane_geometry_get_viewport(m_handle));
}

std::optional<NodeId> GeometrySnapshot::hitTest(double x, double y) const {
    std::shared_lock lock(m_mutex);
    if (m_handle == nullptr) {
        return std::nullopt;
    }
    crane_node_id outId = 0;
    if (!crane_geometry_hit_test(m_handle, x, y, &outId)) {
        return std::nullopt;
    }
    return outId;
}

std::optional<Rect> GeometrySnapshot::layoutBox(NodeId nodeId) const {
    std::shared_lock lock(m_mutex);
    if (m_handle == nullptr) {
        return std::nullopt;
    }
    crane_rect_t rect{};
    if (!crane_geometry_get_layout_box(m_handle, nodeId, &rect)) {
        return std::nullopt;
    }
    return fromCraneRect(rect);
}

bool GeometrySnapshot::isRendered(NodeId nodeId) const {
    std::shared_lock lock(m_mutex);
    if (m_handle == nullptr) {
        return false;
    }
    return crane_geometry_is_rendered(m_handle, nodeId);
}

std::optional<ScrollMetrics> GeometrySnapshot::scrollMetrics(NodeId nodeId) const {
    std::shared_lock lock(m_mutex);
    if (m_handle == nullptr) {
        return std::nullopt;
    }
    crane_scroll_metrics_t metrics{};
    if (!crane_geometry_get_scroll(m_handle, nodeId, &metrics)) {
        return std::nullopt;
    }
    return fromCraneScroll(metrics);
}

std::optional<std::string> GeometrySnapshot::renderedText(NodeId nodeId) const {
    std::shared_lock lock(m_mutex);
    if (m_handle == nullptr) {
        return std::nullopt;
    }
    crane_owned_bytes_t raw{nullptr, 0};
    if (!crane_geometry_get_rendered_text(m_handle, nodeId, &raw)) {
        return std::nullopt;
    }
    std::string out;
    if (raw.ptr != nullptr && raw.len > 0) {
        out.assign(reinterpret_cast<const char*>(raw.ptr), raw.len);
    }
    crane_bytes_free(raw);
    return out;
}

size_t GeometrySnapshot::trackedCount() const {
    std::shared_lock lock(m_mutex);
    if (m_handle == nullptr) {
        return 0;
    }
    return crane_geometry_tracked_count(m_handle);
}

} // namespace fyre::bridge
