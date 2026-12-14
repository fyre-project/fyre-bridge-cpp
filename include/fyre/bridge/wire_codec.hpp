#pragma once

#include "fyre/bridge/types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace fyre::bridge {

// Strict RFC 3629 UTF-8 validator (rejects overlongs, surrogates U+D800..U+DFFF, > U+10FFFF).
[[nodiscard]] bool isValidUtf8(std::string_view bytes) noexcept;
[[nodiscard]] bool isValidUtf8(std::span<const uint8_t> bytes) noexcept;

// Iterative O(N) unique-ID check (safe at 2,000+ depth).
[[nodiscard]] bool validateSubtreeUniqueIds(
    const SubtreeNode& root,
    size_t maxNodes = kMaxWireTreeNodes);

// Iterative O(N) DAG / cycle + duplicate-ID check for shared-pointer graphs.
[[nodiscard]] bool validateSharedSubtreeDag(
    const std::shared_ptr<SharedSubtreeNode>& root,
    size_t maxNodes = kMaxWireTreeNodes);

// Iteratively converts a validated shared-pointer tree to a value SubtreeNode; nullopt on DAG/dup IDs.
[[nodiscard]] std::optional<SubtreeNode> materializeSharedSubtree(
    const std::shared_ptr<SharedSubtreeNode>& root,
    size_t maxNodes = kMaxWireTreeNodes);

template <typename T>
struct WireResult {
    std::optional<T> value;
    WireError error = WireError::Ok;

    [[nodiscard]] bool ok() const noexcept {
        return error == WireError::Ok && value.has_value();
    }

    explicit operator bool() const noexcept { return ok(); }
};

class WireEncoder {
public:
    void reserve(size_t bytes) { m_buf.reserve(bytes); }

    void writeU8(uint8_t v);
    void writeBool(bool v);
    void writeU16(uint16_t v);
    void writeU32(uint32_t v);
    void writeI32(int32_t v);
    void writeU64(uint64_t v);
    void writeI64(int64_t v);
    void writeF64(double v);
    void writeStr(std::string_view s);
    void writeBytes(std::span<const uint8_t> b);
    void writeOptStr(const std::optional<std::string>& s);
    void writeOptBytes(const std::optional<std::vector<uint8_t>>& b);
    void writeOptU64(const std::optional<uint64_t>& v);
    void writeOptI32(const std::optional<int32_t>& v);
    void writeOptF64(const std::optional<double>& v);
    void writeStrList(const std::vector<std::string>& list);
    void writeOptStrList(const std::optional<std::vector<std::string>>& list);
    void writeKVList(const std::vector<KeyValue>& list);

    void writeControlState(const ControlState& cs);
    // Iterative pre-order encode; rejects duplicate NodeIDs or > kMaxWireTreeNodes.
    [[nodiscard]] bool writeSubtreeNode(const SubtreeNode& root);
    [[nodiscard]] bool writeSharedSubtreeNode(const std::shared_ptr<SharedSubtreeNode>& root);
    [[nodiscard]] bool writeRenderOp(const RenderOp& op);
    [[nodiscard]] bool writeRenderOpList(const std::vector<RenderOp>& ops);
    [[nodiscard]] bool writeRenderCommit(const RenderCommit& commit);

    void writeNavigationEvent(const NavigationEvent& ev);
    void writeNavigationFailure(const NavigationFailure& fail);
    void writeConnectionState(const ConnectionState& state);
    void writeDialogRequest(const DialogRequest& req);
    void writeDialogResponse(const DialogResponse& resp);
    void writeFontFacePayload(const FontFacePayload& ff);
    void writeInputEvent(const InputEvent& ev);
    void writeClientProfile(const ClientProfile& prof);
    void writeDialectCapabilities(const DialectCapabilities& caps);
    void writeUserPreferences(const UserPreferences& prefs);
    void writeCssEnv(const CSSEnv& env);
    void writeReachabilityState(const ReachabilityState& state);
    void writeElementDefinitionSpec(const ElementDefinitionSpec& spec);
    void writeDialectManifest(const DialectManifest& manifest);
    void writeDevToolsOptions(const DevToolsOptions& opts);
    void writeDevToolsInfo(const DevToolsInfo& info);
    [[nodiscard]] bool writeVssResolveRequest(const VssResolveRequest& req);

