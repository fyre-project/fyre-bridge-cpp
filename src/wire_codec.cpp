#include "fyre/bridge/wire_codec.hpp"

#include <bit>
#include <limits>
#include <unordered_set>
#include <utility>

namespace fyre::bridge {

namespace {

inline constexpr size_t kMinSubtreeNodeWireBytes = 31u;
inline constexpr size_t kMinElementSpecWireBytes = 31u;
inline constexpr size_t kMinRenderOpWireBytes = 2u;
inline constexpr size_t kMinFontFaceWireBytes = 18u;

} // namespace

// ============================================================================
// Strict RFC 3629 UTF-8 Validation
// ============================================================================

bool isValidUtf8(std::span<const uint8_t> bytes) noexcept {
    size_t i = 0;
    const size_t n = bytes.size();
    while (i < n) {
        const uint8_t b0 = bytes[i];
        if (b0 <= 0x7Fu) {
            ++i;
            continue;
        }
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            if (i + 1 >= n) {
                return false;
            }
            const uint8_t b1 = bytes[i + 1];
            if ((b1 & 0xC0u) != 0x80u) {
                return false;
            }
            i += 2;
            continue;
        }
        if (b0 == 0xE0u) {
            if (i + 2 >= n) {
                return false;
            }
            const uint8_t b1 = bytes[i + 1];
            const uint8_t b2 = bytes[i + 2];
            if (b1 < 0xA0u || b1 > 0xBFu || (b2 & 0xC0u) != 0x80u) {
                return false;
            }
            i += 3;
            continue;
        }
        if ((b0 >= 0xE1u && b0 <= 0xECu) || (b0 >= 0xEEu && b0 <= 0xEFu)) {
            if (i + 2 >= n) {
                return false;
            }
            const uint8_t b1 = bytes[i + 1];
            const uint8_t b2 = bytes[i + 2];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
                return false;
            }
            i += 3;
            continue;
        }
        if (b0 == 0xEDu) {
            // Reject UTF-16 surrogates U+D800..U+DFFF (b1 must be 0x80..0x9F).
            if (i + 2 >= n) {
                return false;
            }
            const uint8_t b1 = bytes[i + 1];
            const uint8_t b2 = bytes[i + 2];
            if (b1 < 0x80u || b1 > 0x9Fu || (b2 & 0xC0u) != 0x80u) {
                return false;
            }
            i += 3;
            continue;
        }
        if (b0 == 0xF0u) {
            if (i + 3 >= n) {
                return false;
            }
            const uint8_t b1 = bytes[i + 1];
            const uint8_t b2 = bytes[i + 2];
            const uint8_t b3 = bytes[i + 3];
            if (b1 < 0x90u || b1 > 0xBFu || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
                return false;
            }
            i += 4;
            continue;
        }
        if (b0 >= 0xF1u && b0 <= 0xF3u) {
            if (i + 3 >= n) {
                return false;
            }
            const uint8_t b1 = bytes[i + 1];
            const uint8_t b2 = bytes[i + 2];
            const uint8_t b3 = bytes[i + 3];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
                return false;
            }
            i += 4;
            continue;
        }
        if (b0 == 0xF4u) {
            // Reject > U+10FFFF (b1 must be 0x80..0x8F).
            if (i + 3 >= n) {
                return false;
            }
            const uint8_t b1 = bytes[i + 1];
            const uint8_t b2 = bytes[i + 2];
            const uint8_t b3 = bytes[i + 3];
            if (b1 < 0x80u || b1 > 0x8Fu || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
                return false;
            }
            i += 4;
            continue;
        }
        return false;
    }
    return true;
}

bool isValidUtf8(std::string_view bytes) noexcept {
    if (bytes.empty()) {
        return true;
    }
    return isValidUtf8(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(bytes.data()),
        bytes.size()));
}

// ============================================================================
// SubtreeNode Iterative Lifecycle & Queries (Safe at 2,000+ Depth)
// ============================================================================

void SubtreeNode::clearChildrenIterative() noexcept {
    if (children.empty()) {
        return;
    }
    // Use an explicit heap stack so tearing down arbitrarily deep trees uses O(1) call stack.
    try {
        std::vector<SubtreeNode> stack;
        stack.reserve(children.size());
        for (auto& ch : children) {
            stack.push_back(std::move(ch));
        }
        children.clear();

        while (!stack.empty()) {
            SubtreeNode current = std::move(stack.back());
            stack.pop_back();
            for (auto& ch : current.children) {
                stack.push_back(std::move(ch));
            }
            current.children.clear();
        }
    } catch (...) {
        // Fallback under extreme OOM: swap out and iteratively release one chain at a time.
        while (!children.empty()) {
            std::vector<SubtreeNode> next;
            for (auto& ch : children) {
                if (!ch.children.empty()) {
                    // Move grandchildren up if possible; otherwise clear in place.
                    ch.children.clear();
                }
            }
            children.clear();
        }
    }
}

SubtreeNode::~SubtreeNode() {
    clearChildrenIterative();
}

SubtreeNode::SubtreeNode(const SubtreeNode& other) {
    struct CopyTask {
        const SubtreeNode* src;
        SubtreeNode* dst;
    };
    std::vector<CopyTask> stack;
    stack.push_back({&other, this});

    while (!stack.empty()) {
        const CopyTask task = stack.back();
        stack.pop_back();

        task.dst->id = task.src->id;
        task.dst->kind = task.src->kind;
        task.dst->tagName = task.src->tagName;
        task.dst->textValue = task.src->textValue;
        task.dst->attributes = task.src->attributes;
        task.dst->controlState = task.src->controlState;
        task.dst->interactionStates = task.src->interactionStates;
        task.dst->resolvedStyleStatements = task.src->resolvedStyleStatements;
        task.dst->children.resize(task.src->children.size());

        for (size_t i = task.src->children.size(); i > 0; --i) {
            stack.push_back({&task.src->children[i - 1], &task.dst->children[i - 1]});
        }
    }
}

SubtreeNode& SubtreeNode::operator=(const SubtreeNode& other) {
    if (this != &other) {
        SubtreeNode copy(other);
        *this = std::move(copy);
    }
    return *this;
}

SubtreeNode& SubtreeNode::operator=(SubtreeNode&& other) noexcept {
    if (this != &other) {
        clearChildrenIterative();
        id = other.id;
        kind = other.kind;
        tagName = std::move(other.tagName);
        textValue = std::move(other.textValue);
        attributes = std::move(other.attributes);
        controlState = std::move(other.controlState);
        interactionStates = other.interactionStates;
        resolvedStyleStatements = std::move(other.resolvedStyleStatements);
        children = std::move(other.children);
        other.id = kInvalidNodeId;
        other.children.clear();
    }
    return *this;
}

const SubtreeNode* SubtreeNode::findById(NodeId targetId) const noexcept {
    try {
        std::vector<const SubtreeNode*> stack;
        stack.push_back(this);
        while (!stack.empty()) {
            const SubtreeNode* cur = stack.back();
            stack.pop_back();
            if (cur->id == targetId) {
                return cur;
            }
            for (size_t i = cur->children.size(); i > 0; --i) {
                stack.push_back(&cur->children[i - 1]);
            }
        }
    } catch (...) {
        return nullptr;
    }
    return nullptr;
}

SubtreeNode* SubtreeNode::findById(NodeId targetId) noexcept {
    try {
        std::vector<SubtreeNode*> stack;
        stack.push_back(this);
        while (!stack.empty()) {
            SubtreeNode* cur = stack.back();
            stack.pop_back();
            if (cur->id == targetId) {
                return cur;
            }
            for (size_t i = cur->children.size(); i > 0; --i) {
                stack.push_back(&cur->children[i - 1]);
            }
        }
    } catch (...) {
        return nullptr;
    }
    return nullptr;
}

size_t SubtreeNode::nodeCount() const noexcept {
    try {
        std::vector<const SubtreeNode*> stack;
        stack.push_back(this);
        size_t total = 0;
        while (!stack.empty()) {
            const SubtreeNode* cur = stack.back();
            stack.pop_back();
            ++total;
            for (size_t i = cur->children.size(); i > 0; --i) {
                stack.push_back(&cur->children[i - 1]);
            }
        }
        return total;
    } catch (...) {
        return 0;
    }
}

