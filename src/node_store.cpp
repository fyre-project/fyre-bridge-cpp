#include "fyre/bridge/node_store.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>

namespace fyre::bridge {

namespace {

bool validateSubtreeIterative(
    const SubtreeNode& root,
    const std::unordered_map<NodeId, FyreNode>* existingNodes,
    size_t maxTotalNodes,
    size_t& outNodeCount) {
    outNodeCount = 0;
    std::unordered_set<NodeId> seenInSubtree;
    std::vector<const SubtreeNode*> stack;
    stack.push_back(&root);

    const size_t existingCount = existingNodes != nullptr ? existingNodes->size() : 0;

    while (!stack.empty()) {
        const SubtreeNode* cur = stack.back();
        stack.pop_back();

        if (cur->id == kInvalidNodeId) {
            return false;
        }
        if (existingCount + outNodeCount >= maxTotalNodes) {
            return false;
        }
        if (!seenInSubtree.insert(cur->id).second) {
            return false; // Intra-subtree duplicate ID
        }
        if (existingNodes != nullptr && existingNodes->find(cur->id) != existingNodes->end()) {
            return false; // Duplicate ID or cycle against live tree
        }
        ++outNodeCount;

        for (size_t i = cur->children.size(); i > 0; --i) {
            stack.push_back(&cur->children[i - 1]);
        }
    }
    return true;
}

FyreNode makeNodeFromSubtree(const SubtreeNode& src, NodeId parentId) {
    FyreNode node;
    node.id = src.id;
    node.kind = src.kind;
    node.tagName = src.tagName;
    node.textValue = src.textValue;
    node.attributes.reserve(src.attributes.size());
    for (const auto& kv : src.attributes) {
        node.attributes.insert_or_assign(kv.key, kv.value);
    }
    node.controlState = src.controlState;
    node.interactionStates = src.interactionStates;
    node.resolvedStyleStatements = src.resolvedStyleStatements;
    node.parentId = parentId;
    node.childIds.reserve(src.children.size());
    for (const auto& ch : src.children) {
        node.childIds.push_back(ch.id);
    }
    return node;
}

struct UndoResetDocument {
    std::optional<NodeId> prevRootId;
    std::unordered_map<NodeId, FyreNode> prevNodes;
    std::optional<NodeId> prevFocusedNodeId;
    uint64_t prevDocumentGeneration = 1;
};

struct UndoInsertSubtree {
    NodeId parentId = kInvalidNodeId;
    NodeId insertedRootId = kInvalidNodeId;
    std::vector<NodeId> insertedNodeIds;
};

struct UndoRemoveSubtree {
    NodeId parentId = kInvalidNodeId;
    size_t childIndex = 0;
    NodeId removedRootId = kInvalidNodeId;
    bool wasRoot = false;
    std::optional<NodeId> prevFocusedNodeId;
    std::vector<FyreNode> removedNodes;
};

struct UndoSetAttribute {
    NodeId nodeId = kInvalidNodeId;
    std::string name;
    std::optional<std::string> prevValue;
    uint64_t prevStyleRevision = 1;
};

struct UndoRemoveAttribute {
    NodeId nodeId = kInvalidNodeId;
    std::string name;
    std::string prevValue;
    uint64_t prevStyleRevision = 1;
};

struct UndoSetText {
    NodeId nodeId = kInvalidNodeId;
    std::string prevText;
};

struct UndoSetControlState {
    NodeId nodeId = kInvalidNodeId;
    ControlState prevControlState;
    std::optional<ControlState> prevDraftState;
};

struct UndoSetFocus {
    std::optional<NodeId> prevFocusedNodeId;
    uint64_t prevFocusGeneration = 0;
};

struct UndoSetInteractionStates {
    NodeId nodeId = kInvalidNodeId;
    uint32_t prevStates = 0;
    uint64_t prevStyleRevision = 1;
};

struct UndoSetResolvedStyles {
    NodeId nodeId = kInvalidNodeId;
    std::optional<std::vector<std::string>> prevStatements;
    uint64_t prevStyleRevision = 1;
};

using UndoAction = std::variant<
    UndoResetDocument,
    UndoInsertSubtree,
    UndoRemoveSubtree,
    UndoSetAttribute,
    UndoRemoveAttribute,
    UndoSetText,
    UndoSetControlState,
    UndoSetFocus,
    UndoSetInteractionStates,
    UndoSetResolvedStyles>;

} // namespace

CommitApplyResult NodeStore::applyCommit(
    const RenderCommit& commit,
    GeometrySnapshot* geometry,
    bool reducedMotion) {
    CommitApplyResult result;

    // 1. Sequence 0 is always invalid (FYRE-BRIDGE-001).
    if (commit.sequence == 0) {
        result.status = CommitApplyStatus::Rejected;
        result.needsResync = true;
        result.diagnosticCode = "FYRE-BRIDGE-001";
        result.diagnosticMessage = "Rejected RenderCommit with invalid sequence 0";
        return result;
    }

    // 2. Duplicate / gap / UINT64_MAX -> 1 wraparound sequencing.
    if (m_lastAppliedSequence != 0) {
        if (commit.sequence == m_lastAppliedSequence) {
            result.status = CommitApplyStatus::IgnoredDuplicate;
            result.ignoredDuplicate = true;
            result.applied = false;
            result.needsResync = false;
            return result;
        }
        const uint64_t expected =
            (m_lastAppliedSequence == std::numeric_limits<uint64_t>::max())
                ? 1ULL
                : (m_lastAppliedSequence + 1ULL);
        if (commit.sequence != expected) {
            result.status = CommitApplyStatus::Rejected;
            result.needsResync = true;
            result.diagnosticCode = "FYRE-BRIDGE-001";
            result.diagnosticMessage =
                "Sequence gap: expected " + std::to_string(expected)
                + ", received " + std::to_string(commit.sequence);
            return result;
        }
    }

    // 3. Transactional execution with exact undo rollback on any error.
    std::vector<UndoAction> undoLog;
    undoLog.reserve(commit.ops.size());

    bool geometryNeedsReset = false;
    std::vector<NodeId> geometryRemovedNodes;

    auto rollbackAll = [&]() {
        for (auto it = undoLog.rbegin(); it != undoLog.rend(); ++it) {
            std::visit(
                [&](auto& action) {
                    using T = std::decay_t<decltype(action)>;
                    if constexpr (std::is_same_v<T, UndoResetDocument>) {
                        m_nodes = std::move(action.prevNodes);
                        m_rootId = action.prevRootId;
                        m_focusedNodeId = action.prevFocusedNodeId;
                        m_documentGeneration = action.prevDocumentGeneration;
                    } else if constexpr (std::is_same_v<T, UndoInsertSubtree>) {
                        if (auto pit = m_nodes.find(action.parentId); pit != m_nodes.end()) {
                            auto& kids = pit->second.childIds;
                            kids.erase(
                                std::remove(kids.begin(), kids.end(), action.insertedRootId),
                                kids.end());
                        }
                        for (NodeId nid : action.insertedNodeIds) {
                            m_nodes.erase(nid);
                        }
                    } else if constexpr (std::is_same_v<T, UndoRemoveSubtree>) {
                        for (auto& node : action.removedNodes) {
                            const NodeId nid = node.id;
                            m_nodes.emplace(nid, std::move(node));
                        }
                        if (action.wasRoot) {
                            m_rootId = action.removedRootId;
                        } else if (auto pit = m_nodes.find(action.parentId); pit != m_nodes.end()) {
                            auto& kids = pit->second.childIds;
                            const size_t idx = std::min(action.childIndex, kids.size());
                            kids.insert(kids.begin() + static_cast<ptrdiff_t>(idx), action.removedRootId);
                        }
                        m_focusedNodeId = action.prevFocusedNodeId;
                    } else if constexpr (std::is_same_v<T, UndoSetAttribute>) {
                        if (auto nit = m_nodes.find(action.nodeId); nit != m_nodes.end()) {
                            if (action.prevValue.has_value()) {
                                nit->second.attributes.insert_or_assign(action.name, std::move(*action.prevValue));
                            } else {
                                nit->second.attributes.erase(action.name);
                            }
                            nit->second.styleRevision = action.prevStyleRevision;
                        }
                    } else if constexpr (std::is_same_v<T, UndoRemoveAttribute>) {
                        if (auto nit = m_nodes.find(action.nodeId); nit != m_nodes.end()) {
                            nit->second.attributes.insert_or_assign(action.name, std::move(action.prevValue));
                            nit->second.styleRevision = action.prevStyleRevision;
                        }
                    } else if constexpr (std::is_same_v<T, UndoSetText>) {
                        if (auto nit = m_nodes.find(action.nodeId); nit != m_nodes.end()) {
                            nit->second.textValue = std::move(action.prevText);
                        }
                    } else if constexpr (std::is_same_v<T, UndoSetControlState>) {
                        if (auto nit = m_nodes.find(action.nodeId); nit != m_nodes.end()) {
                            nit->second.controlState = std::move(action.prevControlState);
                            nit->second.localDraftControlState = std::move(action.prevDraftState);
                        }
                    } else if constexpr (std::is_same_v<T, UndoSetFocus>) {
                        m_focusedNodeId = action.prevFocusedNodeId;
                        m_focusGeneration = action.prevFocusGeneration;
                    } else if constexpr (std::is_same_v<T, UndoSetInteractionStates>) {
                        if (auto nit = m_nodes.find(action.nodeId); nit != m_nodes.end()) {
                            nit->second.interactionStates = action.prevStates;
                            nit->second.styleRevision = action.prevStyleRevision;
                        }
                    } else if constexpr (std::is_same_v<T, UndoSetResolvedStyles>) {
                        if (auto nit = m_nodes.find(action.nodeId); nit != m_nodes.end()) {
                            nit->second.resolvedStyleStatements = std::move(action.prevStatements);
                            nit->second.styleRevision = action.prevStyleRevision;
                        }
                    }
                },
                *it);
        }
    };

    auto failCommit = [&](std::string msg) -> CommitApplyResult {
        rollbackAll();
        CommitApplyResult fail;
        fail.status = CommitApplyStatus::Rejected;
        fail.applied = false;
        fail.needsResync = true;
        fail.diagnosticCode = "FYRE-BRIDGE-001";
        fail.diagnosticMessage = std::move(msg);
        return fail;
    };

    for (const auto& op : commit.ops) {
        switch (op.tag) {
        case RenderOpTag::ResetDocument: {
            size_t subtreeNodes = 0;
            if (!validateSubtreeIterative(op.subtree, nullptr, kMaxWireTreeNodes, subtreeNodes)) {
                return failCommit("ResetDocument contains invalid, duplicate, or oversized subtree");
            }

            UndoResetDocument undo;
            undo.prevRootId = m_rootId;
            undo.prevNodes = std::move(m_nodes);
            undo.prevFocusedNodeId = m_focusedNodeId;
            undo.prevDocumentGeneration = m_documentGeneration;
            undoLog.push_back(std::move(undo));

            m_nodes.clear();
            m_nodes.reserve(subtreeNodes);
            m_rootId = op.subtree.id;
            ++m_documentGeneration;

            std::vector<std::pair<const SubtreeNode*, NodeId>> stack;
            stack.push_back({&op.subtree, kInvalidNodeId});
            while (!stack.empty()) {
                const auto [src, pid] = stack.back();
                stack.pop_back();
                m_nodes.emplace(src->id, makeNodeFromSubtree(*src, pid));
                result.insertedNodes.push_back(src->id);
                for (size_t i = src->children.size(); i > 0; --i) {
                    stack.push_back({&src->children[i - 1], src->id});
                }
            }

            if (m_focusedNodeId.has_value() && m_nodes.find(*m_focusedNodeId) == m_nodes.end()) {
                m_focusedNodeId.reset();
            }
            result.documentReset = true;
            geometryNeedsReset = true;
            break;
        }
        case RenderOpTag::InsertSubtree: {
            auto pit = m_nodes.find(op.parentId);
            if (pit == m_nodes.end()) {
                return failCommit("InsertSubtree parent node not found");
            }

            size_t insertIdx = 0;
            if (op.optionalNodeId.has_value()) {
                const auto& kids = pit->second.childIds;
                const auto sibIt = std::find(kids.begin(), kids.end(), *op.optionalNodeId);
                if (sibIt == kids.end()) {
                    return failCommit("InsertSubtree previousSiblingId not found in parent");
                }
                insertIdx = static_cast<size_t>(std::distance(kids.begin(), sibIt)) + 1u;
            }

            size_t subtreeNodes = 0;
            if (!validateSubtreeIterative(op.subtree, &m_nodes, kMaxWireTreeNodes, subtreeNodes)) {
                return failCommit("InsertSubtree duplicate NodeID, cycle, or node budget exceeded");
            }

            UndoInsertSubtree undo;
            undo.parentId = op.parentId;
            undo.insertedRootId = op.subtree.id;
            undo.insertedNodeIds.reserve(subtreeNodes);

            pit->second.childIds.insert(
                pit->second.childIds.begin() + static_cast<ptrdiff_t>(insertIdx),
                op.subtree.id);

            std::vector<std::pair<const SubtreeNode*, NodeId>> stack;
            stack.push_back({&op.subtree, op.parentId});
            while (!stack.empty()) {
                const auto [src, pid] = stack.back();
                stack.pop_back();
                m_nodes.emplace(src->id, makeNodeFromSubtree(*src, pid));
                undo.insertedNodeIds.push_back(src->id);
                result.insertedNodes.push_back(src->id);
                for (size_t i = src->children.size(); i > 0; --i) {
                    stack.push_back({&src->children[i - 1], src->id});
                }
            }
            undoLog.push_back(std::move(undo));
            break;
        }
        case RenderOpTag::RemoveNode: {
            auto nit = m_nodes.find(op.nodeId);
            if (nit == m_nodes.end()) {
                return failCommit("RemoveNode target not found");
            }

            UndoRemoveSubtree undo;
            undo.removedRootId = op.nodeId;
            undo.parentId = nit->second.parentId;
            undo.wasRoot = (m_rootId.has_value() && *m_rootId == op.nodeId);
            undo.prevFocusedNodeId = m_focusedNodeId;

            if (undo.wasRoot) {
                m_rootId.reset();
            } else if (auto pit = m_nodes.find(undo.parentId); pit != m_nodes.end()) {
                auto& kids = pit->second.childIds;
                const auto kit = std::find(kids.begin(), kids.end(), op.nodeId);
                if (kit != kids.end()) {
                    undo.childIndex = static_cast<size_t>(std::distance(kids.begin(), kit));
                    kids.erase(kit);
                }
            }

            // Iteratively remove entire descendant subtree (safe at 2,000+ depth).
            std::vector<NodeId> stack;
            stack.push_back(op.nodeId);
            while (!stack.empty()) {
                const NodeId curId = stack.back();
                stack.pop_back();
                auto curIt = m_nodes.find(curId);
                if (curIt == m_nodes.end()) {
                    continue;
                }
                for (NodeId childId : curIt->second.childIds) {
                    stack.push_back(childId);
                }
                if (m_focusedNodeId.has_value() && *m_focusedNodeId == curId) {
                    m_focusedNodeId.reset();
                }
                result.removedNodes.push_back(curId);
                geometryRemovedNodes.push_back(curId);
                undo.removedNodes.push_back(std::move(curIt->second));
                m_nodes.erase(curIt);
            }
            undoLog.push_back(std::move(undo));
            break;
        }
        case RenderOpTag::SetAttribute: {
            auto nit = m_nodes.find(op.nodeId);
            if (nit == m_nodes.end()) {
                return failCommit("SetAttribute target node not found");
            }
            UndoSetAttribute undo;
            undo.nodeId = op.nodeId;
            undo.name = op.name;
            undo.prevStyleRevision = nit->second.styleRevision;
            if (auto ait = nit->second.attributes.find(op.name); ait != nit->second.attributes.end()) {
                undo.prevValue = ait->second;
                ait->second = op.value;
            } else {
                nit->second.attributes.emplace(op.name, op.value);
            }
            ++nit->second.styleRevision;
            undoLog.push_back(std::move(undo));
            result.updatedNodes.push_back(op.nodeId);
            break;
        }
        case RenderOpTag::RemoveAttribute: {
            auto nit = m_nodes.find(op.nodeId);
            if (nit == m_nodes.end()) {
                return failCommit("RemoveAttribute target node not found");
            }
            if (auto ait = nit->second.attributes.find(op.name); ait != nit->second.attributes.end()) {
                UndoRemoveAttribute undo;
                undo.nodeId = op.nodeId;
                undo.name = op.name;
                undo.prevValue = std::move(ait->second);
                undo.prevStyleRevision = nit->second.styleRevision;
                nit->second.attributes.erase(ait);
                ++nit->second.styleRevision;
                undoLog.push_back(std::move(undo));
                result.updatedNodes.push_back(op.nodeId);
            }
            break;
        }
        case RenderOpTag::SetText: {
            auto nit = m_nodes.find(op.nodeId);
            if (nit == m_nodes.end()) {
                return failCommit("SetText target node not found");
            }
            UndoSetText undo;
            undo.nodeId = op.nodeId;
            undo.prevText = nit->second.textValue;
            nit->second.textValue = op.value;
            undoLog.push_back(std::move(undo));
            result.updatedNodes.push_back(op.nodeId);
            break;
        }
        case RenderOpTag::SetControlState: {
            auto nit = m_nodes.find(op.nodeId);
            if (nit == m_nodes.end()) {
                return failCommit("SetControlState target node not found");
            }
            FyreNode& node = nit->second;
            UndoSetControlState undo;
            undo.nodeId = op.nodeId;
            undo.prevControlState = node.controlState;
            undo.prevDraftState = node.localDraftControlState;

            if (op.acknowledgedEditRevision == 0) {
                // Server-initiated authoritative override ALWAYS applies immediately.
                node.controlState = op.controlState;
                node.localDraftControlState.reset();
            } else if (op.acknowledgedEditRevision < node.localEditRevision) {
                // Stale echo of an earlier local edit — preserve newer draft & cursor untouched.
            } else {
                // Matching (or newer) acknowledgement: update authoritative state.
                node.controlState = op.controlState;
                if (node.localDraftControlState.has_value()) {
                    if (!node.imeComposing) {
                        // Either matches draft (preserving cursor) or server transformed/rejected it.
                        node.localDraftControlState.reset();
                    }
                }
            }
            undoLog.push_back(std::move(undo));
            result.updatedNodes.push_back(op.nodeId);
            break;
        }
        case RenderOpTag::SetFocus: {
            if (op.optionalNodeId.has_value() && m_nodes.find(*op.optionalNodeId) == m_nodes.end()) {
                return failCommit("SetFocus target node not found");
            }
            UndoSetFocus undo;
            undo.prevFocusedNodeId = m_focusedNodeId;
            undo.prevFocusGeneration = m_focusGeneration;
            m_focusedNodeId = op.optionalNodeId;
            ++m_focusGeneration;
            undoLog.push_back(std::move(undo));
            result.focusChanged = true;
            result.focusTarget = op.optionalNodeId;
            break;
        }
        case RenderOpTag::SetInteractionStates: {
            auto nit = m_nodes.find(op.nodeId);
            if (nit == m_nodes.end()) {
                return failCommit("SetInteractionStates target node not found");
            }
            UndoSetInteractionStates undo;
            undo.nodeId = op.nodeId;
            undo.prevStates = nit->second.interactionStates;
            undo.prevStyleRevision = nit->second.styleRevision;
            nit->second.interactionStates = op.interactionStates;
            ++nit->second.styleRevision;
            undoLog.push_back(std::move(undo));
            result.updatedNodes.push_back(op.nodeId);
            break;
        }
        case RenderOpTag::ScrollTo: {
            if (m_nodes.find(op.nodeId) == m_nodes.end()) {
                return failCommit("ScrollTo target node not found");
            }
            ScrollRequest req;
            req.nodeId = op.nodeId;
            req.isIntoView = false;
            req.x = std::isfinite(op.scrollX) ? op.scrollX : 0.0;
            req.y = std::isfinite(op.scrollY) ? op.scrollY : 0.0;
            req.animated = op.animated && !reducedMotion;
            result.scrollRequests.push_back(req);
            break;
        }
        case RenderOpTag::ScrollIntoView: {
            if (m_nodes.find(op.nodeId) == m_nodes.end()) {
                return failCommit("ScrollIntoView target node not found");
            }
            ScrollRequest req;
            req.nodeId = op.nodeId;
            req.isIntoView = true;
            req.anchor = op.scrollAnchor;
            req.animated = op.animated && !reducedMotion;
            result.scrollRequests.push_back(req);
            break;
        }
        case RenderOpTag::SetResolvedStyles: {
            auto nit = m_nodes.find(op.nodeId);
            if (nit == m_nodes.end()) {
                return failCommit("SetResolvedStyles target node not found");
            }
            UndoSetResolvedStyles undo;
            undo.nodeId = op.nodeId;
            undo.prevStatements = nit->second.resolvedStyleStatements;
            undo.prevStyleRevision = nit->second.styleRevision;
            nit->second.resolvedStyleStatements = op.styleStatements;
            ++nit->second.styleRevision;
            undoLog.push_back(std::move(undo));
            result.updatedNodes.push_back(op.nodeId);
            break;
        }
        case RenderOpTag::SetInternedStyles: {
            auto nit = m_nodes.find(op.nodeId);
            if (nit == m_nodes.end()) {
                return failCommit("SetInternedStyles target node not found");
            }
            std::vector<std::string> resolved;
            resolved.reserve(op.styleIndices.size());
            for (uint32_t idx : op.styleIndices) {
                if (idx < commit.styleTable.size()) {
                    resolved.push_back(commit.styleTable[idx]);
                } else if (result.diagnosticCode.empty()) {
                    result.diagnosticCode = "FYRE-BRIDGE-001";
                    result.diagnosticMessage = "Out-of-bounds styleTable index skipped safely";
                }
            }
            UndoSetResolvedStyles undo;
            undo.nodeId = op.nodeId;
            undo.prevStatements = nit->second.resolvedStyleStatements;
            undo.prevStyleRevision = nit->second.styleRevision;
            nit->second.resolvedStyleStatements = std::move(resolved);
            ++nit->second.styleRevision;
            undoLog.push_back(std::move(undo));
            result.updatedNodes.push_back(op.nodeId);
            break;
        }
        }
    }

    // 4. Commit sequence atomically (preserves engine sequence across ResetDocument).
    m_lastAppliedSequence = commit.sequence;
    if (m_nodes.size() > m_peakNodeCount) {
        m_peakNodeCount = m_nodes.size();
    }

    // 5. Apply deferred GeometrySnapshot updates only after commit succeeded.
    if (geometry != nullptr) {
        if (geometryNeedsReset) {
            geometry->reset();
        } else {
            for (NodeId removedId : geometryRemovedNodes) {
                geometry->removeNode(removedId);
            }
        }
    }

    result.status = CommitApplyStatus::Applied;
    result.applied = true;
    result.needsResync = false;
    return result;
}

void NodeStore::clear(GeometrySnapshot* geometry) {
    m_rootId.reset();
    m_nodes.clear();
    m_focusedNodeId.reset();
    m_lastAppliedSequence = 0;
    ++m_documentGeneration;
    if (geometry != nullptr) {
        geometry->reset();
    }
}

void NodeStore::shrinkIfNeeded() {
    if (m_peakNodeCount > 256u && m_nodes.size() * 4u < m_peakNodeCount) {
        std::unordered_map<NodeId, FyreNode> compact;
        compact.reserve(m_nodes.size());
        for (auto& kv : m_nodes) {
            compact.emplace(kv.first, std::move(kv.second));
        }
        m_nodes.swap(compact);
        m_peakNodeCount = m_nodes.size();
    }
}

const FyreNode* NodeStore::findNode(NodeId id) const noexcept {
    const auto it = m_nodes.find(id);
    return it != m_nodes.end() ? &it->second : nullptr;
}

const FyreNode* NodeStore::findByAttrId(std::string_view idAttr) const noexcept {
    for (const auto& [nid, node] : m_nodes) {
        (void)nid;
        const auto attr = node.attribute("id");
        if (attr.has_value() && *attr == idAttr) {
            return &node;
        }
    }
    return nullptr;
}

uint64_t NodeStore::recordLocalControlEdit(NodeId nodeId, ControlState draftState) {
    auto it = m_nodes.find(nodeId);
    if (it == m_nodes.end()) {
        return 0;
    }
    FyreNode& node = it->second;
    node.localEditRevision =
        (node.localEditRevision == std::numeric_limits<uint64_t>::max())
            ? 1ULL
            : (node.localEditRevision + 1ULL);
    node.localDraftControlState = std::move(draftState);
    return node.localEditRevision;
}

void NodeStore::setImeComposing(NodeId nodeId, bool composing) noexcept {
    auto it = m_nodes.find(nodeId);
    if (it != m_nodes.end()) {
        it->second.imeComposing = composing;
    }
}

std::string NodeStore::collectText(NodeId nodeId) const {
    const FyreNode* start = findNode(nodeId);
    if (start == nullptr) {
        return {};
    }
    std::string out;
    std::vector<const FyreNode*> stack;
    stack.push_back(start);

    while (!stack.empty()) {
        const FyreNode* cur = stack.back();
        stack.pop_back();
        if (cur->kind == NodeKind::Text) {
            out += cur->textValue;
        }
        for (size_t i = cur->childIds.size(); i > 0; --i) {
            if (const FyreNode* child = findNode(cur->childIds[i - 1])) {
                stack.push_back(child);
            }
        }
    }
    return out;
}

FyreNodeSnapshot NodeStore::captureSnapshot(
    std::string entryKey,
    std::string url,
    std::string title) const {
    FyreNodeSnapshot snap;
    snap.rootId = m_rootId;
    snap.entryKey = std::move(entryKey);
    snap.url = std::move(url);
    snap.title = std::move(title);
    if (!m_rootId.has_value()) {
        return snap;
    }

    // Iterative DFS copying only reachable nodes from root (safe at 2,000+ depth).
    std::vector<NodeId> stack;
    stack.push_back(*m_rootId);
    while (!stack.empty()) {
        const NodeId nid = stack.back();
        stack.pop_back();
        if (snap.nodes.find(nid) != snap.nodes.end()) {
            continue;
        }
        const FyreNode* node = findNode(nid);
        if (node == nullptr) {
            continue;
        }
        snap.nodes.emplace(nid, *node);
        for (size_t i = node->childIds.size(); i > 0; --i) {
            stack.push_back(node->childIds[i - 1]);
        }
    }
    return snap;
}

} // namespace fyre::bridge