    [[nodiscard]] const std::vector<uint8_t>& bytes() const noexcept { return m_buf; }
    [[nodiscard]] std::span<const uint8_t> span() const noexcept { return m_buf; }
    [[nodiscard]] std::vector<uint8_t> takeBytes() noexcept { return std::move(m_buf); }
    void clear() noexcept { m_buf.clear(); }

private:
    std::vector<uint8_t> m_buf;
};

class WireDecoder {
public:
    explicit WireDecoder(std::span<const uint8_t> data, DecodeBudget budget = {}) noexcept
        : m_data(data), m_budget(budget) {}

    WireDecoder(const uint8_t* ptr, size_t len, DecodeBudget budget = {}) noexcept
        : m_data(ptr != nullptr ? std::span<const uint8_t>(ptr, len) : std::span<const uint8_t>{}),
          m_budget(budget) {}

    [[nodiscard]] size_t position() const noexcept { return m_pos; }
    [[nodiscard]] size_t remaining() const noexcept { return m_data.size() - m_pos; }
    [[nodiscard]] WireError lastError() const noexcept { return m_error; }
    [[nodiscard]] const DecodeBudget& budget() const noexcept { return m_budget; }

    [[nodiscard]] bool readU8(uint8_t& out);
    [[nodiscard]] bool readBool(bool& out);
    [[nodiscard]] bool readU16(uint16_t& out);
    [[nodiscard]] bool readU32(uint32_t& out);
    [[nodiscard]] bool readI32(int32_t& out);
    [[nodiscard]] bool readU64(uint64_t& out);
    [[nodiscard]] bool readI64(int64_t& out);
    [[nodiscard]] bool readF64(double& out);

    // Strictly UTF-8 validated string (`u32 len` + UTF-8 bytes).
    [[nodiscard]] bool readStr(std::string& out);
    // Raw binary bytes (`u32 len` + arbitrary bytes, NO UTF-8 validation — e.g. font_bytes).
    [[nodiscard]] bool readBytes(std::vector<uint8_t>& out);
    [[nodiscard]] bool readOptStr(std::optional<std::string>& out);
    [[nodiscard]] bool readOptBytes(std::optional<std::vector<uint8_t>>& out);
    [[nodiscard]] bool readOptU64(std::optional<uint64_t>& out);
    [[nodiscard]] bool readOptI32(std::optional<int32_t>& out);
    [[nodiscard]] bool readOptF64(std::optional<double>& out);
    [[nodiscard]] bool readStrList(std::vector<std::string>& out);
    [[nodiscard]] bool readOptStrList(std::optional<std::vector<std::string>>& out);
    [[nodiscard]] bool readKVList(std::vector<KeyValue>& out);