size_t SubtreeNode::maxDepth() const noexcept {
    try {
        std::vector<std::pair<const SubtreeNode*, size_t>> stack;
        stack.push_back({this, 0});
        size_t deepest = 0;
        while (!stack.empty()) {
            const auto [cur, depth] = stack.back();
            stack.pop_back();
            if (depth > deepest) {
                deepest = depth;
            }
            for (size_t i = cur->children.size(); i > 0; --i) {
                stack.push_back({&cur->children[i - 1], depth + 1});
            }
        }
        return deepest;
    } catch (...) {
        return 0;
    }
}

bool SubtreeNode::hasDuplicateIds() const {
    return !validateSubtreeUniqueIds(*this);
}

SubtreeNode SubtreeNode::cloneIterative() const {
    return SubtreeNode(*this);
}

// ============================================================================
// Iterative Unique-ID & DAG Validation (O(N))
// ============================================================================

bool validateSubtreeUniqueIds(const SubtreeNode& root, size_t maxNodes) {
    std::unordered_set<NodeId> seen;
    std::vector<const SubtreeNode*> stack;
    stack.push_back(&root);
    size_t count = 0;

    while (!stack.empty()) {
        const SubtreeNode* node = stack.back();
        stack.pop_back();
        if (++count > maxNodes) {
            return false;
        }
        if (!seen.insert(node->id).second) {
            return false;
        }
        for (size_t i = node->children.size(); i > 0; --i) {
            stack.push_back(&node->children[i - 1]);
        }
    }
    return true;
}

bool validateSharedSubtreeDag(
    const std::shared_ptr<SharedSubtreeNode>& root,
    size_t maxNodes) {
    if (!root) {
        return false;
    }
    std::unordered_set<const SharedSubtreeNode*> seenPtrs;
    std::unordered_set<NodeId> seenIds;
    std::vector<const SharedSubtreeNode*> stack;
    stack.push_back(root.get());
    size_t count = 0;

    while (!stack.empty()) {
        const SharedSubtreeNode* node = stack.back();
        stack.pop_back();
        if (node == nullptr || ++count > maxNodes) {
            return false;
        }
        if (!seenPtrs.insert(node).second) {
            return false; // Shared-reference DAG or cycle detected in O(N)
        }
        if (!seenIds.insert(node->id).second) {
            return false; // Duplicate NodeID detected in O(N)
        }
        for (size_t i = node->children.size(); i > 0; --i) {
            if (!node->children[i - 1]) {
                return false;
            }
            stack.push_back(node->children[i - 1].get());
        }
    }
    return true;
}

std::optional<SubtreeNode> materializeSharedSubtree(
    const std::shared_ptr<SharedSubtreeNode>& root,
    size_t maxNodes) {
    if (!validateSharedSubtreeDag(root, maxNodes)) {
        return std::nullopt;
    }

    SubtreeNode out;
    struct Task {
        const SharedSubtreeNode* src;
        SubtreeNode* dst;
    };
    std::vector<Task> stack;
    stack.push_back({root.get(), &out});

    while (!stack.empty()) {
        const Task task = stack.back();
        stack.pop_back();

        task.dst->id = task.src->id;
        task.dst->kind = task.src->kind;
        task.dst->tagName = task.src->tagName;
        task.dst->textValue = task.src->textValue;
        task.dst->attributes = task.src->attributes;
        task.dst->controlState = task.src->controlState;
        task.dst->interactionStates = task.src->interactionStates;
        task.dst->resolvedStyleStatements = task.src->resolvedStyleStatements;
        task.dst->children.resize(task.src->children.size());

        for (size_t i = task.src->children.size(); i > 0; --i) {
            stack.push_back({task.src->children[i - 1].get(), &task.dst->children[i - 1]});
        }
    }
    return out;
}

// ============================================================================
// WireEncoder
// ============================================================================

void WireEncoder::writeU8(uint8_t v) {
    m_buf.push_back(v);
}

void WireEncoder::writeBool(bool v) {
    writeU8(v ? 1u : 0u);
}

void WireEncoder::writeU16(uint16_t v) {
    m_buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    m_buf.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
}

void WireEncoder::writeU32(uint32_t v) {
    m_buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    m_buf.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    m_buf.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    m_buf.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
}

void WireEncoder::writeI32(int32_t v) {
    writeU32(static_cast<uint32_t>(v));
}

void WireEncoder::writeU64(uint64_t v) {
    for (unsigned shift = 0; shift < 64u; shift += 8u) {
        m_buf.push_back(static_cast<uint8_t>((v >> shift) & 0xFFu));
    }
}

void WireEncoder::writeI64(int64_t v) {
    writeU64(static_cast<uint64_t>(v));
}

void WireEncoder::writeF64(double v) {
    writeU64(std::bit_cast<uint64_t>(v));
}

void WireEncoder::writeStr(std::string_view s) {
    writeU32(static_cast<uint32_t>(s.size()));
    if (!s.empty()) {
        const auto* begin = reinterpret_cast<const uint8_t*>(s.data());
        m_buf.insert(m_buf.end(), begin, begin + s.size());
    }
}

void WireEncoder::writeBytes(std::span<const uint8_t> b) {
    writeU32(static_cast<uint32_t>(b.size()));
    if (!b.empty()) {
        m_buf.insert(m_buf.end(), b.begin(), b.end());
    }
}

void WireEncoder::writeOptStr(const std::optional<std::string>& s) {
    if (s.has_value()) {
        writeU8(1u);
        writeStr(*s);
    } else {
        writeU8(0u);
    }
}

void WireEncoder::writeOptBytes(const std::optional<std::vector<uint8_t>>& b) {
    if (b.has_value()) {
        writeU8(1u);
        writeBytes(*b);
    } else {
        writeU8(0u);
    }
}

void WireEncoder::writeOptU64(const std::optional<uint64_t>& v) {
    if (v.has_value()) {
        writeU8(1u);
        writeU64(*v);
    } else {
        writeU8(0u);
    }
}

void WireEncoder::writeOptI32(const std::optional<int32_t>& v) {
    if (v.has_value()) {
        writeU8(1u);
        writeI32(*v);
    } else {
        writeU8(0u);
    }
}

void WireEncoder::writeOptF64(const std::optional<double>& v) {
    if (v.has_value()) {
        writeU8(1u);
        writeF64(*v);
    } else {
        writeU8(0u);
    }
}

void WireEncoder::writeStrList(const std::vector<std::string>& list) {
    writeU32(static_cast<uint32_t>(list.size()));
    for (const auto& item : list) {
        writeStr(item);
    }
}

void WireEncoder::writeOptStrList(const std::optional<std::vector<std::string>>& list) {
    if (list.has_value()) {
        writeU8(1u);
        writeStrList(*list);
    } else {
        writeU8(0u);
    }
}

void WireEncoder::writeKVList(const std::vector<KeyValue>& list) {
    writeU32(static_cast<uint32_t>(list.size()));
    for (const auto& kv : list) {
        writeStr(kv.key);
        writeStr(kv.value);
    }
}

void WireEncoder::writeControlState(const ControlState& cs) {
    writeU8(static_cast<uint8_t>(cs.tag));
    switch (cs.tag) {
    case ControlStateSchema::None:
        break;
    case ControlStateSchema::Text:
        writeStr(cs.textValue);
        writeOptI32(cs.selectionStart);
        writeOptI32(cs.selectionEnd);
        break;
    case ControlStateSchema::Checked:
        writeBool(cs.checkedValue);
        break;
    case ControlStateSchema::Selection:
        writeStrList(cs.listValues);
        break;
    case ControlStateSchema::Numeric:
        writeF64(cs.numericValue);
        writeOptF64(cs.numericMin);
        writeOptF64(cs.numericMax);
        writeOptF64(cs.numericStep);
        break;
    case ControlStateSchema::Date:
    case ControlStateSchema::Color:
        writeStr(cs.textValue);
        break;
    case ControlStateSchema::MultiDate:
        writeStrList(cs.listValues);
        break;
    }
}

bool WireEncoder::writeSubtreeNode(const SubtreeNode& root) {
    if (!validateSubtreeUniqueIds(root)) {
        return false;
    }

    std::vector<const SubtreeNode*> stack;
    stack.push_back(&root);

    while (!stack.empty()) {
        const SubtreeNode* node = stack.back();
        stack.pop_back();

        writeU64(node->id);
        writeU8(static_cast<uint8_t>(node->kind));
        writeStr(node->tagName);
        writeStr(node->textValue);
        writeKVList(node->attributes);
        writeControlState(node->controlState);
        writeU32(node->interactionStates);
        writeOptStrList(node->resolvedStyleStatements);
        writeU32(static_cast<uint32_t>(node->children.size()));

        for (size_t i = node->children.size(); i > 0; --i) {
            stack.push_back(&node->children[i - 1]);
        }
    }
    return true;
}

