#pragma once

#include "fyre/bridge/geometry.hpp"
#include "fyre/bridge/types.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fyre::bridge {

// Transparent C++20 hash enabling zero-allocation std::string_view lookup in AttributeMap.
struct TransparentStringHash {
    using is_transparent = void;

    [[nodiscard]] size_t operator()(std::string_view sv) const noexcept {
        return std::hash<std::string_view>{}(sv);
    }

    [[nodiscard]] size_t operator()(const std::string& s) const noexcept {
        return std::hash<std::string_view>{}(s);
    }

    [[nodiscard]] size_t operator()(const char* s) const noexcept {
        return std::hash<std::string_view>{}(s != nullptr ? std::string_view{s} : std::string_view{});
    }
};

using AttributeMap = std::unordered_map<
    std::string,
    std::string,
    TransparentStringHash,
    std::equal_to<>>;

struct FyreNode {
    NodeId id = kInvalidNodeId;
    NodeKind kind = NodeKind::Element;
    std::string tagName;
    std::string textValue;
    AttributeMap attributes;
    ControlState controlState;
    uint32_t interactionStates = InteractionBits::kNone;
    std::optional<std::vector<std::string>> resolvedStyleStatements;
    NodeId parentId = kInvalidNodeId;
    std::vector<NodeId> childIds;

    // Monotonic local draft tracking for unidirectional EditControl / SetControlState reconciliation.
    uint64_t localEditRevision = 0;
    std::optional<ControlState> localDraftControlState;
    bool imeComposing = false;
    uint64_t styleRevision = 1;

    [[nodiscard]] std::optional<std::string_view> attribute(std::string_view name) const noexcept {
        const auto it = attributes.find(name);
        if (it == attributes.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    [[nodiscard]] bool hasAttribute(std::string_view name) const noexcept {
        return attributes.find(name) != attributes.end();
    }

    // Returns the effective displayed ControlState (local draft when active/unacked, else authoritative).
    [[nodiscard]] const ControlState& displayedControlState() const noexcept {
        return localDraftControlState.has_value() ? *localDraftControlState : controlState;
    }

    [[nodiscard]] std::string summary() const {
        if (kind == NodeKind::Element) {
            return "<" + tagName + "#" + std::to_string(id) + ">";
        }
        return "node#" + std::to_string(id);
    }
};

// Immutable deep snapshot of NodeStore for back-stack freezing / offline preview (SPEC.md §4.1 & §9.1).
struct FyreNodeSnapshot {
    std::optional<NodeId> rootId;
    std::unordered_map<NodeId, FyreNode> nodes;
    std::string entryKey;
    std::string url;
    std::string title;

    [[nodiscard]] bool empty() const noexcept { return !rootId.has_value() || nodes.empty(); }

    [[nodiscard]] const FyreNode* find(NodeId id) const noexcept {
        const auto it = nodes.find(id);
        return it != nodes.end() ? &it->second : nullptr;
    }
};

enum class CommitApplyStatus : uint8_t {
    Applied = 0,
    IgnoredDuplicate = 1,
    Rejected = 2,
};

struct ScrollRequest {
    NodeId nodeId = kInvalidNodeId;
    bool isIntoView = false;
    double x = 0.0;
    double y = 0.0;
    ScrollAnchor anchor = ScrollAnchor::Nearest;
    bool animated = false;
};

struct CommitApplyResult {
    CommitApplyStatus status = CommitApplyStatus::Rejected;
    bool applied = false;
    bool ignoredDuplicate = false;
    bool needsResync = false;
    bool documentReset = false;
    std::string diagnosticCode;    // e.g. "FYRE-BRIDGE-001" on rejection / OOB style index
    std::string diagnosticMessage;
    std::vector<NodeId> insertedNodes;
    std::vector<NodeId> removedNodes;
    std::vector<NodeId> updatedNodes;
    bool focusChanged = false;
    std::optional<NodeId> focusTarget;
    std::vector<ScrollRequest> scrollRequests;
};

// Hardened, transactional, iterative document mirror (SPEC.md §4.1 & §4.4).
// - Rejects sequence == 0 with zero mutation & needsResync = true.
// - Ignores duplicate sequence cleanly as an idempotent no-op.
// - Wraps UINT64_MAX -> 1 seamlessly (never 0, never treated as stale).
// - Rejects sequence gaps without mutating live tree and flags needsResync = true.
// - Validates & applies every batch atomically with exact rollback on duplicate IDs / missing parents / cycles.
// - Preserves engine sequences across ResetDocument.
// - Strictly unidirectional: NO local DOM attribute mutation methods exist.
class NodeStore {
public:
    NodeStore() = default;

    // Applies an atomic sequenced RenderCommit.
    [[nodiscard]] CommitApplyResult applyCommit(
        const RenderCommit& commit,
        GeometrySnapshot* geometry = nullptr,
        bool reducedMotion = false);

    void clear(GeometrySnapshot* geometry = nullptr);
    void shrinkIfNeeded();

    // Resets sequence expectation so the next resync ResetDocument snapshot adopts engine sequence.
    void resetSequence() noexcept { m_lastAppliedSequence = 0; }

    [[nodiscard]] std::optional<NodeId> rootId() const noexcept { return m_rootId; }
    [[nodiscard]] std::optional<NodeId> focusedNodeId() const noexcept { return m_focusedNodeId; }
    [[nodiscard]] uint64_t lastAppliedSequence() const noexcept { return m_lastAppliedSequence; }
    [[nodiscard]] uint64_t documentGeneration() const noexcept { return m_documentGeneration; }
    [[nodiscard]] uint64_t focusGeneration() const noexcept { return m_focusGeneration; }
    [[nodiscard]] bool hasRenderedBody() const noexcept { return m_rootId.has_value() && !m_nodes.empty(); }
    [[nodiscard]] size_t nodeCount() const noexcept { return m_nodes.size(); }

    [[nodiscard]] const FyreNode* findNode(NodeId id) const noexcept;
    [[nodiscard]] const FyreNode* findByAttrId(std::string_view idAttr) const noexcept;
    [[nodiscard]] const std::unordered_map<NodeId, FyreNode>& nodes() const noexcept { return m_nodes; }

    // Unidirectional local editing tracker (SPEC.md §4.4 #5):
    // Increments per-node edit_revision and stores local draft ControlState WITHOUT mutating DOM attributes.
    // Returns the new monotonic edit_revision to attach to InputEvent::editControl(...), or 0 if node missing.
    [[nodiscard]] uint64_t recordLocalControlEdit(NodeId nodeId, ControlState draftState);
    void setImeComposing(NodeId nodeId, bool composing) noexcept;

    // Local focus tracking (no DOM attribute mutation).
    void setLocalFocus(std::optional<NodeId> nodeId) noexcept { m_focusedNodeId = nodeId; }

    // Iteratively collects flattened text under `nodeId` (safe at 2,000+ depth).
    [[nodiscard]] std::string collectText(NodeId nodeId) const;

    // Iteratively captures an immutable deep snapshot (safe at 2,000+ depth).
    [[nodiscard]] FyreNodeSnapshot captureSnapshot(
        std::string entryKey = {},
        std::string url = {},
        std::string title = {}) const;

private:
    std::optional<NodeId> m_rootId;
    std::unordered_map<NodeId, FyreNode> m_nodes;
    std::optional<NodeId> m_focusedNodeId;
    uint64_t m_lastAppliedSequence = 0;
    uint64_t m_documentGeneration = 1;
    uint64_t m_focusGeneration = 0;
    size_t m_peakNodeCount = 0;
};

using FyreNodeStore = NodeStore;

} // namespace fyre::bridge
