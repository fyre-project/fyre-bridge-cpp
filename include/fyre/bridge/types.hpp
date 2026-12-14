#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fyre::bridge {

inline constexpr std::string_view kBridgeVersion = "0.3.0";
inline constexpr std::string_view kSharedVssMediaType = "text/vss";

inline constexpr uint32_t kWireMagic = 0x46595201u; // LE bytes: 01 52 59 46 ("FYR\x01")
inline constexpr size_t kMaxWireFrameBytes = 64u * 1024u * 1024u;
inline constexpr size_t kMaxWireTreeNodes = 500'000u;
inline constexpr size_t kMaxWireCommitOps = 100'000u;
inline constexpr size_t kMaxWireListItems = 500'000u;
inline constexpr size_t kMaxWireStringBytes = 32u * 1024u * 1024u;

// Exact lowercase VML 2.1 Core reserved envelope tags (case-sensitive match only; SPEC.md §3.2).
inline constexpr std::array<std::string_view, 9> kReservedEnvelopeTags = {
    "vml", "head", "body", "title", "meta", "link", "script", "style", "template",
};

[[nodiscard]] inline bool isReservedEnvelopeTag(std::string_view tag) noexcept {
    for (std::string_view reserved : kReservedEnvelopeTags) {
        if (tag == reserved) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] inline std::string makeVmlMediaType(std::string_view dialect) {
    return "text/" + std::string(dialect) + "+vml";
}

[[nodiscard]] inline std::string makeLegacyVmlMediaType(std::string_view dialect) {
    return "application/" + std::string(dialect) + "+vml";
}

[[nodiscard]] inline std::string makeVssMediaType(std::string_view dialect) {
    return "text/" + std::string(dialect) + "+vss";
}

using NodeId = uint64_t;
using TabId = uint64_t;

inline constexpr NodeId kInvalidNodeId = 0;
inline constexpr TabId kInvalidTabId = 0;

enum class Status : int32_t {
    Ok = 0,
    InvalidArgument = 1,
    NoSuchTab = 2,
    OutOfMemory = 3,
    ParseFailed = 4,
    NavigationFailed = 5,
    Shutdown = 6,
    Internal = 7,
};

enum class WireError : uint8_t {
    Ok = 0,
    UnexpectedEof = 1,
    InvalidMagic = 2,
    InvalidTag = 3,
    InvalidUtf8 = 4,
    TrailingBytes = 5,
    LimitExceeded = 6,
    DuplicateNodeId = 7,
    InvalidArgument = 8,
};

[[nodiscard]] constexpr std::string_view wireErrorName(WireError err) noexcept {
    switch (err) {
    case WireError::Ok: return "Ok";
    case WireError::UnexpectedEof: return "UnexpectedEof";
    case WireError::InvalidMagic: return "InvalidMagic";
    case WireError::InvalidTag: return "InvalidTag";
    case WireError::InvalidUtf8: return "InvalidUtf8";
    case WireError::TrailingBytes: return "TrailingBytes";
    case WireError::LimitExceeded: return "LimitExceeded";
    case WireError::DuplicateNodeId: return "DuplicateNodeId";
    case WireError::InvalidArgument: return "InvalidArgument";
    }
    return "Unknown";
}

// Aggregate commit-wide decode budget matching crane-mock v0.3.0 & SPEC.md §4.2.
struct DecodeBudget {
    size_t maxBytes = kMaxWireFrameBytes;
    size_t maxNodes = kMaxWireTreeNodes;
    size_t maxOps = kMaxWireCommitOps;
    size_t maxListItems = kMaxWireListItems;
    size_t maxStringBytes = kMaxWireStringBytes;
    size_t nodesUsed = 0;
    size_t opsUsed = 0;

    [[nodiscard]] bool consumeNode() noexcept {
        if (nodesUsed >= maxNodes) {
            return false;
        }
        ++nodesUsed;
        return true;
    }

    [[nodiscard]] size_t remainingNodes() const noexcept {
        return nodesUsed <= maxNodes ? (maxNodes - nodesUsed) : 0;
    }

    [[nodiscard]] bool consumeOps(size_t count) noexcept {
        if (count > maxOps || opsUsed > maxOps - count) {
            return false;
        }
        opsUsed += count;
        return true;
    }
};

enum class NodeKind : uint8_t {
    Document = 0,
    Element = 1,
    Text = 2,
    Comment = 3,
    DocumentType = 4,
    DocumentFragment = 5,
    Template = 6,
};

namespace InteractionBits {
inline constexpr uint32_t kNone = 0u;
inline constexpr uint32_t kHover = 1u << 0u;
inline constexpr uint32_t kActive = 1u << 1u;
inline constexpr uint32_t kFocus = 1u << 2u;
inline constexpr uint32_t kFocusVisible = 1u << 3u;
inline constexpr uint32_t kDisabled = 1u << 4u;
inline constexpr uint32_t kChecked = 1u << 5u;
} // namespace InteractionBits

namespace KeyModifierBits {
inline constexpr uint32_t kNone = 0u;
inline constexpr uint32_t kShift = 1u << 0u;
inline constexpr uint32_t kControl = 1u << 1u;
inline constexpr uint32_t kAlt = 1u << 2u;
inline constexpr uint32_t kMeta = 1u << 3u;
inline constexpr uint32_t kRepeat = 1u << 4u;
} // namespace KeyModifierBits

enum class ScrollAnchor : uint8_t {
    Top = 0,
    Center = 1,
    Bottom = 2,
    Leading = 3,
    Trailing = 4,
    Nearest = 5,
};

enum class ControlStateSchema : uint8_t {
    None = 0,
    Text = 1,
    Checked = 2,
    Selection = 3,
    Numeric = 4,
    Date = 5,
    MultiDate = 6,
    Color = 7,
};

struct KeyValue {
    std::string key;
    std::string value;

    bool operator==(const KeyValue&) const = default;
};

struct ControlState {
    ControlStateSchema tag = ControlStateSchema::None;
    std::string textValue; // Text, Date (ISO8601), Color (CSS)
    std::optional<int32_t> selectionStart; // UTF-16 code units
    std::optional<int32_t> selectionEnd;   // UTF-16 code units
    bool checkedValue = false;
    std::vector<std::string> listValues;   // Selection, MultiDate
    double numericValue = 0.0;
    std::optional<double> numericMin;
    std::optional<double> numericMax;
    std::optional<double> numericStep;

    [[nodiscard]] static ControlState none() { return {}; }

    [[nodiscard]] static ControlState text(
        std::string value,
        std::optional<int32_t> selStart = std::nullopt,
        std::optional<int32_t> selEnd = std::nullopt) {
        ControlState cs;
        cs.tag = ControlStateSchema::Text;
        cs.textValue = std::move(value);
        cs.selectionStart = selStart;
        cs.selectionEnd = selEnd;
        return cs;
    }

    [[nodiscard]] static ControlState checked(bool value) {
        ControlState cs;
        cs.tag = ControlStateSchema::Checked;
        cs.checkedValue = value;
        return cs;
    }

    [[nodiscard]] static ControlState selection(std::vector<std::string> values) {
        ControlState cs;
        cs.tag = ControlStateSchema::Selection;
        cs.listValues = std::move(values);
        return cs;
    }

    [[nodiscard]] static ControlState numeric(
        double value,
        std::optional<double> min = std::nullopt,
        std::optional<double> max = std::nullopt,
        std::optional<double> step = std::nullopt) {
        ControlState cs;
        cs.tag = ControlStateSchema::Numeric;
        cs.numericValue = value;
        cs.numericMin = min;
        cs.numericMax = max;
        cs.numericStep = step;
        return cs;
    }

    [[nodiscard]] static ControlState date(std::string iso8601) {
        ControlState cs;
        cs.tag = ControlStateSchema::Date;
        cs.textValue = std::move(iso8601);
        return cs;
    }

    [[nodiscard]] static ControlState multiDate(std::vector<std::string> iso8601Values) {
        ControlState cs;
        cs.tag = ControlStateSchema::MultiDate;
        cs.listValues = std::move(iso8601Values);
        return cs;
    }

    [[nodiscard]] static ControlState color(std::string cssValue) {
        ControlState cs;
        cs.tag = ControlStateSchema::Color;
        cs.textValue = std::move(cssValue);
        return cs;
    }

    bool operator==(const ControlState&) const = default;
};

struct SubtreeNode {
    NodeId id = kInvalidNodeId;
    NodeKind kind = NodeKind::Element;
    std::string tagName;
    std::string textValue;
    std::vector<KeyValue> attributes;
    ControlState controlState;
    uint32_t interactionStates = InteractionBits::kNone;
    std::optional<std::vector<std::string>> resolvedStyleStatements;
    std::vector<SubtreeNode> children;

    SubtreeNode() = default;
    SubtreeNode(const SubtreeNode& other);
    SubtreeNode& operator=(const SubtreeNode& other);
    SubtreeNode(SubtreeNode&& other) noexcept = default;
    SubtreeNode& operator=(SubtreeNode&& other) noexcept;
    ~SubtreeNode(); // Iterative teardown (zero recursion; safe at 2,000+ depth).

    [[nodiscard]] std::optional<std::string_view> attribute(std::string_view name) const noexcept {
        for (const auto& kv : attributes) {
            if (kv.key == name) {
                return kv.value;
            }
        }
        return std::nullopt;
    }

    void setAttribute(std::string name, std::string value) {
        for (auto& kv : attributes) {
            if (kv.key == name) {
                kv.value = std::move(value);
                return;
            }
        }
        attributes.push_back(KeyValue{std::move(name), std::move(value)});
    }

    [[nodiscard]] const SubtreeNode* findById(NodeId targetId) const noexcept;
    [[nodiscard]] SubtreeNode* findById(NodeId targetId) noexcept;
    [[nodiscard]] size_t nodeCount() const noexcept;
    [[nodiscard]] size_t maxDepth() const noexcept;
    [[nodiscard]] bool hasDuplicateIds() const;
    [[nodiscard]] SubtreeNode cloneIterative() const;
    void clearChildrenIterative() noexcept;
};

// Shared-reference graph node used to verify O(N) DAG / cycle rejection before wire encoding.
struct SharedSubtreeNode {
    NodeId id = kInvalidNodeId;
    NodeKind kind = NodeKind::Element;
    std::string tagName;
    std::string textValue;
    std::vector<KeyValue> attributes;
    ControlState controlState;
    uint32_t interactionStates = InteractionBits::kNone;
    std::optional<std::vector<std::string>> resolvedStyleStatements;
    std::vector<std::shared_ptr<SharedSubtreeNode>> children;
};

enum class RenderOpTag : uint8_t {
    ResetDocument = 0,
    InsertSubtree = 1,
    RemoveNode = 2,
    SetAttribute = 3,
    RemoveAttribute = 4,
    SetText = 5,
    SetControlState = 6,
    SetFocus = 7,
    SetInteractionStates = 8,
    ScrollTo = 9,
    ScrollIntoView = 10,
    SetResolvedStyles = 11,
    SetInternedStyles = 12,
};

struct RenderOp {
    RenderOpTag tag = RenderOpTag::RemoveNode;
    NodeId nodeId = kInvalidNodeId;
    NodeId parentId = kInvalidNodeId;
    std::optional<NodeId> optionalNodeId;
    std::string name;
    std::string value;
    SubtreeNode subtree;
    ControlState controlState;
    uint64_t acknowledgedEditRevision = 0; // SetControlState (tag = 6)
    uint32_t interactionStates = InteractionBits::kNone;
    double scrollX = 0.0;
    double scrollY = 0.0;
    ScrollAnchor scrollAnchor = ScrollAnchor::Top;
    bool animated = false;
    std::optional<std::vector<std::string>> styleStatements;
    std::vector<uint32_t> styleIndices;

    [[nodiscard]] static RenderOp resetDocument(SubtreeNode root) {
        RenderOp op;
        op.tag = RenderOpTag::ResetDocument;
        op.subtree = std::move(root);
        return op;
    }

    [[nodiscard]] static RenderOp insertSubtree(
        NodeId parent,
        std::optional<NodeId> prevSib,
        SubtreeNode node) {
        RenderOp op;
        op.tag = RenderOpTag::InsertSubtree;
        op.parentId = parent;
        op.optionalNodeId = prevSib;
        op.subtree = std::move(node);
        return op;
    }

    [[nodiscard]] static RenderOp removeNode(NodeId id) {
        RenderOp op;
        op.tag = RenderOpTag::RemoveNode;
        op.nodeId = id;
        return op;
    }

    [[nodiscard]] static RenderOp setAttribute(NodeId id, std::string attrName, std::string attrValue) {
        RenderOp op;
        op.tag = RenderOpTag::SetAttribute;
        op.nodeId = id;
        op.name = std::move(attrName);
        op.value = std::move(attrValue);
        return op;
    }

    [[nodiscard]] static RenderOp removeAttribute(NodeId id, std::string attrName) {
        RenderOp op;
        op.tag = RenderOpTag::RemoveAttribute;
        op.nodeId = id;
        op.name = std::move(attrName);
        return op;
    }

    [[nodiscard]] static RenderOp setText(NodeId id, std::string text) {
        RenderOp op;
        op.tag = RenderOpTag::SetText;
        op.nodeId = id;
        op.value = std::move(text);
        return op;
    }

    [[nodiscard]] static RenderOp setControlState(
        NodeId id,
        ControlState state,
        uint64_t acknowledgedEditRevision = 0) {
        RenderOp op;
        op.tag = RenderOpTag::SetControlState;
        op.nodeId = id;
        op.controlState = std::move(state);
        op.acknowledgedEditRevision = acknowledgedEditRevision;
        return op;
    }

    [[nodiscard]] static RenderOp setFocus(std::optional<NodeId> id) {
        RenderOp op;
        op.tag = RenderOpTag::SetFocus;
        op.optionalNodeId = id;
        return op;
    }

    [[nodiscard]] static RenderOp setInteractionStates(NodeId id, uint32_t bits) {
        RenderOp op;
        op.tag = RenderOpTag::SetInteractionStates;
        op.nodeId = id;
        op.interactionStates = bits;
        return op;
    }

    [[nodiscard]] static RenderOp scrollTo(NodeId id, double x, double y, bool isAnimated) {
        RenderOp op;
        op.tag = RenderOpTag::ScrollTo;
        op.nodeId = id;
        op.scrollX = x;
        op.scrollY = y;
        op.animated = isAnimated;
        return op;
    }

    [[nodiscard]] static RenderOp scrollIntoView(NodeId id, ScrollAnchor anchor, bool isAnimated) {
        RenderOp op;
        op.tag = RenderOpTag::ScrollIntoView;
        op.nodeId = id;
        op.scrollAnchor = anchor;
        op.animated = isAnimated;
        return op;
    }

    [[nodiscard]] static RenderOp setResolvedStyles(
        NodeId id,
        std::optional<std::vector<std::string>> stmts) {
        RenderOp op;
        op.tag = RenderOpTag::SetResolvedStyles;
        op.nodeId = id;
        op.styleStatements = std::move(stmts);
        return op;
    }

    [[nodiscard]] static RenderOp setInternedStyles(NodeId id, std::vector<uint32_t> indices) {
        RenderOp op;
        op.tag = RenderOpTag::SetInternedStyles;
        op.nodeId = id;
        op.styleIndices = std::move(indices);
        return op;
    }
};

struct RenderCommit {
    TabId tabId = kInvalidTabId;
    uint64_t sequence = 0;
    uint64_t timestampNs = 0;
    std::vector<std::string> styleTable;
    std::vector<RenderOp> ops;
};

// Strictly unidirectional upward InputEvent tags: 0..6 ONLY (SPEC.md §4.2).
// Any wire tag >= 7 is rejected with WireError::InvalidTag.
enum class InputEventTag : uint8_t {
    Activate = 0,
    EditControl = 1,
    Key = 2,
    Ime = 3,
    Focus = 4,
    Hover = 5,
    CustomEvent = 6,
};

enum class ImePhase : uint8_t {
    Start = 0,
    Update = 1,
    End = 2,
    Cancel = 3,
};

struct InputEvent {
    InputEventTag tag = InputEventTag::Activate;
    NodeId nodeId = kInvalidNodeId;
    std::optional<NodeId> optionalNodeId; // Key (optional target), Focus (optional target)
    ControlState controlState;            // EditControl
    uint64_t editRevision = 0;            // EditControl monotonic revision counter
    std::string key;                      // Key
    std::string code;                     // Key
    bool flag = false;                    // isDown (Key) or isHovering (Hover)
    uint32_t modifiers = KeyModifierBits::kNone; // Key modifier bitmask
    ImePhase imePhase = ImePhase::Start;  // Ime
    std::string name;                     // text (Ime) or event name (CustomEvent)
    std::optional<std::string> detailJson; // CustomEvent

    [[nodiscard]] static InputEvent activate(NodeId id) {
        InputEvent ev;
        ev.tag = InputEventTag::Activate;
        ev.nodeId = id;
        return ev;
    }

    [[nodiscard]] static InputEvent editControl(
        NodeId id,
        ControlState state,
        uint64_t editRevision = 0) {
        InputEvent ev;
        ev.tag = InputEventTag::EditControl;
        ev.nodeId = id;
        ev.controlState = std::move(state);
        ev.editRevision = editRevision;
        return ev;
    }

    [[nodiscard]] static InputEvent keyEvent(
        std::optional<NodeId> id,
        std::string keyStr,
        std::string codeStr,
        bool isDown,
        uint32_t mods = KeyModifierBits::kNone) {
        InputEvent ev;
        ev.tag = InputEventTag::Key;
        ev.optionalNodeId = id;
        ev.key = std::move(keyStr);
        ev.code = std::move(codeStr);
        ev.flag = isDown;
        ev.modifiers = mods;
        return ev;
    }

    [[nodiscard]] static InputEvent imeEvent(NodeId id, ImePhase phase, std::string text) {
        InputEvent ev;
        ev.tag = InputEventTag::Ime;
        ev.nodeId = id;
        ev.imePhase = phase;
        ev.name = std::move(text);
        return ev;
    }

    [[nodiscard]] static InputEvent focusEvent(std::optional<NodeId> id) {
        InputEvent ev;
        ev.tag = InputEventTag::Focus;
        ev.optionalNodeId = id;
        return ev;
    }

    [[nodiscard]] static InputEvent hoverEvent(NodeId id, bool isHovering) {
        InputEvent ev;
        ev.tag = InputEventTag::Hover;
        ev.nodeId = id;
        ev.flag = isHovering;
        return ev;
    }

    [[nodiscard]] static InputEvent customEvent(
        NodeId id,
        std::string evName,
        std::optional<std::string> json = std::nullopt) {
        InputEvent ev;
        ev.tag = InputEventTag::CustomEvent;
        ev.nodeId = id;
        ev.name = std::move(evName);
        ev.detailJson = std::move(json);
        return ev;
    }

    bool operator==(const InputEvent&) const = default;
};

enum class NavigationKind : uint8_t {
    Committed = 0,
    SameDocumentPush = 1,
    SameDocumentReplace = 2,
    SameDocumentTraverse = 3,
};

enum class PresentationHint : uint8_t {
    None = 0,
    Push = 1,
    Replace = 2,
    Sheet = 3,
    FullScreenCover = 4,
    PopToRoot = 5,
};

struct NavigationEvent {
    TabId tabId = kInvalidTabId;
    NavigationKind kind = NavigationKind::Committed;
    std::string url;
    std::optional<std::string> title;
    int32_t entryIndex = 0;
    std::string entryKey;
    PresentationHint presentationHint = PresentationHint::None;

    bool operator==(const NavigationEvent&) const = default;
};

struct NavigationFailure {
    TabId tabId = kInvalidTabId;
    std::string url;
    std::string message;
    std::optional<int32_t> statusCode;
    bool isOffline = false;

    bool operator==(const NavigationFailure&) const = default;
};

enum class ConnectionStateTag : uint8_t {
    Launch = 0,
    Connecting = 1,
    Connected = 2,
    Disconnected = 3,
    Error = 4,
};

struct ConnectionState {
    ConnectionStateTag tag = ConnectionStateTag::Launch;
    std::optional<std::string> reason;
    NavigationFailure failure;

    [[nodiscard]] static ConnectionState launch() { return {ConnectionStateTag::Launch, std::nullopt, {}}; }
    [[nodiscard]] static ConnectionState connecting() { return {ConnectionStateTag::Connecting, std::nullopt, {}}; }
    [[nodiscard]] static ConnectionState connected() { return {ConnectionStateTag::Connected, std::nullopt, {}}; }
    [[nodiscard]] static ConnectionState disconnected(std::optional<std::string> why = std::nullopt) {
        return {ConnectionStateTag::Disconnected, std::move(why), {}};
    }
    [[nodiscard]] static ConnectionState error(NavigationFailure fail) {
        return {ConnectionStateTag::Error, std::nullopt, std::move(fail)};
    }

    bool operator==(const ConnectionState&) const = default;
};

enum class DialogKind : uint8_t {
    Alert = 0,
    Confirm = 1,
    Prompt = 2,
};

struct DialogRequest {
    uint64_t id = 0;
    TabId tabId = kInvalidTabId;
    DialogKind kind = DialogKind::Alert;
    std::string message;
    std::string defaultText;

    bool operator==(const DialogRequest&) const = default;
};

struct DialogResponse {
    bool accepted = false;
    std::optional<std::string> text;

    bool operator==(const DialogResponse&) const = default;
};

enum class ConsoleLevel : uint8_t {
    Debug = 0,
    Log = 1,
    Info = 2,
    Warning = 3,
    Error = 4,
};

struct ConsoleMessage {
    ConsoleLevel level = ConsoleLevel::Log;
    std::string message;

    bool operator==(const ConsoleMessage&) const = default;
};

enum class FontStyle : uint8_t {
    Normal = 0,
    Italic = 1,
    Oblique = 2,
};

enum class FontDisplay : uint8_t {
    Auto = 0,
    Block = 1,
    Swap = 2,
    Fallback = 3,
    Optional = 4,
};

// CRANE_EVENT_FONT_FACE (kind = 7) wire payload (crane-mock v0.3.0).
// `fontBytes` carries raw binary SFNT/WOFF bytes (NOT UTF-8 string!).
struct FontFacePayload {
    NodeId nodeId = kInvalidNodeId;
    std::string family;
    uint16_t weight = 400;
    FontStyle style = FontStyle::Normal;
    FontDisplay display = FontDisplay::Swap;
    std::optional<std::string> srcUrl;
    std::optional<std::vector<uint8_t>> fontBytes;

    bool operator==(const FontFacePayload&) const = default;
};

struct ClientProfile {
    std::string dialect;
    std::string mediaType;
    std::vector<KeyValue> params;

    [[nodiscard]] std::optional<std::string_view> param(std::string_view key) const noexcept {
        for (const auto& kv : params) {
            if (kv.key == key) {
                return kv.value;
            }
        }
        return std::nullopt;
    }

    void setParam(std::string key, std::string value) {
        for (auto& kv : params) {
            if (kv.key == key) {
                kv.value = std::move(value);
                return;
            }
        }
        params.push_back(KeyValue{std::move(key), std::move(value)});
    }

    bool operator==(const ClientProfile&) const = default;
};

enum class ColorScheme : uint8_t {
    Light = 0,
    Dark = 1,
    System = 2,
};

struct UserPreferences {
    ColorScheme colorScheme = ColorScheme::System;
    bool reducedMotion = false;
    bool highContrast = false;

    bool operator==(const UserPreferences&) const = default;
};

// CSS Environment Variables Level 1 physical TRBL insets + keyboard height (40 bytes on wire).
struct CSSEnv {
    double safeAreaTop = 0.0;
    double safeAreaRight = 0.0;
    double safeAreaBottom = 0.0;
    double safeAreaLeft = 0.0;
    double keyboardHeight = 0.0;

    bool operator==(const CSSEnv&) const = default;
};
using CssEnv = CSSEnv;

struct ReachabilityState {
    bool isConnected = true;
    bool isExpensive = false;
    bool isConstrained = false;
    std::string interfaceKind = "other";

    bool operator==(const ReachabilityState&) const = default;
};

struct DialectCapabilities {
    std::string dialect;
    std::vector<std::string> supportedElements;
    std::vector<std::string> supportedModifiers;
    bool hasSignatureProbe = false;

    bool operator==(const DialectCapabilities&) const = default;
};

struct ElementDefinitionSpec {
    std::string tagName;
    std::vector<std::string> observedAttributes;
    bool formAssociated = false;
    ControlStateSchema controlStateSchema = ControlStateSchema::None;
    std::string defaultAriaRole;
    std::vector<std::string> templateSlots;
    bool contextSpecificModifiers = false;
    std::vector<std::string> jsProperties;
    std::vector<std::string> jsMethods;
    std::vector<std::string> dispatchedEvents;

    bool operator==(const ElementDefinitionSpec&) const = default;
};

struct DialectManifest {
    std::string dialect;
    std::string contentType;
    std::string vssMediaType;
    std::vector<ElementDefinitionSpec> elements;
    std::vector<std::string> modifiers;
    std::vector<std::string> nativeFunctions;
    std::vector<std::string> capabilityIds;

    bool operator==(const DialectManifest&) const = default;
};

struct DevToolsOptions {
    bool enabled = true;
    std::string host = "127.0.0.1";
    uint16_t port = 9222;
    bool enableMcp = false;
    uint16_t mcpPort = 0;

    bool operator==(const DevToolsOptions&) const = default;
};

struct DevToolsInfo {
    bool active = false;
    std::string inspectorUrl;
    std::string frontendUrl;
    std::string mcpUrl;
    uint16_t port = 0;

    bool operator==(const DevToolsInfo&) const = default;
};

enum class LifecycleKind : uint8_t {
    Launch = 0,
    Connecting = 1,
    Disconnected = 2,
    Error = 3,
};

enum class LifecyclePresentation : uint8_t {
    Automatic = 0,
    Overlay = 1,
    Replace = 2,
};

struct VmlStylesheetLink {
    std::string href;
    std::optional<std::string> mediaType;
    std::optional<std::string> mediaQuery;

    bool operator==(const VmlStylesheetLink&) const = default;
};

struct VmlInlineStyleBlock {
    std::optional<std::string> mediaType;
    std::string body;

    bool operator==(const VmlInlineStyleBlock&) const = default;
};

struct VmlLifecycleTemplate {
    LifecycleKind kind = LifecycleKind::Launch;
    LifecyclePresentation presentation = LifecyclePresentation::Automatic;
    SubtreeNode node;
};

struct VmlEnvelopeResult {
    SubtreeNode root;
    std::optional<std::string> title;
    std::vector<VmlStylesheetLink> stylesheetLinks;
    std::vector<VmlInlineStyleBlock> inlineStyles;
    std::vector<FontFacePayload> fontFaces;
    std::vector<VmlLifecycleTemplate> lifecycleTemplates;
};

struct VssDiagnostic {
    uint8_t severity = 0; // 0 = warning, 1 = error
    std::string message;

    bool operator==(const VssDiagnostic&) const = default;
};

struct VssParsedStylesheet {
    uint32_t itemCount = 0;
    uint32_t totalRules = 0;
    std::vector<FontFacePayload> fontFaces;
    std::vector<VssDiagnostic> diagnostics;
};

struct VssInlineStyleStatement {
    bool isReset = false;
    std::string statement;

    bool operator==(const VssInlineStyleStatement&) const = default;
};

struct VssInlineStyle {
    std::vector<KeyValue> customProperties;
    std::vector<VssInlineStyleStatement> statements;
    std::vector<VssDiagnostic> diagnostics;
};

struct VssStylesheetSource {
    std::string url;
    std::optional<std::string> contentType;
    std::string body;

    bool operator==(const VssStylesheetSource&) const = default;
};

struct VssResolveRequest {
    SubtreeNode root;
    std::vector<VssStylesheetSource> stylesheets;
    std::vector<std::pair<std::string, VssStylesheetSource>> registry;
    std::vector<VmlInlineStyleBlock> inlineBlocks;
    double viewportWidth = 1280.0;
    double viewportHeight = 800.0;
    double scaleFactor = 1.0;
    ColorScheme colorScheme = ColorScheme::Dark;
    bool reducedMotion = false;
    bool highContrast = false;
    std::optional<ClientProfile> profile;
    DialectCapabilities capabilities;
};

struct VssResolveResult {
    std::vector<std::string> styleTable;
    std::vector<std::pair<NodeId, std::vector<uint32_t>>> nodeStyleIndices;
    std::vector<FontFacePayload> fontFaces;
    std::vector<VssDiagnostic> diagnostics;
};

struct HostQuerySummary {
    bool isStarted = false;
    bool isShutdown = false;
    bool isOffline = false;
    uint32_t openTabCount = 0;
    uint32_t recordedInputs = 0;
    uint32_t recordedNavs = 0;
    uint32_t recordedDialogs = 0;
    uint32_t recordedProfiles = 0;
    uint32_t recordedReachability = 0;
    uint32_t recordedPrefs = 0;
    uint32_t recordedMemory = 0;
    uint32_t capabilityCount = 0;
    uint64_t layoutUpdateCount = 0;
    uint64_t flushStorageCount = 0;
    uint64_t resyncRequestCount = 0;
};

struct TabHistory {
    int32_t currentIndex = -1;
    int32_t baseIndex = 0;
    std::vector<std::string> urls;
};

struct RecordedInput {
    TabId tabId = kInvalidTabId;
    InputEvent event;
};

enum class RecordedNavActionKind : uint8_t {
    Navigate = 0,
    Reload = 1,
    GoHistory = 2,
};

struct RecordedNavigation {
    TabId tabId = kInvalidTabId;
    RecordedNavActionKind kind = RecordedNavActionKind::Navigate;
    std::string url;
    int64_t historyDelta = 0;
};

struct RecordedDialog {
    uint64_t requestId = 0;
    DialogResponse response;
};

enum class WireJsonKind : uint32_t {
    SubtreeNode = 1,
    RenderCommit = 2,
    InputEvent = 3,
    NavigationEvent = 4,
    ClientProfile = 5,
    DialectManifest = 6,
};

} // namespace fyre::bridge