bool WireEncoder::writeSharedSubtreeNode(const std::shared_ptr<SharedSubtreeNode>& root) {
    if (!validateSharedSubtreeDag(root)) {
        return false;
    }

    std::vector<const SharedSubtreeNode*> stack;
    stack.push_back(root.get());

    while (!stack.empty()) {
        const SharedSubtreeNode* node = stack.back();
        stack.pop_back();

        writeU64(node->id);
        writeU8(static_cast<uint8_t>(node->kind));
        writeStr(node->tagName);
        writeStr(node->textValue);
        writeKVList(node->attributes);
        writeControlState(node->controlState);
        writeU32(node->interactionStates);
        writeOptStrList(node->resolvedStyleStatements);
        writeU32(static_cast<uint32_t>(node->children.size()));

        for (size_t i = node->children.size(); i > 0; --i) {
            stack.push_back(node->children[i - 1].get());
        }
    }
    return true;
}

bool WireEncoder::writeRenderOp(const RenderOp& op) {
    writeU8(static_cast<uint8_t>(op.tag));
    switch (op.tag) {
    case RenderOpTag::ResetDocument:
        return writeSubtreeNode(op.subtree);
    case RenderOpTag::InsertSubtree:
        writeU64(op.parentId);
        writeOptU64(op.optionalNodeId);
        return writeSubtreeNode(op.subtree);
    case RenderOpTag::RemoveNode:
        writeU64(op.nodeId);
        return true;
    case RenderOpTag::SetAttribute:
        writeU64(op.nodeId);
        writeStr(op.name);
        writeStr(op.value);
        return true;
    case RenderOpTag::RemoveAttribute:
        writeU64(op.nodeId);
        writeStr(op.name);
        return true;
    case RenderOpTag::SetText:
        writeU64(op.nodeId);
        writeStr(op.value);
        return true;
    case RenderOpTag::SetControlState:
        writeU64(op.nodeId);
        writeControlState(op.controlState);
        writeU64(op.acknowledgedEditRevision);
        return true;
    case RenderOpTag::SetFocus:
        writeOptU64(op.optionalNodeId);
        return true;
    case RenderOpTag::SetInteractionStates:
        writeU64(op.nodeId);
        writeU32(op.interactionStates);
        return true;
    case RenderOpTag::ScrollTo:
        writeU64(op.nodeId);
        writeF64(op.scrollX);
        writeF64(op.scrollY);
        writeBool(op.animated);
        return true;
    case RenderOpTag::ScrollIntoView:
        writeU64(op.nodeId);
        writeU8(static_cast<uint8_t>(op.scrollAnchor));
        writeBool(op.animated);
        return true;
    case RenderOpTag::SetResolvedStyles:
        writeU64(op.nodeId);
        writeOptStrList(op.styleStatements);
        return true;
    case RenderOpTag::SetInternedStyles:
        writeU64(op.nodeId);
        writeU32(static_cast<uint32_t>(op.styleIndices.size()));
        for (uint32_t idx : op.styleIndices) {
            writeU32(idx);
        }
        return true;
    }
    return false;
}

bool WireEncoder::writeRenderOpList(const std::vector<RenderOp>& ops) {
    writeU32(static_cast<uint32_t>(ops.size()));
    for (const auto& op : ops) {
        if (!writeRenderOp(op)) {
            return false;
        }
    }
    return true;
}

bool WireEncoder::writeRenderCommit(const RenderCommit& commit) {
    writeU32(kWireMagic);
    writeU64(commit.tabId);
    writeU64(commit.sequence);
    writeU64(commit.timestampNs);
    writeStrList(commit.styleTable);
    return writeRenderOpList(commit.ops);
}

void WireEncoder::writeNavigationEvent(const NavigationEvent& ev) {
    writeU64(ev.tabId);
    writeU8(static_cast<uint8_t>(ev.kind));
    writeStr(ev.url);
    writeOptStr(ev.title);
    writeI32(ev.entryIndex);
    writeStr(ev.entryKey);
    writeU8(static_cast<uint8_t>(ev.presentationHint));
}

void WireEncoder::writeNavigationFailure(const NavigationFailure& fail) {
    writeU64(fail.tabId);
    writeStr(fail.url);
    writeStr(fail.message);
    writeOptI32(fail.statusCode);
    writeBool(fail.isOffline);
}

void WireEncoder::writeConnectionState(const ConnectionState& state) {
    writeU8(static_cast<uint8_t>(state.tag));
    if (state.tag == ConnectionStateTag::Disconnected) {
        writeOptStr(state.reason);
    } else if (state.tag == ConnectionStateTag::Error) {
        writeNavigationFailure(state.failure);
    }
}

void WireEncoder::writeDialogRequest(const DialogRequest& req) {
    writeU64(req.id);
    writeU64(req.tabId);
    writeU8(static_cast<uint8_t>(req.kind));
    writeStr(req.message);
    writeStr(req.defaultText);
}

void WireEncoder::writeDialogResponse(const DialogResponse& resp) {
    writeBool(resp.accepted);
    writeOptStr(resp.text);
}

void WireEncoder::writeFontFacePayload(const FontFacePayload& ff) {
    writeU64(ff.nodeId);
    writeStr(ff.family);
    writeU16(ff.weight);
    writeU8(static_cast<uint8_t>(ff.style));
    writeU8(static_cast<uint8_t>(ff.display));
    writeOptStr(ff.srcUrl);
    writeOptBytes(ff.fontBytes);
}

void WireEncoder::writeInputEvent(const InputEvent& ev) {
    writeU8(static_cast<uint8_t>(ev.tag));
    switch (ev.tag) {
    case InputEventTag::Activate:
        writeU64(ev.nodeId);
        break;
    case InputEventTag::EditControl:
        writeU64(ev.nodeId);
        writeControlState(ev.controlState);
        writeU64(ev.editRevision);
        break;
    case InputEventTag::Key:
        writeOptU64(ev.optionalNodeId);
        writeStr(ev.key);
        writeStr(ev.code);
        writeBool(ev.flag);
        writeU32(ev.modifiers);
        break;
    case InputEventTag::Ime:
        writeU64(ev.nodeId);
        writeU8(static_cast<uint8_t>(ev.imePhase));
        writeStr(ev.name);
        break;
    case InputEventTag::Focus:
        writeOptU64(ev.optionalNodeId);
        break;
    case InputEventTag::Hover:
        writeU64(ev.nodeId);
        writeBool(ev.flag);
        break;
    case InputEventTag::CustomEvent:
        writeU64(ev.nodeId);
        writeStr(ev.name);
        writeOptStr(ev.detailJson);
        break;
    }
}

void WireEncoder::writeClientProfile(const ClientProfile& prof) {
    writeStr(prof.dialect);
    writeStr(prof.mediaType);
    writeKVList(prof.params);
}

void WireEncoder::writeDialectCapabilities(const DialectCapabilities& caps) {
    writeStr(caps.dialect);
    writeStrList(caps.supportedElements);
    writeStrList(caps.supportedModifiers);
    writeBool(caps.hasSignatureProbe);
}

void WireEncoder::writeUserPreferences(const UserPreferences& prefs) {
    writeU8(static_cast<uint8_t>(prefs.colorScheme));
    writeBool(prefs.reducedMotion);
    writeBool(prefs.highContrast);
}

void WireEncoder::writeCssEnv(const CSSEnv& env) {
    writeF64(env.safeAreaTop);
    writeF64(env.safeAreaRight);
    writeF64(env.safeAreaBottom);
    writeF64(env.safeAreaLeft);
    writeF64(env.keyboardHeight);
}

void WireEncoder::writeReachabilityState(const ReachabilityState& state) {
    writeBool(state.isConnected);
    writeBool(state.isExpensive);
    writeBool(state.isConstrained);
    writeStr(state.interfaceKind);
}

void WireEncoder::writeElementDefinitionSpec(const ElementDefinitionSpec& spec) {
    writeStr(spec.tagName);
    writeStrList(spec.observedAttributes);
    writeBool(spec.formAssociated);
    writeU8(static_cast<uint8_t>(spec.controlStateSchema));
    writeStr(spec.defaultAriaRole);
    writeStrList(spec.templateSlots);
    writeBool(spec.contextSpecificModifiers);
    writeStrList(spec.jsProperties);
    writeStrList(spec.jsMethods);
    writeStrList(spec.dispatchedEvents);
}