    [[nodiscard]] bool readControlState(ControlState& out);
    // Iterative pre-order decode sharing commit-wide DecodeBudget; enforces unique IDs by default.
    [[nodiscard]] bool readSubtreeNode(SubtreeNode& out, bool enforceUniqueIds = true);
    [[nodiscard]] bool readRenderOp(RenderOp& out);
    // Validates magic, commit-wide node/op budget, UTF-8, and exact consumption (pos == size).
    [[nodiscard]] bool readRenderCommit(RenderCommit& out);
    [[nodiscard]] bool readNavigationEvent(NavigationEvent& out);
    [[nodiscard]] bool readNavigationFailure(NavigationFailure& out);
    [[nodiscard]] bool readConnectionState(ConnectionState& out);
    [[nodiscard]] bool readDialogRequest(DialogRequest& out);
    [[nodiscard]] bool readDialogResponse(DialogResponse& out);
    [[nodiscard]] bool readConsoleMessage(ConsoleMessage& out);
    [[nodiscard]] bool readFontFacePayload(FontFacePayload& out);
    // Strictly accepts tags 0..6 ONLY; rejects tag >= 7 with WireError::InvalidTag.
    [[nodiscard]] bool readInputEvent(InputEvent& out);
    [[nodiscard]] bool readClientProfile(ClientProfile& out);
    [[nodiscard]] bool readUserPreferences(UserPreferences& out);
    [[nodiscard]] bool readCssEnv(CSSEnv& out);
    [[nodiscard]] bool readReachabilityState(ReachabilityState& out);
    [[nodiscard]] bool readElementDefinitionSpec(ElementDefinitionSpec& out);
    // Validates magic, UTF-8, prealloc bounds, and exact consumption (pos == size).
    [[nodiscard]] bool readDialectManifest(DialectManifest& out);
    [[nodiscard]] bool readDevToolsOptions(DevToolsOptions& out);
    [[nodiscard]] bool readDevToolsInfo(DevToolsInfo& out);

    [[nodiscard]] bool readVmlEnvelopeResult(VmlEnvelopeResult& out);
    [[nodiscard]] bool readVssParsedStylesheet(VssParsedStylesheet& out);
    [[nodiscard]] bool readVssInlineStyle(VssInlineStyle& out);
    [[nodiscard]] bool readVssResolveResult(VssResolveResult& out);
    [[nodiscard]] bool readHostQuerySummary(HostQuerySummary& out);
    [[nodiscard]] bool readTabHistory(TabHistory& out);
    [[nodiscard]] bool readRecordedInputs(std::vector<RecordedInput>& out);
    [[nodiscard]] bool readRecordedNavs(std::vector<RecordedNavigation>& out);
    [[nodiscard]] bool readRecordedDialogs(std::vector<RecordedDialog>& out);

    // Checks exact buffer consumption; sets WireError::TrailingBytes on unconsumed data.
    [[nodiscard]] bool expectEnd() noexcept;

private:
    [[nodiscard]] bool checkFrameBudget() noexcept;
    [[nodiscard]] bool checkListPrealloc(size_t count, size_t maxItems, size_t minItemBytes) noexcept;
    [[nodiscard]] bool readRawSlice(std::span<const uint8_t>& out);

    std::span<const uint8_t> m_data;
    size_t m_pos = 0;
    DecodeBudget m_budget;
    WireError m_error = WireError::Ok;
};

// High-level standalone exact-consumption decoders returning typed WireResult<T>.
[[nodiscard]] WireResult<RenderCommit> decodeRenderCommit(
    std::span<const uint8_t> bytes,
    DecodeBudget budget = {});

[[nodiscard]] WireResult<DialectManifest> decodeDialectManifest(
    std::span<const uint8_t> bytes,
    DecodeBudget budget = {});

[[nodiscard]] WireResult<InputEvent> decodeInputEvent(
    std::span<const uint8_t> bytes,
    DecodeBudget budget = {});

// Decodes a TCK InputEventBundle (`u32 count` + `count * (u32 frame_len + InputEvent)`).
[[nodiscard]] WireResult<std::vector<InputEvent>> decodeInputEventBundle(
    std::span<const uint8_t> bytes,
    DecodeBudget budget = {});

[[nodiscard]] WireResult<FontFacePayload> decodeFontFacePayload(
    std::span<const uint8_t> bytes,
    DecodeBudget budget = {});

[[nodiscard]] WireResult<CSSEnv> decodeCssEnv(
    std::span<const uint8_t> bytes,
    DecodeBudget budget = {});

[[nodiscard]] WireResult<SubtreeNode> decodeSubtreeNode(
    std::span<const uint8_t> bytes,
    DecodeBudget budget = {},
    bool enforceUniqueIds = true);

} // namespace fyre::bridge
