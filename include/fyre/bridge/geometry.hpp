#pragma once

#include "fyre/bridge/types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>

struct crane_geometry;

namespace fyre::bridge {

struct Rect {
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;

    bool operator==(const Rect&) const = default;
};

struct ScrollMetrics {
    double offsetX = 0.0;
    double offsetY = 0.0;
    double contentWidth = 0.0;
    double contentHeight = 0.0;
    double viewportWidth = 0.0;
    double viewportHeight = 0.0;

    bool operator==(const ScrollMetrics&) const = default;
};

struct ViewportMetrics {
    double width = 1280.0;
    double height = 800.0;
    double scaleFactor = 1.0;
    double refreshRateHz = 60.0;

    bool operator==(const ViewportMetrics&) const = default;
};

// Thread-safe, UAF-guarded RAII wrapper over all 14 `crane_geometry_*` C ABI functions.
class GeometrySnapshot {
public:
    GeometrySnapshot();
    ~GeometrySnapshot();

    GeometrySnapshot(const GeometrySnapshot&) = delete;
    GeometrySnapshot& operator=(const GeometrySnapshot&) = delete;
    GeometrySnapshot(GeometrySnapshot&& other) noexcept;
    GeometrySnapshot& operator=(GeometrySnapshot&& other) noexcept;

    void reset();
    void destroy() noexcept;

    void updateNode(
        NodeId nodeId,
        const Rect& frame,
        bool isRendered,
        int64_t zOrder = 0,
        const std::optional<ScrollMetrics>& scroll = std::nullopt,
        const std::optional<std::string_view>& renderedText = std::nullopt);

    void updateScroll(NodeId nodeId, const ScrollMetrics& metrics);
    void removeNode(NodeId nodeId);
    void updateViewport(const ViewportMetrics& viewport);

    [[nodiscard]] ViewportMetrics viewport() const;
    [[nodiscard]] std::optional<NodeId> hitTest(double x, double y) const;
    [[nodiscard]] std::optional<Rect> layoutBox(NodeId nodeId) const;
    [[nodiscard]] bool isRendered(NodeId nodeId) const;
    [[nodiscard]] std::optional<ScrollMetrics> scrollMetrics(NodeId nodeId) const;
    [[nodiscard]] std::optional<std::string> renderedText(NodeId nodeId) const;
    [[nodiscard]] size_t trackedCount() const;

private:
    mutable std::shared_mutex m_mutex;
    crane_geometry* m_handle = nullptr;
};

} // namespace fyre::bridge