void WireEncoder::writeDialectManifest(const DialectManifest& manifest) {
    writeU32(kWireMagic);
    writeStr(manifest.dialect);
    writeStr(manifest.contentType);
    writeStr(manifest.vssMediaType);
    writeU32(static_cast<uint32_t>(manifest.elements.size()));
    for (const auto& elem : manifest.elements) {
        writeElementDefinitionSpec(elem);
    }
    writeStrList(manifest.modifiers);
    writeStrList(manifest.nativeFunctions);
    writeStrList(manifest.capabilityIds);
}

void WireEncoder::writeDevToolsOptions(const DevToolsOptions& opts) {
    writeBool(opts.enabled);
    writeStr(opts.host);
    writeU16(opts.port);
    writeBool(opts.enableMcp);
    writeU16(opts.mcpPort);
}

void WireEncoder::writeDevToolsInfo(const DevToolsInfo& info) {
    writeBool(info.active);
    writeStr(info.inspectorUrl);
    writeStr(info.frontendUrl);
    writeStr(info.mcpUrl);
    writeU16(info.port);
}

bool WireEncoder::writeVssResolveRequest(const VssResolveRequest& req) {
    writeU32(kWireMagic);
    if (!writeSubtreeNode(req.root)) {
        return false;
    }

    writeU32(static_cast<uint32_t>(req.stylesheets.size()));
    for (const auto& s : req.stylesheets) {
        writeStr(s.url);
        writeOptStr(s.contentType);
        writeStr(s.body);
    }

    writeU32(static_cast<uint32_t>(req.registry.size()));
    for (const auto& [key, sheet] : req.registry) {
        writeStr(key);
        writeStr(sheet.url);
        writeOptStr(sheet.contentType);
        writeStr(sheet.body);
    }

    writeU32(static_cast<uint32_t>(req.inlineBlocks.size()));
    for (const auto& blk : req.inlineBlocks) {
        writeOptStr(blk.mediaType);
        writeStr(blk.body);
    }

    writeF64(req.viewportWidth);
    writeF64(req.viewportHeight);
    writeF64(req.scaleFactor);
    writeU8(static_cast<uint8_t>(req.colorScheme));
    writeBool(req.reducedMotion);
    writeBool(req.highContrast);
    if (req.profile.has_value()) {
        writeU8(1u);
        writeClientProfile(*req.profile);
    } else {
        writeU8(0u);
    }

    writeDialectCapabilities(req.capabilities);
    return true;
}

// ============================================================================
// WireDecoder
// ============================================================================

bool WireDecoder::checkFrameBudget() noexcept {
    if (m_data.size() > m_budget.maxBytes) {
        m_error = WireError::LimitExceeded;
        return false;
    }
    return true;
}

bool WireDecoder::checkListPrealloc(
    size_t count,
    size_t maxItems,
    size_t minItemBytes) noexcept {
    if (count > maxItems) {
        m_error = WireError::LimitExceeded;
        return false;
    }
    if (minItemBytes > 0 && count > remaining() / minItemBytes) {
        m_error = WireError::UnexpectedEof;
        return false;
    }
    return true;
}

bool WireDecoder::expectEnd() noexcept {
    if (m_pos != m_data.size()) {
        m_error = WireError::TrailingBytes;
        return false;
    }
    return true;
}

bool WireDecoder::readU8(uint8_t& out) {
    if (remaining() < 1u) {
        m_error = WireError::UnexpectedEof;
        return false;
    }
    out = m_data[m_pos++];
    return true;
}

bool WireDecoder::readBool(bool& out) {
    uint8_t v = 0;
    if (!readU8(v)) {
        return false;
    }
    out = (v != 0u);
    return true;
}

bool WireDecoder::readU16(uint16_t& out) {
    if (remaining() < 2u) {
        m_error = WireError::UnexpectedEof;
        return false;
    }
    out = static_cast<uint16_t>(
        static_cast<uint16_t>(m_data[m_pos])
        | (static_cast<uint16_t>(m_data[m_pos + 1]) << 8u));
    m_pos += 2u;
    return true;
}

bool WireDecoder::readU32(uint32_t& out) {
    if (remaining() < 4u) {
        m_error = WireError::UnexpectedEof;
        return false;
    }
    out = static_cast<uint32_t>(m_data[m_pos])
        | (static_cast<uint32_t>(m_data[m_pos + 1]) << 8u)
        | (static_cast<uint32_t>(m_data[m_pos + 2]) << 16u)
        | (static_cast<uint32_t>(m_data[m_pos + 3]) << 24u);
    m_pos += 4u;
    return true;
}

bool WireDecoder::readI32(int32_t& out) {
    uint32_t raw = 0;
    if (!readU32(raw)) {
        return false;
    }
    out = static_cast<int32_t>(raw);
    return true;
}

bool WireDecoder::readU64(uint64_t& out) {
    if (remaining() < 8u) {
        m_error = WireError::UnexpectedEof;
        return false;
    }
    uint64_t v = 0;
    for (unsigned i = 0; i < 8u; ++i) {
        v |= static_cast<uint64_t>(m_data[m_pos + i]) << (i * 8u);
    }
    m_pos += 8u;
    out = v;
    return true;
}

bool WireDecoder::readI64(int64_t& out) {
    uint64_t raw = 0;
    if (!readU64(raw)) {
        return false;
    }
    out = static_cast<int64_t>(raw);
    return true;
}

bool WireDecoder::readF64(double& out) {
    uint64_t bits = 0;
    if (!readU64(bits)) {
        return false;
    }
    out = std::bit_cast<double>(bits);
    return true;
}

bool WireDecoder::readRawSlice(std::span<const uint8_t>& out) {
    uint32_t len = 0;
    if (!readU32(len)) {
        return false;
    }
    if (static_cast<size_t>(len) > m_budget.maxStringBytes) {
        m_error = WireError::LimitExceeded;
        return false;
    }
    if (static_cast<size_t>(len) > remaining()) {
        m_error = WireError::UnexpectedEof;
        return false;
    }
    out = m_data.subspan(m_pos, len);
    m_pos += len;
    return true;
}

bool WireDecoder::readStr(std::string& out) {
    std::span<const uint8_t> slice;
    if (!readRawSlice(slice)) {
        return false;
    }
    if (!isValidUtf8(slice)) {
        m_error = WireError::InvalidUtf8;
        return false;
    }
    out.assign(reinterpret_cast<const char*>(slice.data()), slice.size());
    return true;
}

bool WireDecoder::readBytes(std::vector<uint8_t>& out) {
    std::span<const uint8_t> slice;
    if (!readRawSlice(slice)) {
        return false;
    }
    out.assign(slice.begin(), slice.end());
    return true;
}

bool WireDecoder::readOptStr(std::optional<std::string>& out) {
    uint8_t present = 0;
    if (!readU8(present)) {
        return false;
    }
    if (present == 0u) {
        out.reset();
        return true;
    }
    std::string val;
    if (!readStr(val)) {
        return false;
    }
    out = std::move(val);
    return true;
}

bool WireDecoder::readOptBytes(std::optional<std::vector<uint8_t>>& out) {
    uint8_t present = 0;
    if (!readU8(present)) {
        return false;
    }
    if (present == 0u) {
        out.reset();
        return true;
    }
    std::vector<uint8_t> val;
    if (!readBytes(val)) {
        return false;
    }
    out = std::move(val);
    return true;
}

bool WireDecoder::readOptU64(std::optional<uint64_t>& out) {
    uint8_t present = 0;
    if (!readU8(present)) {
        return false;
    }
    if (present == 0u) {
        out.reset();
        return true;
    }
    uint64_t val = 0;
    if (!readU64(val)) {
        return false;
    }
    out = val;
    return true;
}

bool WireDecoder::readOptI32(std::optional<int32_t>& out) {
    uint8_t present = 0;
    if (!readU8(present)) {
        return false;
    }
    if (present == 0u) {
        out.reset();
        return true;
    }
    int32_t val = 0;
    if (!readI32(val)) {
        return false;
    }
    out = val;
    return true;
}

bool WireDecoder::readOptF64(std::optional<double>& out) {
    uint8_t present = 0;
    if (!readU8(present)) {
        return false;
    }
    if (present == 0u) {
        out.reset();
        return true;
    }
    double val = 0.0;
    if (!readF64(val)) {
        return false;
    }
    out = val;
    return true;
}

bool WireDecoder::readStrList(std::vector<std::string>& out) {
    uint32_t count = 0;
    if (!readU32(count)) {
        return false;
    }
    if (!checkListPrealloc(count, m_budget.maxListItems, 4u)) {
        return false;
    }
    out.clear();
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        std::string item;
        if (!readStr(item)) {
            return false;
        }
        out.push_back(std::move(item));
    }
    return true;
}

bool WireDecoder::readOptStrList(std::optional<std::vector<std::string>>& out) {
    uint8_t present = 0;
    if (!readU8(present)) {
        return false;
    }
    if (present == 0u) {
        out.reset();
        return true;
    }
    std::vector<std::string> list;
    if (!readStrList(list)) {
        return false;
    }
    out = std::move(list);
    return true;
}

bool WireDecoder::readKVList(std::vector<KeyValue>& out) {
    uint32_t count = 0;
    if (!readU32(count)) {
        return false;
    }
    if (!checkListPrealloc(count, m_budget.maxListItems, 8u)) {
        return false;
    }
    out.clear();
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        KeyValue kv;
        if (!readStr(kv.key) || !readStr(kv.value)) {
            return false;
        }
        out.push_back(std::move(kv));
    }
    return true;
}

bool WireDecoder::readControlState(ControlState& out) {
    uint8_t tag = 0;
    if (!readU8(tag)) {
        return false;
    }
    if (tag > static_cast<uint8_t>(ControlStateSchema::Color)) {
        m_error = WireError::InvalidTag;
        return false;
    }
    out = ControlState{};
    out.tag = static_cast<ControlStateSchema>(tag);
    switch (out.tag) {
    case ControlStateSchema::None:
        return true;
    case ControlStateSchema::Text:
        return readStr(out.textValue)
            && readOptI32(out.selectionStart)
            && readOptI32(out.selectionEnd);
    case ControlStateSchema::Checked:
        return readBool(out.checkedValue);
    case ControlStateSchema::Selection:
        return readStrList(out.listValues);
    case ControlStateSchema::Numeric:
        return readF64(out.numericValue)
            && readOptF64(out.numericMin)
            && readOptF64(out.numericMax)
            && readOptF64(out.numericStep);
    case ControlStateSchema::Date:
    case ControlStateSchema::Color:
        return readStr(out.textValue);
    case ControlStateSchema::MultiDate:
        return readStrList(out.listValues);
    }
    m_error = WireError::InvalidTag;
    return false;
}

bool WireDecoder::readSubtreeNode(SubtreeNode& out, bool enforceUniqueIds) {
    if (!checkFrameBudget()) {
        return false;
    }

    struct Frame {
        SubtreeNode node;
        size_t expectedChildren = 0;
    };

    std::vector<Frame> stack;
    std::unordered_set<NodeId> seenIds;
    size_t pendingChildren = 0;

    while (true) {
        if (!stack.empty() && pendingChildren > 0) {
            --pendingChildren;
        }
        if (!m_budget.consumeNode()) {
            m_error = WireError::LimitExceeded;
            return false;
        }

        SubtreeNode node;
        if (!readU64(node.id)) {
            return false;
        }
        uint8_t kindRaw = 0;
        if (!readU8(kindRaw)) {
            return false;
        }
        if (kindRaw > static_cast<uint8_t>(NodeKind::Template)) {
            m_error = WireError::InvalidTag;
            return false;
        }
        node.kind = static_cast<NodeKind>(kindRaw);

        if (enforceUniqueIds && !seenIds.insert(node.id).second) {
            m_error = WireError::DuplicateNodeId;
            return false;
        }

        if (!readStr(node.tagName)
            || !readStr(node.textValue)
            || !readKVList(node.attributes)
            || !readControlState(node.controlState)
            || !readU32(node.interactionStates)
            || !readOptStrList(node.resolvedStyleStatements)) {
            return false;
        }

        uint32_t childCount = 0;
        if (!readU32(childCount)) {
            return false;
        }

        if (childCount > 0) {
            if (static_cast<size_t>(childCount) > m_budget.maxListItems) {
                m_error = WireError::LimitExceeded;
                return false;
            }
            const size_t remNodes = m_budget.remainingNodes();
            if (static_cast<size_t>(childCount) > remNodes
                || pendingChildren > remNodes - static_cast<size_t>(childCount)) {
                m_error = WireError::LimitExceeded;
                return false;
            }
            const size_t nextPending = pendingChildren + static_cast<size_t>(childCount);
            if (!checkListPrealloc(nextPending, remNodes, kMinSubtreeNodeWireBytes)) {
                return false;
            }
            pendingChildren = nextPending;
            node.children.reserve(childCount);
            stack.push_back(Frame{std::move(node), static_cast<size_t>(childCount)});
            continue;
        }

        SubtreeNode completed = std::move(node);
        while (!stack.empty()) {
            Frame& parent = stack.back();
            parent.node.children.push_back(std::move(completed));
            if (parent.node.children.size() < parent.expectedChildren) {
                break;
            }
            completed = std::move(parent.node);
            stack.pop_back();
        }
        if (stack.empty()) {
            out = std::move(completed);
            return true;
        }
    }
}

bool WireDecoder::readRenderOp(RenderOp& out) {
    uint8_t tag = 0;
    if (!readU8(tag)) {
        return false;
    }
    if (tag > static_cast<uint8_t>(RenderOpTag::SetInternedStyles)) {
        m_error = WireError::InvalidTag;
        return false;
    }
    out = RenderOp{};
    out.tag = static_cast<RenderOpTag>(tag);

    switch (out.tag) {
    case RenderOpTag::ResetDocument:
        return readSubtreeNode(out.subtree, true);
    case RenderOpTag::InsertSubtree:
        return readU64(out.parentId)
            && readOptU64(out.optionalNodeId)
            && readSubtreeNode(out.subtree, true);
    case RenderOpTag::RemoveNode:
        return readU64(out.nodeId);
    case RenderOpTag::SetAttribute:
        return readU64(out.nodeId)
            && readStr(out.name)
            && readStr(out.value);
    case RenderOpTag::RemoveAttribute:
        return readU64(out.nodeId) && readStr(out.name);
    case RenderOpTag::SetText:
        return readU64(out.nodeId) && readStr(out.value);
    case RenderOpTag::SetControlState:
        return readU64(out.nodeId)
            && readControlState(out.controlState)
            && readU64(out.acknowledgedEditRevision);
    case RenderOpTag::SetFocus:
        return readOptU64(out.optionalNodeId);
    case RenderOpTag::SetInteractionStates:
        return readU64(out.nodeId) && readU32(out.interactionStates);
    case RenderOpTag::ScrollTo:
        return readU64(out.nodeId)
            && readF64(out.scrollX)
            && readF64(out.scrollY)
            && readBool(out.animated);
    case RenderOpTag::ScrollIntoView: {
        uint8_t anchorRaw = 0;
        if (!readU64(out.nodeId) || !readU8(anchorRaw)) {
            return false;
        }
        if (anchorRaw > static_cast<uint8_t>(ScrollAnchor::Nearest)) {
            m_error = WireError::InvalidTag;
            return false;
        }
        out.scrollAnchor = static_cast<ScrollAnchor>(anchorRaw);
        return readBool(out.animated);
    }
    case RenderOpTag::SetResolvedStyles:
        return readU64(out.nodeId) && readOptStrList(out.styleStatements);
    case RenderOpTag::SetInternedStyles: {
        uint32_t count = 0;
        if (!readU64(out.nodeId) || !readU32(count)) {
            return false;
        }
        if (!checkListPrealloc(count, m_budget.maxListItems, 4u)) {
            return false;
        }
        out.styleIndices.clear();
        out.styleIndices.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t idx = 0;
            if (!readU32(idx)) {
                return false;
            }
            out.styleIndices.push_back(idx);
        }
        return true;
    }
    }
    m_error = WireError::InvalidTag;
    return false;
}

bool WireDecoder::readRenderCommit(RenderCommit& out) {
    if (!checkFrameBudget()) {
        return false;
    }
    uint32_t magic = 0;
    if (!readU32(magic)) {
        return false;
    }
    if (magic != kWireMagic) {
        m_error = WireError::InvalidMagic;
        return false;
    }
    out = RenderCommit{};
    if (!readU64(out.tabId)
        || !readU64(out.sequence)
        || !readU64(out.timestampNs)
        || !readStrList(out.styleTable)) {
        return false;
    }
    uint32_t opCount = 0;
    if (!readU32(opCount)) {
        return false;
    }
    if (!m_budget.consumeOps(opCount)) {
        m_error = WireError::LimitExceeded;
        return false;
    }
    if (!checkListPrealloc(opCount, m_budget.maxOps, kMinRenderOpWireBytes)) {
        return false;
    }
    out.ops.reserve(opCount);
    for (uint32_t i = 0; i < opCount; ++i) {
        RenderOp op;
        if (!readRenderOp(op)) {
            return false;
        }
        out.ops.push_back(std::move(op));
    }
    return expectEnd();
}

bool WireDecoder::readNavigationEvent(NavigationEvent& out) {
    uint8_t kindRaw = 0;
    uint8_t hintRaw = 0;
    out = NavigationEvent{};
    if (!readU64(out.tabId)
        || !readU8(kindRaw)
        || !readStr(out.url)
        || !readOptStr(out.title)
        || !readI32(out.entryIndex)
        || !readStr(out.entryKey)
        || !readU8(hintRaw)) {
        return false;
    }
    if (kindRaw > static_cast<uint8_t>(NavigationKind::SameDocumentTraverse)
        || hintRaw > static_cast<uint8_t>(PresentationHint::PopToRoot)) {
        m_error = WireError::InvalidTag;
        return false;
    }
    out.kind = static_cast<NavigationKind>(kindRaw);
    out.presentationHint = static_cast<PresentationHint>(hintRaw);
    return true;
}

bool WireDecoder::readNavigationFailure(NavigationFailure& out) {
    out = NavigationFailure{};
    return readU64(out.tabId)
        && readStr(out.url)
        && readStr(out.message)
        && readOptI32(out.statusCode)
        && readBool(out.isOffline);
}

bool WireDecoder::readConnectionState(ConnectionState& out) {
    uint8_t tag = 0;
    if (!readU8(tag)) {
        return false;
    }
    if (tag > static_cast<uint8_t>(ConnectionStateTag::Error)) {
        m_error = WireError::InvalidTag;
        return false;
    }
    out = ConnectionState{};
    out.tag = static_cast<ConnectionStateTag>(tag);
    if (out.tag == ConnectionStateTag::Disconnected) {
        return readOptStr(out.reason);
    }
    if (out.tag == ConnectionStateTag::Error) {
        return readNavigationFailure(out.failure);
    }
    return true;
}

bool WireDecoder::readDialogRequest(DialogRequest& out) {
    uint8_t kindRaw = 0;
    out = DialogRequest{};
    if (!readU64(out.id)
        || !readU64(out.tabId)
        || !readU8(kindRaw)
        || !readStr(out.message)
        || !readStr(out.defaultText)) {
        return false;
    }
    if (kindRaw > static_cast<uint8_t>(DialogKind::Prompt)) {
        m_error = WireError::InvalidTag;
        return false;
    }
    out.kind = static_cast<DialogKind>(kindRaw);
    return true;
}

bool WireDecoder::readDialogResponse(DialogResponse& out) {
    out = DialogResponse{};
    return readBool(out.accepted) && readOptStr(out.text);
}

bool WireDecoder::readConsoleMessage(ConsoleMessage& out) {
    uint8_t lvl = 0;
    out = ConsoleMessage{};
    if (!readU8(lvl) || !readStr(out.message)) {
        return false;
    }
    if (lvl > static_cast<uint8_t>(ConsoleLevel::Error)) {
        m_error = WireError::InvalidTag;
        return false;
    }
    out.level = static_cast<ConsoleLevel>(lvl);
    return true;
}

bool WireDecoder::readFontFacePayload(FontFacePayload& out) {
    uint8_t styleRaw = 0;
    uint8_t displayRaw = 0;
    out = FontFacePayload{};
    if (!readU64(out.nodeId)
        || !readStr(out.family)
        || !readU16(out.weight)
        || !readU8(styleRaw)
        || !readU8(displayRaw)) {
        return false;
    }
    if (styleRaw > static_cast<uint8_t>(FontStyle::Oblique)
        || displayRaw > static_cast<uint8_t>(FontDisplay::Optional)) {
        m_error = WireError::InvalidTag;
        return false;
    }
    out.style = static_cast<FontStyle>(styleRaw);
    out.display = static_cast<FontDisplay>(displayRaw);
    return readOptStr(out.srcUrl) && readOptBytes(out.fontBytes);
}

bool WireDecoder::readInputEvent(InputEvent& out) {
    uint8_t tag = 0;
    if (!readU8(tag)) {
        return false;
    }
    // Strictly reject tag >= 7 (legacy two-way bindings permanently removed; SPEC.md §4.2).
    if (tag > static_cast<uint8_t>(InputEventTag::CustomEvent)) {
        m_error = WireError::InvalidTag;
        return false;
    }
    out = InputEvent{};
    out.tag = static_cast<InputEventTag>(tag);

    switch (out.tag) {
    case InputEventTag::Activate:
        return readU64(out.nodeId);
    case InputEventTag::EditControl: {
        if (!readU64(out.nodeId) || !readControlState(out.controlState)) {
            return false;
        }
        if (remaining() >= 8u) {
            return readU64(out.editRevision);
        }
        if (remaining() == 0u) {
            out.editRevision = 0;
            return true;
        }
        m_error = WireError::UnexpectedEof;
        return false;
    }
    case InputEventTag::Key:
        return readOptU64(out.optionalNodeId)
            && readStr(out.key)
            && readStr(out.code)
            && readBool(out.flag)
            && readU32(out.modifiers);
    case InputEventTag::Ime: {
        uint8_t phaseRaw = 0;
        if (!readU64(out.nodeId) || !readU8(phaseRaw) || !readStr(out.name)) {
            return false;
        }
        if (phaseRaw > static_cast<uint8_t>(ImePhase::Cancel)) {
            m_error = WireError::InvalidTag;
            return false;
        }
        out.imePhase = static_cast<ImePhase>(phaseRaw);
        return true;
    }
    case InputEventTag::Focus:
        return readOptU64(out.optionalNodeId);
    case InputEventTag::Hover:
        return readU64(out.nodeId) && readBool(out.flag);
    case InputEventTag::CustomEvent:
        return readU64(out.nodeId)
            && readStr(out.name)
            && readOptStr(out.detailJson);
    }
    m_error = WireError::InvalidTag;
    return false;
}

bool WireDecoder::readClientProfile(ClientProfile& out) {
    out = ClientProfile{};
    return readStr(out.dialect) && readStr(out.mediaType) && readKVList(out.params);
}

bool WireDecoder::readUserPreferences(UserPreferences& out) {
    uint8_t cs = 0;
    out = UserPreferences{};
    if (!readU8(cs) || !readBool(out.reducedMotion) || !readBool(out.highContrast)) {
        return false;
    }
    if (cs > static_cast<uint8_t>(ColorScheme::System)) {
        m_error = WireError::InvalidTag;
        return false;
    }
    out.colorScheme = static_cast<ColorScheme>(cs);
    return true;
}

bool WireDecoder::readCssEnv(CSSEnv& out) {
    out = CSSEnv{};
    return readF64(out.safeAreaTop)
        && readF64(out.safeAreaRight)
        && readF64(out.safeAreaBottom)
        && readF64(out.safeAreaLeft)
        && readF64(out.keyboardHeight);
}

bool WireDecoder::readReachabilityState(ReachabilityState& out) {
    out = ReachabilityState{};
    return readBool(out.isConnected)
        && readBool(out.isExpensive)
        && readBool(out.isConstrained)
        && readStr(out.interfaceKind);
}

bool WireDecoder::readElementDefinitionSpec(ElementDefinitionSpec& out) {
    uint8_t schemaRaw = 0;
    out = ElementDefinitionSpec{};
    if (!readStr(out.tagName)
        || !readStrList(out.observedAttributes)
        || !readBool(out.formAssociated)
        || !readU8(schemaRaw)) {
        return false;
    }
    if (schemaRaw > static_cast<uint8_t>(ControlStateSchema::Color)) {
        m_error = WireError::InvalidTag;
        return false;
    }
    out.controlStateSchema = static_cast<ControlStateSchema>(schemaRaw);
    return readStr(out.defaultAriaRole)
        && readStrList(out.templateSlots)
        && readBool(out.contextSpecificModifiers)
        && readStrList(out.jsProperties)
        && readStrList(out.jsMethods)
        && readStrList(out.dispatchedEvents);
}

bool WireDecoder::readDialectManifest(DialectManifest& out) {
    if (!checkFrameBudget()) {
        return false;
    }
    uint32_t magic = 0;
    if (!readU32(magic)) {
        return false;
    }
    if (magic != kWireMagic) {
        m_error = WireError::InvalidMagic;
        return false;
    }
    out = DialectManifest{};
    if (!readStr(out.dialect)
        || !readStr(out.contentType)
        || !readStr(out.vssMediaType)) {
        return false;
    }
    uint32_t elemCount = 0;
    if (!readU32(elemCount)) {
        return false;
    }
    if (!checkListPrealloc(elemCount, m_budget.maxListItems, kMinElementSpecWireBytes)) {
        return false;
    }
    out.elements.reserve(elemCount);
    for (uint32_t i = 0; i < elemCount; ++i) {
        ElementDefinitionSpec spec;
        if (!readElementDefinitionSpec(spec)) {
            return false;
        }
        out.elements.push_back(std::move(spec));
    }
    if (!readStrList(out.modifiers)
        || !readStrList(out.nativeFunctions)
        || !readStrList(out.capabilityIds)) {
        return false;
    }
    return expectEnd();
}

bool WireDecoder::readDevToolsOptions(DevToolsOptions& out) {
    out = DevToolsOptions{};
    return readBool(out.enabled)
        && readStr(out.host)
        && readU16(out.port)
        && readBool(out.enableMcp)
        && readU16(out.mcpPort);
}

bool WireDecoder::readDevToolsInfo(DevToolsInfo& out) {
    out = DevToolsInfo{};
    return readBool(out.active)
        && readStr(out.inspectorUrl)
        && readStr(out.frontendUrl)
        && readStr(out.mcpUrl)
        && readU16(out.port);
}

bool WireDecoder::readVmlEnvelopeResult(VmlEnvelopeResult& out) {
    out = VmlEnvelopeResult{};
    if (!readSubtreeNode(out.root, true) || !readOptStr(out.title)) {
        return false;
    }

    uint32_t linkCount = 0;
    if (!readU32(linkCount) || !checkListPrealloc(linkCount, m_budget.maxListItems, 6u)) {
        return false;
    }
    out.stylesheetLinks.reserve(linkCount);
    for (uint32_t i = 0; i < linkCount; ++i) {
        VmlStylesheetLink link;
        if (!readStr(link.href) || !readOptStr(link.mediaType) || !readOptStr(link.mediaQuery)) {
            return false;
        }
        out.stylesheetLinks.push_back(std::move(link));
    }

    uint32_t inlineCount = 0;
    if (!readU32(inlineCount) || !checkListPrealloc(inlineCount, m_budget.maxListItems, 5u)) {
        return false;
    }
    out.inlineStyles.reserve(inlineCount);
    for (uint32_t i = 0; i < inlineCount; ++i) {
        VmlInlineStyleBlock blk;
        if (!readOptStr(blk.mediaType) || !readStr(blk.body)) {
            return false;
        }
        out.inlineStyles.push_back(std::move(blk));
    }

    uint32_t ffCount = 0;
    if (!readU32(ffCount) || !checkListPrealloc(ffCount, m_budget.maxListItems, kMinFontFaceWireBytes)) {
        return false;
    }
    out.fontFaces.reserve(ffCount);
    for (uint32_t i = 0; i < ffCount; ++i) {
        FontFacePayload ff;
        if (!readFontFacePayload(ff)) {
            return false;
        }
        out.fontFaces.push_back(std::move(ff));
    }

    uint32_t tmplCount = 0;
    if (!readU32(tmplCount)
        || !checkListPrealloc(tmplCount, m_budget.maxListItems, 2u + kMinSubtreeNodeWireBytes)) {
        return false;
    }
    out.lifecycleTemplates.reserve(tmplCount);
    for (uint32_t i = 0; i < tmplCount; ++i) {
        uint8_t kindRaw = 0;
        uint8_t presRaw = 0;
        VmlLifecycleTemplate tmpl;
        if (!readU8(kindRaw) || !readU8(presRaw)) {
            return false;
        }
        if (kindRaw > static_cast<uint8_t>(LifecycleKind::Error)
            || presRaw > static_cast<uint8_t>(LifecyclePresentation::Replace)) {
            m_error = WireError::InvalidTag;
            return false;
        }
        tmpl.kind = static_cast<LifecycleKind>(kindRaw);
        tmpl.presentation = static_cast<LifecyclePresentation>(presRaw);
        if (!readSubtreeNode(tmpl.node, true)) {
            return false;
        }
        out.lifecycleTemplates.push_back(std::move(tmpl));
    }
    return true;
}

bool WireDecoder::readVssParsedStylesheet(VssParsedStylesheet& out) {
    if (!checkFrameBudget()) {
        return false;
    }
    uint32_t magic = 0;
    if (!readU32(magic)) {
        return false;
    }
    if (magic != kWireMagic) {
        m_error = WireError::InvalidMagic;
        return false;
    }
    out = VssParsedStylesheet{};
    if (!readU32(out.itemCount) || !readU32(out.totalRules)) {
        return false;
    }

    uint32_t ffCount = 0;
    if (!readU32(ffCount) || !checkListPrealloc(ffCount, m_budget.maxListItems, kMinFontFaceWireBytes)) {
        return false;
    }
    out.fontFaces.reserve(ffCount);
    for (uint32_t i = 0; i < ffCount; ++i) {
        FontFacePayload ff;
        if (!readFontFacePayload(ff)) {
            return false;
        }
        out.fontFaces.push_back(std::move(ff));
    }

    uint32_t diagCount = 0;
    if (!readU32(diagCount) || !checkListPrealloc(diagCount, m_budget.maxListItems, 5u)) {
        return false;
    }
    out.diagnostics.reserve(diagCount);
    for (uint32_t i = 0; i < diagCount; ++i) {
        VssDiagnostic d;
        if (!readU8(d.severity) || !readStr(d.message)) {
            return false;
        }
        out.diagnostics.push_back(std::move(d));
    }
    return true;
}

bool WireDecoder::readVssInlineStyle(VssInlineStyle& out) {
    if (!checkFrameBudget()) {
        return false;
    }
    uint32_t magic = 0;
    if (!readU32(magic)) {
        return false;
    }
    if (magic != kWireMagic) {
        m_error = WireError::InvalidMagic;
        return false;
    }
    out = VssInlineStyle{};
    if (!readKVList(out.customProperties)) {
        return false;
    }

    uint32_t stmtCount = 0;
    if (!readU32(stmtCount) || !checkListPrealloc(stmtCount, m_budget.maxListItems, 1u)) {
        return false;
    }
    out.statements.reserve(stmtCount);
    for (uint32_t i = 0; i < stmtCount; ++i) {
        uint8_t kind = 0;
        if (!readU8(kind)) {
            return false;
        }
        if (kind == 0u) {
            out.statements.push_back(VssInlineStyleStatement{true, {}});
        } else if (kind == 1u) {
            std::string stmt;
            if (!readStr(stmt)) {
                return false;
            }
            out.statements.push_back(VssInlineStyleStatement{false, std::move(stmt)});
        } else {
            m_error = WireError::InvalidTag;
            return false;
        }
    }

    uint32_t diagCount = 0;
    if (!readU32(diagCount) || !checkListPrealloc(diagCount, m_budget.maxListItems, 5u)) {
        return false;
    }
    out.diagnostics.reserve(diagCount);
    for (uint32_t i = 0; i < diagCount; ++i) {
        VssDiagnostic d;
        if (!readU8(d.severity) || !readStr(d.message)) {
            return false;
        }
        out.diagnostics.push_back(std::move(d));
    }
    return true;
}

bool WireDecoder::readVssResolveResult(VssResolveResult& out) {
    if (!checkFrameBudget()) {
        return false;
    }
    uint32_t magic = 0;
    if (!readU32(magic)) {
        return false;
    }
    if (magic != kWireMagic) {
        m_error = WireError::InvalidMagic;
        return false;
    }
    out = VssResolveResult{};
    if (!readStrList(out.styleTable)) {
        return false;
    }

    uint32_t mapCount = 0;
    if (!readU32(mapCount) || !checkListPrealloc(mapCount, m_budget.maxListItems, 12u)) {
        return false;
    }
    out.nodeStyleIndices.reserve(mapCount);
    for (uint32_t i = 0; i < mapCount; ++i) {
        NodeId nid = kInvalidNodeId;
        uint32_t idxCount = 0;
        if (!readU64(nid) || !readU32(idxCount)
            || !checkListPrealloc(idxCount, m_budget.maxListItems, 4u)) {
            return false;
        }
        std::vector<uint32_t> indices;
        indices.reserve(idxCount);
        for (uint32_t j = 0; j < idxCount; ++j) {
            uint32_t idx = 0;
            if (!readU32(idx)) {
                return false;
            }
            indices.push_back(idx);
        }
        out.nodeStyleIndices.emplace_back(nid, std::move(indices));
    }

    uint32_t ffCount = 0;
    if (!readU32(ffCount) || !checkListPrealloc(ffCount, m_budget.maxListItems, kMinFontFaceWireBytes)) {
        return false;
    }
    out.fontFaces.reserve(ffCount);
    for (uint32_t i = 0; i < ffCount; ++i) {
        FontFacePayload ff;
        if (!readFontFacePayload(ff)) {
            return false;
        }
        out.fontFaces.push_back(std::move(ff));
    }

    uint32_t diagCount = 0;
    if (!readU32(diagCount) || !checkListPrealloc(diagCount, m_budget.maxListItems, 5u)) {
        return false;
    }
    out.diagnostics.reserve(diagCount);
    for (uint32_t i = 0; i < diagCount; ++i) {
        VssDiagnostic d;
        if (!readU8(d.severity) || !readStr(d.message)) {
            return false;
        }
        out.diagnostics.push_back(std::move(d));
    }
    return true;
}

bool WireDecoder::readHostQuerySummary(HostQuerySummary& out) {
    uint32_t magic = 0;
    if (!readU32(magic)) {
        return false;
    }
    if (magic != kWireMagic) {
        m_error = WireError::InvalidMagic;
        return false;
    }
    out = HostQuerySummary{};
    return readBool(out.isStarted)
        && readBool(out.isShutdown)
        && readBool(out.isOffline)
        && readU32(out.openTabCount)
        && readU32(out.recordedInputs)
        && readU32(out.recordedNavs)
        && readU32(out.recordedDialogs)
        && readU32(out.recordedProfiles)
        && readU32(out.recordedReachability)
        && readU32(out.recordedPrefs)
        && readU32(out.recordedMemory)
        && readU32(out.capabilityCount)
        && readU64(out.layoutUpdateCount)
        && readU64(out.flushStorageCount)
        && readU64(out.resyncRequestCount);
}

bool WireDecoder::readTabHistory(TabHistory& out) {
    out = TabHistory{};
    return readI32(out.currentIndex)
        && readI32(out.baseIndex)
        && readStrList(out.urls);
}

bool WireDecoder::readRecordedInputs(std::vector<RecordedInput>& out) {
    uint32_t count = 0;
    if (!readU32(count) || !checkListPrealloc(count, m_budget.maxListItems, 10u)) {
        return false;
    }
    out.clear();
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        RecordedInput item;
        if (!readU64(item.tabId) || !readInputEvent(item.event)) {
            return false;
        }
        out.push_back(std::move(item));
    }
    return true;
}

bool WireDecoder::readRecordedNavs(std::vector<RecordedNavigation>& out) {
    uint32_t count = 0;
    if (!readU32(count) || !checkListPrealloc(count, m_budget.maxListItems, 9u)) {
        return false;
    }
    out.clear();
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        RecordedNavigation item;
        uint8_t actionRaw = 0;
        if (!readU64(item.tabId) || !readU8(actionRaw)) {
            return false;
        }
        if (actionRaw > static_cast<uint8_t>(RecordedNavActionKind::GoHistory)) {
            m_error = WireError::InvalidTag;
            return false;
        }
        item.kind = static_cast<RecordedNavActionKind>(actionRaw);
        if (item.kind == RecordedNavActionKind::Navigate) {
            if (!readStr(item.url)) {
                return false;
            }
        } else if (item.kind == RecordedNavActionKind::GoHistory) {
            if (!readI64(item.historyDelta)) {
                return false;
            }
        }
        out.push_back(std::move(item));
    }
    return true;
}

bool WireDecoder::readRecordedDialogs(std::vector<RecordedDialog>& out) {
    uint32_t count = 0;
    if (!readU32(count) || !checkListPrealloc(count, m_budget.maxListItems, 10u)) {
        return false;
    }
    out.clear();
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        RecordedDialog item;
        if (!readU64(item.requestId) || !readDialogResponse(item.response)) {
            return false;
        }
        out.push_back(std::move(item));
    }
    return true;
}

// ============================================================================
// High-Level Exact-Consumption Decoders
// ============================================================================

WireResult<RenderCommit> decodeRenderCommit(std::span<const uint8_t> bytes, DecodeBudget budget) {
    WireDecoder dec(bytes, budget);
    RenderCommit commit;
    if (!dec.readRenderCommit(commit)) {
        return {std::nullopt, dec.lastError()};
    }
    return {std::move(commit), WireError::Ok};
}

WireResult<DialectManifest> decodeDialectManifest(
    std::span<const uint8_t> bytes,
    DecodeBudget budget) {
    WireDecoder dec(bytes, budget);
    DialectManifest manifest;
    if (!dec.readDialectManifest(manifest)) {
        return {std::nullopt, dec.lastError()};
    }
    return {std::move(manifest), WireError::Ok};
}

WireResult<InputEvent> decodeInputEvent(std::span<const uint8_t> bytes, DecodeBudget budget) {
    if (bytes.size() > budget.maxBytes) {
        return {std::nullopt, WireError::LimitExceeded};
    }
    WireDecoder dec(bytes, budget);
    InputEvent ev;
    if (!dec.readInputEvent(ev) || !dec.expectEnd()) {
        return {std::nullopt, dec.lastError()};
    }
    return {std::move(ev), WireError::Ok};
}

WireResult<std::vector<InputEvent>> decodeInputEventBundle(
    std::span<const uint8_t> bytes,
    DecodeBudget budget) {
    if (bytes.size() > budget.maxBytes) {
        return {std::nullopt, WireError::LimitExceeded};
    }
    WireDecoder dec(bytes, budget);
    uint32_t count = 0;
    if (!dec.readU32(count)) {
        return {std::nullopt, dec.lastError()};
    }
    if (static_cast<size_t>(count) > budget.maxListItems) {
        return {std::nullopt, WireError::LimitExceeded};
    }
    if (static_cast<size_t>(count) > dec.remaining() / 5u) {
        return {std::nullopt, WireError::UnexpectedEof};
    }
    std::vector<InputEvent> events;
    events.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        std::vector<uint8_t> frame;
        if (!dec.readBytes(frame)) {
            return {std::nullopt, dec.lastError()};
        }
        auto evRes = decodeInputEvent(frame, budget);
        if (!evRes.ok()) {
            return {std::nullopt, evRes.error};
        }
        events.push_back(std::move(*evRes.value));
    }
    if (!dec.expectEnd()) {
        return {std::nullopt, dec.lastError()};
    }
    return {std::move(events), WireError::Ok};
}

WireResult<FontFacePayload> decodeFontFacePayload(
    std::span<const uint8_t> bytes,
    DecodeBudget budget) {
    if (bytes.size() > budget.maxBytes) {
        return {std::nullopt, WireError::LimitExceeded};
    }
    WireDecoder dec(bytes, budget);
    FontFacePayload ff;
    if (!dec.readFontFacePayload(ff) || !dec.expectEnd()) {
        return {std::nullopt, dec.lastError()};
    }
    return {std::move(ff), WireError::Ok};
}

WireResult<CSSEnv> decodeCssEnv(std::span<const uint8_t> bytes, DecodeBudget budget) {
    if (bytes.size() > budget.maxBytes) {
        return {std::nullopt, WireError::LimitExceeded};
    }
    WireDecoder dec(bytes, budget);
    CSSEnv env;
    if (!dec.readCssEnv(env) || !dec.expectEnd()) {
        return {std::nullopt, dec.lastError()};
    }
    return {std::move(env), WireError::Ok};
}

WireResult<SubtreeNode> decodeSubtreeNode(
    std::span<const uint8_t> bytes,
    DecodeBudget budget,
    bool enforceUniqueIds) {
    if (bytes.size() > budget.maxBytes) {
        return {std::nullopt, WireError::LimitExceeded};
    }
    WireDecoder dec(bytes, budget);
    SubtreeNode node;
    if (!dec.readSubtreeNode(node, enforceUniqueIds) || !dec.expectEnd()) {
        return {std::nullopt, dec.lastError()};
    }
    return {std::move(node), WireError::Ok};
}

} // namespace fyre::bridge
