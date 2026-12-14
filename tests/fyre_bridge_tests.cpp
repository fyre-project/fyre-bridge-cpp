#include "fyre/bridge/bridge.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace fyre::bridge;

namespace {

int g_assertionsPassed = 0;
int g_assertionsFailed = 0;

void reportFailure(const char* expr, const char* file, int line, const std::string& detail = {}) {
    ++g_assertionsFailed;
    std::cerr << "[FAIL] " << file << ":" << line << ": " << expr;
    if (!detail.empty()) {
        std::cerr << " (" << detail << ")";
    }
    std::cerr << "\n";
}

#define EXPECT_TRUE(cond)                                              \
    do {                                                               \
        if (cond) {                                                    \
            ++g_assertionsPassed;                                      \
        } else {                                                       \
            reportFailure(#cond, __FILE__, __LINE__);                  \
        }                                                              \
    } while (false)

#define EXPECT_FALSE(cond) EXPECT_TRUE(!(cond))

#define EXPECT_EQ(actual, expected)                                    \
    do {                                                               \
        const auto _a = (actual);                                      \
        const auto _e = (expected);                                    \
        if (_a == _e) {                                                \
            ++g_assertionsPassed;                                      \
        } else {                                                       \
            reportFailure(#actual " == " #expected, __FILE__, __LINE__); \
        }                                                              \
    } while (false)

#define EXPECT_NEAR(actual, expected, eps)                             \
    do {                                                               \
        const double _a = (actual);                                    \
        const double _e = (expected);                                  \
        if (std::fabs(_a - _e) <= (eps)) {                             \
            ++g_assertionsPassed;                                      \
        } else {                                                       \
            reportFailure(#actual " ~= " #expected, __FILE__, __LINE__); \
        }                                                              \
    } while (false)

std::filesystem::path tckFixturesDir() {
#ifdef FYRE_TCK_FIXTURES_DIR
    return std::filesystem::path(FYRE_TCK_FIXTURES_DIR);
#else
    return {};
#endif
}

std::vector<uint8_t> readBinaryFile(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    EXPECT_TRUE(static_cast<bool>(ifs));
    if (!ifs) {
        return {};
    }
    const auto sz = ifs.tellg();
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> data(static_cast<size_t>(sz));
    if (sz > 0) {
        ifs.read(reinterpret_cast<char*>(data.data()), sz);
    }
    return data;
}

std::string bytesToHex(std::span<const uint8_t> bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2u);
    for (uint8_t b : bytes) {
        out.push_back(kHex[(b >> 4u) & 0xFu]);
        out.push_back(kHex[b & 0xFu]);
    }
    return out;
}

// ============================================================================
// Suite 1: Wire Codec + ALL 15 fyre-tck Golden Wire Fixtures
// ============================================================================

void runWireSuite() {
    const std::filesystem::path wireDir = tckFixturesDir() / "wire";
    EXPECT_TRUE(std::filesystem::exists(wireDir));

    // ---- 7 Valid Golden Wire Fixtures ----

    // 1. render_commit_basic.bin (498 bytes)
    {
        const auto bin = readBinaryFile(wireDir / "render_commit_basic.bin");
        EXPECT_EQ(bin.size(), size_t{498});
        // Check on-wire LE magic bytes 01 52 59 46
        EXPECT_EQ(bin[0], uint8_t{0x01});
        EXPECT_EQ(bin[1], uint8_t{0x52});
        EXPECT_EQ(bin[2], uint8_t{0x59});
        EXPECT_EQ(bin[3], uint8_t{0x46});

        const auto decoded = decodeRenderCommit(bin);
        EXPECT_TRUE(decoded.ok());
        if (decoded.ok()) {
            const auto& c = *decoded.value;
            EXPECT_EQ(c.tabId, TabId{1});
            EXPECT_EQ(c.sequence, uint64_t{1});
            EXPECT_EQ(c.timestampNs, uint64_t{1734192000000000000ULL});
            EXPECT_EQ(c.styleTable.size(), size_t{3});
            EXPECT_EQ(c.styleTable[0], std::string("padding(16)"));
            EXPECT_EQ(c.styleTable[2], std::string("cornerRadius(12)"));
            EXPECT_EQ(c.ops.size(), size_t{5});
            EXPECT_EQ(c.ops[0].tag, RenderOpTag::ResetDocument);
            EXPECT_EQ(c.ops[0].subtree.id, NodeId{1});
            EXPECT_EQ(c.ops[0].subtree.tagName, std::string("VStack"));
            EXPECT_EQ(c.ops[0].subtree.children.size(), size_t{3});
            EXPECT_EQ(c.ops[1].tag, RenderOpTag::SetAttribute);
            EXPECT_EQ(c.ops[1].name, std::string("data-theme"));
            EXPECT_EQ(c.ops[1].value, std::string("dark"));
            EXPECT_EQ(c.ops[2].tag, RenderOpTag::SetControlState);
            EXPECT_EQ(c.ops[2].nodeId, NodeId{4});
            EXPECT_EQ(c.ops[2].controlState.tag, ControlStateSchema::Text);
            EXPECT_EQ(c.ops[2].controlState.textValue, std::string("Fyre \xF0\x9F\x9A\x80"));
            EXPECT_EQ(c.ops[2].controlState.selectionStart.value_or(-1), int32_t{7});
            EXPECT_EQ(c.ops[2].controlState.selectionEnd.value_or(-1), int32_t{7});
            EXPECT_EQ(c.ops[2].acknowledgedEditRevision, uint64_t{42});
            EXPECT_EQ(c.ops[3].tag, RenderOpTag::SetControlState);
            EXPECT_EQ(c.ops[3].acknowledgedEditRevision, uint64_t{0});
            EXPECT_TRUE(c.ops[3].controlState.checkedValue);
            EXPECT_EQ(c.ops[4].tag, RenderOpTag::SetInternedStyles);
            EXPECT_EQ(c.ops[4].styleIndices.size(), size_t{2});

            // Byte-for-byte deterministic re-encode check
            WireEncoder enc;
            EXPECT_TRUE(enc.writeRenderCommit(c));
            EXPECT_EQ(enc.bytes(), bin);
        }
    }

    // 2. render_commit_u64_max.bin (127 bytes)
    {
        const auto bin = readBinaryFile(wireDir / "render_commit_u64_max.bin");
        EXPECT_EQ(bin.size(), size_t{127});
        const auto decoded = decodeRenderCommit(bin);
        EXPECT_TRUE(decoded.ok());
        if (decoded.ok()) {
            const uint64_t umax = std::numeric_limits<uint64_t>::max();
            const auto& c = *decoded.value;
            EXPECT_EQ(c.tabId, umax);
            EXPECT_EQ(c.sequence, umax);
            EXPECT_EQ(c.timestampNs, umax);
            EXPECT_EQ(c.ops.size(), size_t{2});
            EXPECT_EQ(c.ops[0].subtree.id, umax);
            EXPECT_EQ(c.ops[1].nodeId, umax);
            EXPECT_EQ(c.ops[1].acknowledgedEditRevision, umax);
            EXPECT_EQ(c.ops[1].controlState.tag, ControlStateSchema::Numeric);
            EXPECT_NEAR(c.ops[1].controlState.numericValue, 99.5, 1e-12);
            EXPECT_NEAR(c.ops[1].controlState.numericMin.value_or(-1.0), 0.0, 1e-12);
            EXPECT_NEAR(c.ops[1].controlState.numericMax.value_or(-1.0), 100.0, 1e-12);
            EXPECT_NEAR(c.ops[1].controlState.numericStep.value_or(-1.0), 0.5, 1e-12);

            WireEncoder enc;
            EXPECT_TRUE(enc.writeRenderCommit(c));
            EXPECT_EQ(enc.bytes(), bin);
        }
    }

    // 3. input_events_all_7_tags.bin (190 bytes)
    {
        const auto bin = readBinaryFile(wireDir / "input_events_all_7_tags.bin");
        EXPECT_EQ(bin.size(), size_t{190});
        const auto decoded = decodeInputEventBundle(bin);
        EXPECT_TRUE(decoded.ok());
        if (decoded.ok()) {
            const auto& evs = *decoded.value;
            EXPECT_EQ(evs.size(), size_t{7});
            EXPECT_EQ(evs[0].tag, InputEventTag::Activate);
            EXPECT_EQ(evs[0].nodeId, NodeId{42});
            EXPECT_EQ(evs[1].tag, InputEventTag::EditControl);
            EXPECT_EQ(evs[1].nodeId, NodeId{4});
            EXPECT_EQ(evs[1].controlState.textValue, std::string("hello"));
            EXPECT_EQ(evs[1].editRevision, uint64_t{7});
            EXPECT_EQ(evs[2].tag, InputEventTag::Key);
            EXPECT_EQ(evs[2].optionalNodeId.value_or(0), NodeId{4});
            EXPECT_EQ(evs[2].key, std::string("Enter"));
            EXPECT_EQ(evs[2].code, std::string("Enter"));
            EXPECT_TRUE(evs[2].flag);
            EXPECT_EQ(evs[2].modifiers, uint32_t{9});
            EXPECT_EQ(evs[3].tag, InputEventTag::Ime);
            EXPECT_EQ(evs[3].nodeId, NodeId{4});
            EXPECT_EQ(evs[3].imePhase, ImePhase::Update);
            EXPECT_EQ(evs[3].name, std::string("\xE3\x81\xAB\xE3\x81\xBB\xE3\x82\x93"));
            EXPECT_EQ(evs[4].tag, InputEventTag::Focus);
            EXPECT_FALSE(evs[4].optionalNodeId.has_value());
            EXPECT_EQ(evs[5].tag, InputEventTag::Hover);
            EXPECT_EQ(evs[5].nodeId, NodeId{42});
            EXPECT_TRUE(evs[5].flag);
            EXPECT_EQ(evs[6].tag, InputEventTag::CustomEvent);
            EXPECT_EQ(evs[6].nodeId, NodeId{99});
            EXPECT_EQ(evs[6].name, std::string("dismiss"));
            EXPECT_EQ(evs[6].detailJson.value_or(""), std::string("{\"reason\":\"escape\"}"));

            // Re-encode entire bundle byte-for-byte
            WireEncoder bundleEnc;
            bundleEnc.writeU32(static_cast<uint32_t>(evs.size()));
            for (const auto& ev : evs) {
                WireEncoder itemEnc;
                itemEnc.writeInputEvent(ev);
                bundleEnc.writeBytes(itemEnc.span());
            }
            EXPECT_EQ(bundleEnc.bytes(), bin);
        }
    }

    // 4. font_face_binary.bin (103 bytes, non-UTF-8 raw binary font_bytes!)
    {
        const auto bin = readBinaryFile(wireDir / "font_face_binary.bin");
        EXPECT_EQ(bin.size(), size_t{103});
        const auto decoded = decodeFontFacePayload(bin);
        EXPECT_TRUE(decoded.ok());
        if (decoded.ok()) {
            const auto& ff = *decoded.value;
            EXPECT_EQ(ff.nodeId, NodeId{77});
            EXPECT_EQ(ff.family, std::string("FyreSans"));
            EXPECT_EQ(ff.weight, uint16_t{600});
            EXPECT_EQ(ff.style, FontStyle::Normal);
            EXPECT_EQ(ff.display, FontDisplay::Swap);
            EXPECT_EQ(ff.srcUrl.value_or(""), std::string("https://cdn.fyre.dev/fonts/fyre-sans-semibold.ttf"));
            EXPECT_TRUE(ff.fontBytes.has_value());
            EXPECT_EQ(ff.fontBytes->size(), size_t{20});
            EXPECT_FALSE(isValidUtf8(*ff.fontBytes));
            EXPECT_EQ(bytesToHex(*ff.fontBytes), std::string("00010000fffe80c0000c008000030040deadbeef"));

            WireEncoder enc;
            enc.writeFontFacePayload(ff);
            EXPECT_EQ(enc.bytes(), bin);
        }
    }

    // 5. css_env_physical.bin (40 bytes)
    {
        const auto bin = readBinaryFile(wireDir / "css_env_physical.bin");
        EXPECT_EQ(bin.size(), size_t{40});
        const auto decoded = decodeCssEnv(bin);
        EXPECT_TRUE(decoded.ok());
        if (decoded.ok()) {
            const auto& env = *decoded.value;
            EXPECT_NEAR(env.safeAreaTop, 59.0, 1e-12);
            EXPECT_NEAR(env.safeAreaRight, 0.0, 1e-12);
            EXPECT_NEAR(env.safeAreaBottom, 34.0, 1e-12);
            EXPECT_NEAR(env.safeAreaLeft, 12.5, 1e-12);
            EXPECT_NEAR(env.keyboardHeight, 336.25, 1e-12);

            WireEncoder enc;
            enc.writeCssEnv(env);
            EXPECT_EQ(enc.bytes(), bin);
        }
    }

    // 6. deep_tree_2000.bin (74,082 bytes; 2,000-deep iterative decode + copy + encode + destroy)
    {
        const auto bin = readBinaryFile(wireDir / "deep_tree_2000.bin");
        EXPECT_EQ(bin.size(), size_t{74082});
        const auto decoded = decodeRenderCommit(bin);
        EXPECT_TRUE(decoded.ok());
        if (decoded.ok()) {
            const auto& root = decoded.value->ops[0].subtree;
            EXPECT_EQ(root.id, NodeId{1});
            EXPECT_EQ(root.tagName, std::string("VStack"));
            EXPECT_EQ(root.maxDepth(), size_t{2000});
            EXPECT_EQ(root.nodeCount(), size_t{2001});
            const SubtreeNode* leaf = root.findById(2001);
            EXPECT_TRUE(leaf != nullptr);
            if (leaf != nullptr) {
                EXPECT_EQ(leaf->kind, NodeKind::Text);
                EXPECT_EQ(leaf->textValue, std::string("deep-leaf-2000"));
            }

            // Iterative clone & iterative re-encode & iterative destructor
            SubtreeNode cloned = root.cloneIterative();
            EXPECT_EQ(cloned.maxDepth(), size_t{2000});
            WireEncoder enc;
            EXPECT_TRUE(enc.writeRenderCommit(*decoded.value));
            EXPECT_EQ(enc.bytes(), bin);
        }
    }

    // 7. dialect_manifest_basic.bin (581 bytes)
    {
        const auto bin = readBinaryFile(wireDir / "dialect_manifest_basic.bin");
        EXPECT_EQ(bin.size(), size_t{581});
        const auto decoded = decodeDialectManifest(bin);
        EXPECT_TRUE(decoded.ok());
        if (decoded.ok()) {
            const auto& m = *decoded.value;
            EXPECT_EQ(m.dialect, std::string("swiftui"));
            EXPECT_EQ(m.contentType, std::string("text/swiftui+vml"));
            EXPECT_EQ(m.vssMediaType, std::string("text/swiftui+vss"));
            EXPECT_EQ(m.elements.size(), size_t{4});
            EXPECT_EQ(m.elements[1].tagName, std::string("Link"));
            EXPECT_EQ(m.elements[2].tagName, std::string("Title"));
            EXPECT_TRUE(m.elements[3].formAssociated);
            EXPECT_EQ(m.elements[3].controlStateSchema, ControlStateSchema::Text);
            EXPECT_EQ(m.capabilityIds.size(), size_t{4});

            WireEncoder enc;
            enc.writeDialectManifest(m);
            EXPECT_EQ(enc.bytes(), bin);
        }
    }

    // ---- 8 Invalid Golden Wire Fixtures ----

    // 8. invalid_magic.bin
    {
        const auto bin = readBinaryFile(wireDir / "invalid_magic.bin");
        const auto res = decodeRenderCommit(bin);
        EXPECT_FALSE(res.ok());
        EXPECT_EQ(res.error, WireError::InvalidMagic);
    }

    // 9. invalid_input_tag_7_attribute_mutation.bin
    {
        const auto bin = readBinaryFile(wireDir / "invalid_input_tag_7_attribute_mutation.bin");
        const auto res = decodeInputEvent(bin);
        EXPECT_FALSE(res.ok());
        EXPECT_EQ(res.error, WireError::InvalidTag);

        // Also reject tag 8 and tag 255
        const uint8_t tag8[] = {8};
        EXPECT_EQ(decodeInputEvent(tag8).error, WireError::InvalidTag);
        const uint8_t tag255[] = {255};
        EXPECT_EQ(decodeInputEvent(tag255).error, WireError::InvalidTag);
    }

    // 10. invalid_utf8_in_string.bin
    {
        const auto bin = readBinaryFile(wireDir / "invalid_utf8_in_string.bin");
        const auto res = decodeRenderCommit(bin);
        EXPECT_FALSE(res.ok());
        EXPECT_EQ(res.error, WireError::InvalidUtf8);
    }

    // 11. oom_prealloc_bomb_str_list.bin
    {
        const auto bin = readBinaryFile(wireDir / "oom_prealloc_bomb_str_list.bin");
        const auto res = decodeRenderCommit(bin);
        EXPECT_FALSE(res.ok());
        EXPECT_TRUE(res.error == WireError::LimitExceeded || res.error == WireError::UnexpectedEof);
    }

    // 12. oom_prealloc_bomb_ops.bin
    {
        const auto bin = readBinaryFile(wireDir / "oom_prealloc_bomb_ops.bin");
        const auto res = decodeRenderCommit(bin);
        EXPECT_FALSE(res.ok());
        EXPECT_TRUE(res.error == WireError::LimitExceeded || res.error == WireError::UnexpectedEof);
    }

    // 13. oom_prealloc_bomb_children.bin
    {
        const auto bin = readBinaryFile(wireDir / "oom_prealloc_bomb_children.bin");
        const auto res = decodeRenderCommit(bin);
        EXPECT_FALSE(res.ok());
        EXPECT_TRUE(res.error == WireError::LimitExceeded || res.error == WireError::UnexpectedEof);
    }

    // 14. trailing_bytes.bin
    {
        const auto bin = readBinaryFile(wireDir / "trailing_bytes.bin");
        const auto res = decodeRenderCommit(bin);
        EXPECT_FALSE(res.ok());
        EXPECT_EQ(res.error, WireError::TrailingBytes);
    }

    // 15. truncated_frame.bin
    {
        const auto bin = readBinaryFile(wireDir / "truncated_frame.bin");
        const auto res = decodeRenderCommit(bin);
        EXPECT_FALSE(res.ok());
        EXPECT_EQ(res.error, WireError::UnexpectedEof);
    }

    // ---- Additional Codec Security Checks ----

    // Strict UTF-8 edge cases (overlong, surrogate, > U+10FFFF)
    EXPECT_TRUE(isValidUtf8("Hello \xF0\x9F\x9A\x80"));
    EXPECT_FALSE(isValidUtf8(std::string_view("\xC0\x80", 2)));
    EXPECT_FALSE(isValidUtf8(std::string_view("\xED\xA0\x80", 3)));
    EXPECT_FALSE(isValidUtf8(std::string_view("\xF4\x90\x80\x80", 4)));

    // Commit-wide aggregate DecodeBudget across multiple ops
    {
        SubtreeNode a;
        a.id = 1;
        a.tagName = "VStack";
        SubtreeNode b;
        b.id = 2;
        b.tagName = "Text";
        SubtreeNode c;
        c.id = 3;
        c.tagName = "Text";
        a.children.push_back(std::move(b));
        a.children.push_back(std::move(c));

        SubtreeNode d;
        d.id = 4;
        d.tagName = "Button";
        SubtreeNode e;
        e.id = 5;
        e.tagName = "Text";
        d.children.push_back(std::move(e));

        RenderCommit commit;
        commit.tabId = 1;
        commit.sequence = 1;
        commit.ops.push_back(RenderOp::resetDocument(std::move(a)));
        commit.ops.push_back(RenderOp::insertSubtree(1, std::nullopt, std::move(d)));

        WireEncoder enc;
        EXPECT_TRUE(enc.writeRenderCommit(commit));

        // 5 nodes total -> succeeds with maxNodes = 5, fails with maxNodes = 4
        DecodeBudget tightOk;
        tightOk.maxNodes = 5;
        EXPECT_TRUE(decodeRenderCommit(enc.span(), tightOk).ok());

        DecodeBudget tightFail;
        tightFail.maxNodes = 4;
        const auto exceeded = decodeRenderCommit(enc.span(), tightFail);
        EXPECT_FALSE(exceeded.ok());
        EXPECT_EQ(exceeded.error, WireError::LimitExceeded);
    }

    // Duplicate IDs & shared-pointer DAG rejected on wire encode & decode
    {
        SubtreeNode dup;
        dup.id = 10;
        dup.tagName = "VStack";
        SubtreeNode dupChild;
        dupChild.id = 10;
        dupChild.tagName = "Text";
        dup.children.push_back(std::move(dupChild));

        WireEncoder enc;
        EXPECT_FALSE(enc.writeSubtreeNode(dup));

        auto sharedLeaf = std::make_shared<SharedSubtreeNode>();
        sharedLeaf->id = 3;
        sharedLeaf->tagName = "Text";
        auto dagRoot = std::make_shared<SharedSubtreeNode>();
        dagRoot->id = 1;
        dagRoot->tagName = "VStack";
        dagRoot->children = {sharedLeaf, sharedLeaf};
        EXPECT_FALSE(validateSharedSubtreeDag(dagRoot));
        EXPECT_FALSE(materializeSharedSubtree(dagRoot).has_value());
        WireEncoder dagEnc;
        EXPECT_FALSE(dagEnc.writeSharedSubtreeNode(dagRoot));

        // Hand-craft wire buffer with duplicate ID 10 -> decoder rejects with DuplicateNodeId
        WireEncoder rawDup;
        auto writeNodeHeader = [&](NodeId id, uint32_t childCount) {
            rawDup.writeU64(id);
            rawDup.writeU8(1); // Element
            rawDup.writeStr("VStack");
            rawDup.writeStr("");
            rawDup.writeU32(0); // kv
            rawDup.writeU8(0);  // control_state = none
            rawDup.writeU32(0); // interaction_states
            rawDup.writeU8(0);  // opt_str_list = none
            rawDup.writeU32(childCount);
        };
        writeNodeHeader(10, 1);
        writeNodeHeader(10, 0);
        const auto decDup = decodeSubtreeNode(rawDup.span());
        EXPECT_FALSE(decDup.ok());
        EXPECT_EQ(decDup.error, WireError::DuplicateNodeId);
    }
}

// ============================================================================
// Suite 2: Real crane-mock v0.3.0 C ABI, noexcept FFI Safety, Event Queue & Concurrency
// ============================================================================

class RecordingDelegate final : public FyreEngineHostDelegate {
public:
    std::atomic<int> commits{0};
    std::atomic<int> navs{0};
    std::atomic<int> dialogs{0};
    std::atomic<int> consoles{0};
    std::atomic<int> failures{0};
    std::atomic<int> connStates{0};
    std::atomic<int> fontFaces{0};
    bool shouldThrow = false;
    std::optional<FontFacePayload> lastFontFace;
    std::mutex mutex;

    void onRenderCommit(const RenderCommit&) override {
        ++commits;
        if (shouldThrow) {
            throw std::runtime_error("intentional delegate throw in onRenderCommit");
        }
    }

    void onNavigationEvent(const NavigationEvent&) override {
        ++navs;
        if (shouldThrow) {
            throw std::runtime_error("intentional delegate throw in onNavigationEvent");
        }
    }

    void onDialogRequest(const DialogRequest&) override {
        ++dialogs;
        if (shouldThrow) {
            throw std::runtime_error("intentional delegate throw in onDialogRequest");
        }
    }

    void onConsoleMessage(const ConsoleMessage&) override {
        ++consoles;
        if (shouldThrow) {
            throw std::runtime_error("intentional delegate throw in onConsoleMessage");
        }
    }

    void onNavigationFailure(const NavigationFailure&) override {
        ++failures;
        if (shouldThrow) {
            throw std::runtime_error("intentional delegate throw in onNavigationFailure");
        }
    }

    void onConnectionStateChanged(TabId, const ConnectionState&) override {
        ++connStates;
        if (shouldThrow) {
            throw std::runtime_error("intentional delegate throw in onConnectionStateChanged");
        }
    }

    void onFontFace(TabId, const FontFacePayload& ff) override {
        ++fontFaces;
        {
            std::lock_guard lock(mutex);
            lastFontFace = ff;
        }
        if (shouldThrow) {
            throw std::runtime_error("intentional delegate throw in onFontFace");
        }
    }
};

void runCAbiSuite() {
    // 1. Version & stateless VML/VSS/Accept/WireToJson helpers
    EXPECT_EQ(craneMockVersion(), std::string("0.3.0"));

    NodeId nextId = 1;
    const auto parsed = parseVmlRaw("<VStack spacing=\"8\"><Text>Hello</Text></VStack>", nextId);
    EXPECT_TRUE(parsed.has_value());
    EXPECT_TRUE(nextId > 1);
    if (parsed.has_value()) {
        const auto xml = serializeVml(*parsed);
        EXPECT_TRUE(xml.has_value());
        EXPECT_EQ(*xml, std::string("<VStack spacing=\"8\"><Text>Hello</Text></VStack>"));

        WireEncoder enc;
        EXPECT_TRUE(enc.writeSubtreeNode(*parsed));
        const auto json = wireToJson(WireJsonKind::SubtreeNode, enc.span());
        EXPECT_TRUE(json.has_value());
        EXPECT_TRUE(json->find("\"id\":1") != std::string::npos);

        EXPECT_EQ(parsed->kind, NodeKind::Document);
        EXPECT_EQ(parsed->children.size(), size_t{1});
        EXPECT_EQ(parsed->children[0].tagName, std::string("VStack"));
        WireEncoder childEnc;
        EXPECT_TRUE(childEnc.writeSubtreeNode(parsed->children[0]));
        const auto childJson = wireToJson(WireJsonKind::SubtreeNode, childEnc.span());
        EXPECT_TRUE(childJson.has_value());
        EXPECT_TRUE(childJson->find("\"VStack\"") != std::string::npos);
    }

    // Malformed VML error location reporting
    NodeId errNextId = 10;
    VmlParseError parseErr;
    EXPECT_FALSE(parseVmlRaw("<VStack>\n<Text>broken</VStack>", errNextId, &parseErr).has_value());
    EXPECT_EQ(errNextId, NodeId{10});
    EXPECT_EQ(parseErr.status, Status::ParseFailed);
    EXPECT_TRUE(parseErr.line >= 2u);

    // VSS strip comments, URL resolve, parse stylesheet, inline style, resolve with throwing probe
    const auto cleaned = stripVssComments("/* comment */ Text { font(.body); }");
    EXPECT_TRUE(cleaned.has_value());
    EXPECT_TRUE(cleaned->find("Text { font(.body); }") != std::string::npos);
    EXPECT_FALSE(resolveVssUrl("javascript:alert(1)", "https://fyre.local/").has_value());
    EXPECT_TRUE(resolveVssUrl("data:font/ttf;base64,AAAA", "https://fyre.local/", true).has_value());

    const auto sheet = parseVssStylesheet("Text { padding(8); }", "https://fyre.local/app.vss");
    EXPECT_TRUE(sheet.has_value());
    EXPECT_EQ(sheet->totalRules, uint32_t{1});

    const auto inlineStyle = parseVssInlineStyle("--accent: #ff0000; reset; padding(12);");
    EXPECT_TRUE(inlineStyle.has_value());
    EXPECT_EQ(inlineStyle->customProperties.size(), size_t{1});
    EXPECT_EQ(inlineStyle->statements.size(), size_t{2});
    EXPECT_TRUE(inlineStyle->statements[0].isReset);

    // Stateless resolveVss with noexcept-guarded throwing probe must NOT terminate!
    {
        VssResolveRequest req;
        req.root.id = 1;
        req.root.kind = NodeKind::Element;
        req.root.tagName = "Button";
        req.inlineBlocks.push_back(VmlInlineStyleBlock{
            std::nullopt,
            "@supports (glassEffect(.regular)) { Button { glassEffect(.regular); } }",
        });
        req.capabilities.dialect = "qt";
        req.capabilities.supportedElements = {"Button"};
        req.capabilities.supportedModifiers = {"glassEffect"};
        req.capabilities.hasSignatureProbe = true;

        const auto okRes = resolveVss(req, [](std::string_view stmt) {
            return stmt.find("glassEffect") != std::string_view::npos;
        });
        EXPECT_TRUE(okRes.has_value());
        EXPECT_EQ(okRes->styleTable.size(), size_t{1});

        // Probe throwing C++ exception must be caught across FFI and evaluate to false!
        const auto throwRes = resolveVss(req, [](std::string_view) -> bool {
            throw std::runtime_error("probe boom");
        });
        EXPECT_TRUE(throwRes.has_value());
        EXPECT_EQ(throwRes->styleTable.size(), size_t{0});
    }

    // RFC 9110 Accept header round-trip
    {
        const auto acc = parseAcceptHeader(
            "text/html; q=0.5, text/qt+vml; target=linux; color-scheme=dark; tz=\"America/New_York\"; q=0.9",
            "qt");
        EXPECT_TRUE(acc.has_value());
        EXPECT_NEAR(acc->quality, 0.9, 1e-9);
        EXPECT_EQ(acc->profile.dialect, std::string("qt"));
        EXPECT_EQ(acc->profile.param("tz").value_or(""), std::string("America/New_York"));
        const auto formatted = formatAcceptHeader(acc->profile);
        EXPECT_TRUE(formatted.has_value());
        EXPECT_TRUE(formatted->find("text/qt+vml") != std::string::npos);
    }

    // 2. GeometrySnapshot
    {
        GeometrySnapshot geom;
        geom.updateViewport({1280.0, 800.0, 2.0, 120.0});
        EXPECT_NEAR(geom.viewport().width, 1280.0, 1e-9);
        geom.updateNode(
            42,
            Rect{10.0, 20.0, 100.0, 40.0},
            true,
            5,
            ScrollMetrics{0.0, 12.0, 100.0, 400.0, 100.0, 40.0},
            "Tap Me");
        EXPECT_EQ(geom.trackedCount(), size_t{1});
        EXPECT_TRUE(geom.isRendered(42));
        EXPECT_EQ(geom.hitTest(50.0, 30.0).value_or(0), NodeId{42});
        EXPECT_EQ(geom.renderedText(42).value_or(""), std::string("Tap Me"));
        EXPECT_NEAR(geom.scrollMetrics(42)->offsetY, 12.0, 1e-9);
        geom.removeNode(42);
        EXPECT_EQ(geom.trackedCount(), size_t{0});
    }

    // 3. LocalVmlMockHost end-to-end + DialectManifest + Capabilities + NativeFunction + DevTools
    {
        LocalVmlMockHost host("qt");
        RecordingDelegate delegate;
        host.setDelegate(&delegate);
        EXPECT_EQ(host.start(), Status::Ok);

        // Lowercase reserved envelope tag "link" MUST fail with InvalidArgument
        DialectManifest badManifest;
        badManifest.dialect = "qt";
        badManifest.contentType = "text/qt+vml";
        badManifest.vssMediaType = "text/qt+vss";
        badManifest.elements.push_back(ElementDefinitionSpec{"link", {}, false, ControlStateSchema::None, "", {}, false, {}, {}, {}});
        EXPECT_EQ(host.registerDialectManifest(badManifest), Status::InvalidArgument);

        // PascalCase "Link" MUST succeed
        DialectManifest goodManifest;
        goodManifest.dialect = "qt";
        goodManifest.contentType = "text/qt+vml";
        goodManifest.vssMediaType = "text/qt+vss";
        goodManifest.elements.push_back(ElementDefinitionSpec{"Link", {"href"}, false, ControlStateSchema::None, "link", {}, false, {}, {}, {"activate"}});
        goodManifest.modifiers = {"padding"};
        goodManifest.capabilityIds = {"fyre.clipboard"};
        EXPECT_EQ(host.registerDialectManifest(goodManifest), Status::Ok);

        const auto queriedManifest = host.queryDialectManifest();
        EXPECT_TRUE(queriedManifest.has_value());
        EXPECT_EQ(queriedManifest->elements.size(), size_t{1});
        EXPECT_EQ(queriedManifest->elements[0].tagName, std::string("Link"));

        // Capability invoke fails BEFORE hook is installed
        std::string capOut;
        host.registerCapabilityId("fyre.clipboard");
        EXPECT_EQ(host.invokeCapability("fyre.clipboard", "readText", "{}", capOut), Status::InvalidArgument);

        // Install capability hook -> succeeds
        host.setCapabilityHook([](std::string_view cid, std::string_view m, std::string_view) {
            return std::string("{\"id\":\"") + std::string(cid) + "\",\"m\":\"" + std::string(m) + "\"}";
        });
        EXPECT_EQ(host.invokeCapability("fyre.clipboard", "readText", "{}", capOut), Status::Ok);
        EXPECT_TRUE(capOut.find("fyre.clipboard") != std::string::npos);

        // Native function hook
        EXPECT_EQ(host.registerRoute("/home", "<VStack><Text>Home</Text></VStack>"), Status::Ok);
        TabId tabId = kInvalidTabId;
        EXPECT_EQ(host.createTab("https://fyre.local/home", tabId), Status::Ok);
        EXPECT_TRUE(tabId != kInvalidTabId);
        EXPECT_TRUE(delegate.commits.load() >= 1);
        EXPECT_TRUE(delegate.navs.load() >= 1);

        std::string nfOut;
        EXPECT_EQ(host.invokeNativeFunction(tabId, 1, "scrollTop", "{}", nfOut), Status::InvalidArgument);
        host.setNativeFunctionHook([](TabId, NodeId, std::string_view fn, std::string_view) {
            return std::string("{\"fn\":\"") + std::string(fn) + "\"}";
        });
        EXPECT_EQ(host.invokeNativeFunction(tabId, 1, "scrollTop", "{}", nfOut), Status::Ok);
        EXPECT_EQ(nfOut, std::string("{\"fn\":\"scrollTop\"}"));

        // Emit FontFacePayload with raw non-UTF-8 binary fontBytes
        FontFacePayload ff;
        ff.nodeId = 99;
        ff.family = "BinaryFont";
        ff.weight = 700;
        ff.style = FontStyle::Italic;
        ff.display = FontDisplay::Swap;
        ff.fontBytes = std::vector<uint8_t>{0x00, 0x01, 0xFF, 0xFE, 0x80, 0xC3, 0x28};
        host.emitFontFace(ff);
        EXPECT_EQ(delegate.fontFaces.load(), 1);
        EXPECT_TRUE(delegate.lastFontFace.has_value());
        EXPECT_EQ(delegate.lastFontFace->nodeId, NodeId{99});
        EXPECT_EQ(delegate.lastFontFace->fontBytes, ff.fontBytes);

        // Physical CSSEnv + preferences + reachability + memory + DevTools
        host.setCssEnv(tabId, CSSEnv{47.0, 12.0, 34.0, 16.0, 291.5});
        host.setPreferences(UserPreferences{ColorScheme::Dark, true, false});
        host.setNetworkReachability(ReachabilityState{true, false, false, "wifi"});
        host.notifyMemoryPressure(1);
        host.flushStorage();

        DevToolsInfo dtInfo;
        EXPECT_EQ(host.startDevTools(DevToolsOptions{true, "127.0.0.1", 9222, true, 9223}, dtInfo), Status::Ok);
        EXPECT_TRUE(dtInfo.active);
        EXPECT_EQ(dtInfo.port, uint16_t{9222});
        EXPECT_TRUE(host.queryDevToolsInfo()->active);
        host.stopDevTools();
        EXPECT_FALSE(host.queryDevToolsInfo()->active);

        // Verify ALL throwing callbacks are safely swallowed across FFI (no std::terminate!)
        delegate.shouldThrow = true;
        host.emitConsole(ConsoleLevel::Warning, "test-throw");
        host.emitFontFace(ff);

        host.setCapabilityHook([](std::string_view, std::string_view, std::string_view) -> std::string {
            throw std::runtime_error("cap boom");
        });
        EXPECT_EQ(host.invokeCapability("fyre.clipboard", "readText", "{}", capOut), Status::Ok);
        EXPECT_TRUE(capOut.empty());

        host.setNativeFunctionHook([](TabId, NodeId, std::string_view, std::string_view) -> std::string {
            throw std::runtime_error("nf boom");
        });
        EXPECT_EQ(host.invokeNativeFunction(tabId, 1, "boom", "{}", nfOut), Status::Ok);
        EXPECT_TRUE(nfOut.empty());

        host.setInputHook([](TabId, const InputEvent&) { throw std::runtime_error("input boom"); });
        host.dispatchInput(tabId, InputEvent::activate(1));

        host.setDialogHook([](uint64_t, const DialogResponse&) { throw std::runtime_error("dialog boom"); });
        host.respondDialog(1, DialogResponse{true, std::nullopt});

        host.setProfileHook([](const ClientProfile&) { throw std::runtime_error("profile boom"); });
        ClientProfile prof;
        prof.dialect = "qt";
        prof.mediaType = "text/qt+vml";
        host.setClientProfile(prof);

        EXPECT_EQ(host.registerDynamicRoute(
            "/boom",
            [](std::string_view, std::string_view, const ClientProfile&) -> std::string {
                throw std::runtime_error("dyn route boom");
            }), Status::Ok);
        host.navigate(tabId, "https://fyre.local/boom");

        const auto summary = host.querySummary();
        EXPECT_TRUE(summary.has_value());
        EXPECT_TRUE(summary->isStarted);
        EXPECT_EQ(summary->flushStorageCount, uint64_t{1});

        host.shutdown();
        EXPECT_TRUE(host.querySummary()->isShutdown);
    }

    // 4. Thread-safe HostEventQueue decoupling (producer -> UI consumer drainTo)
    {
        ProgrammaticMockHost host("dear-imgui");
        auto queue = std::make_shared<HostEventQueue>();
        host.setEventQueue(queue);
        EXPECT_EQ(host.start(), Status::Ok);

        TabId tabId = kInvalidTabId;
        EXPECT_EQ(host.createTab("", tabId), Status::Ok);

        std::thread producer([&]() {
            for (int i = 0; i < 100; ++i) {
                host.emitConsole(ConsoleLevel::Info, "msg-" + std::to_string(i));
            }
        });
        producer.join();

        RecordingDelegate uiDelegate;
        const size_t drained = queue->drainTo(uiDelegate);
        EXPECT_EQ(drained, size_t{100});
        EXPECT_EQ(uiDelegate.consoles.load(), 100);
        EXPECT_TRUE(queue->empty());
        host.shutdown();
    }

    // 5. Concurrent shutdown / quiescence stress test
    for (int iter = 0; iter < 15; ++iter) {
        auto host = std::make_shared<LocalVmlMockHost>("lvgl");
        auto queue = std::make_shared<HostEventQueue>();
        host->setEventQueue(queue);
        EXPECT_EQ(host->start(), Status::Ok);
        EXPECT_EQ(host->registerRoute("/a", "<VStack><Text>A</Text></VStack>"), Status::Ok);
        EXPECT_EQ(host->registerRoute("/b", "<VStack><Text>B</Text></VStack>"), Status::Ok);

        TabId tid = kInvalidTabId;
        EXPECT_EQ(host->createTab("https://fyre.local/a", tid), Status::Ok);

        std::atomic<bool> stop{false};
        std::vector<std::thread> workers;
        for (int w = 0; w < 4; ++w) {
            workers.emplace_back([&, w]() {
                while (!stop.load(std::memory_order_relaxed)) {
                    if (w % 2 == 0) {
                        host->navigate(tid, "/b");
                        host->emitConsole(ConsoleLevel::Debug, "ping");
                    } else {
                        host->dispatchInput(tid, InputEvent::activate(1));
                        (void)host->querySummary();
                    }
                }
            });
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        host->shutdown();
        stop.store(true, std::memory_order_relaxed);
        for (auto& t : workers) {
            t.join();
        }
        EXPECT_TRUE(host->querySummary()->isShutdown);
        host.reset(); // Destroy cleanly after quiescence
    }
}

// ============================================================================
// Suite 3: NodeStore Sequencing, Wraparound, Atomic Rollback & 2,000-Deep Tree
// ============================================================================

SubtreeNode makeSimpleNode(NodeId id, std::string tag, std::vector<KeyValue> attrs = {}) {
    SubtreeNode n;
    n.id = id;
    n.kind = NodeKind::Element;
    n.tagName = std::move(tag);
    n.attributes = std::move(attrs);
    return n;
}

void runStoreSuite() {
    // 1. seq_zero_rejected
    {
        NodeStore store;
        RenderCommit c;
        c.tabId = 1;
        c.sequence = 0;
        c.ops.push_back(RenderOp::resetDocument(makeSimpleNode(1, "VStack")));
        const auto res = store.applyCommit(c);
        EXPECT_FALSE(res.applied);
        EXPECT_TRUE(res.needsResync);
        EXPECT_EQ(res.diagnosticCode, std::string("FYRE-BRIDGE-001"));
        EXPECT_EQ(store.lastAppliedSequence(), uint64_t{0});
        EXPECT_FALSE(store.rootId().has_value());
        EXPECT_EQ(store.nodeCount(), size_t{0});
    }

    // 2. seq_duplicate_ignored
    {
        NodeStore store;
        RenderCommit c1;
        c1.tabId = 1;
        c1.sequence = 1;
        c1.ops.push_back(RenderOp::resetDocument(makeSimpleNode(1, "VStack", {{"title", "first"}})));
        EXPECT_TRUE(store.applyCommit(c1).applied);

        RenderCommit dup;
        dup.tabId = 1;
        dup.sequence = 1;
        dup.ops.push_back(RenderOp::setAttribute(1, "title", "duplicate-should-not-apply"));
        const auto dupRes = store.applyCommit(dup);
        EXPECT_FALSE(dupRes.applied);
        EXPECT_TRUE(dupRes.ignoredDuplicate);
        EXPECT_FALSE(dupRes.needsResync);
        EXPECT_EQ(store.lastAppliedSequence(), uint64_t{1});
        EXPECT_EQ(store.findNode(1)->attribute("title").value_or(""), std::string("first"));
    }

    // 3. seq_gap_rejected_no_mutation
    {
        NodeStore store;
        RenderCommit c1;
        c1.tabId = 1;
        c1.sequence = 1;
        c1.ops.push_back(RenderOp::resetDocument(makeSimpleNode(1, "VStack", {{"state", "clean"}})));
        EXPECT_TRUE(store.applyCommit(c1).applied);

        RenderCommit gap;
        gap.tabId = 1;
        gap.sequence = 3;
        gap.ops.push_back(RenderOp::setAttribute(1, "state", "corrupted-by-gap"));
        const auto gapRes = store.applyCommit(gap);
        EXPECT_FALSE(gapRes.applied);
        EXPECT_TRUE(gapRes.needsResync);
        EXPECT_EQ(gapRes.diagnosticCode, std::string("FYRE-BRIDGE-001"));
        EXPECT_EQ(store.lastAppliedSequence(), uint64_t{1});
        EXPECT_EQ(store.findNode(1)->attribute("state").value_or(""), std::string("clean"));
    }

    // 4. seq_u64_max_wraps_to_1
    {
        const uint64_t umax = std::numeric_limits<uint64_t>::max();
        NodeStore store;
        RenderCommit seed;
        seed.tabId = 1;
        seed.sequence = umax;
        seed.ops.push_back(RenderOp::resetDocument(makeSimpleNode(1, "VStack", {{"step", "max"}})));
        EXPECT_TRUE(store.applyCommit(seed).applied);
        EXPECT_EQ(store.lastAppliedSequence(), umax);

        // Wrap to 0 MUST be rejected!
        RenderCommit wrapZero;
        wrapZero.tabId = 1;
        wrapZero.sequence = 0;
        wrapZero.ops.push_back(RenderOp::setAttribute(1, "step", "zero"));
        const auto r0 = store.applyCommit(wrapZero);
        EXPECT_FALSE(r0.applied);
        EXPECT_EQ(r0.diagnosticCode, std::string("FYRE-BRIDGE-001"));
        EXPECT_EQ(store.lastAppliedSequence(), umax);
        EXPECT_EQ(store.findNode(1)->attribute("step").value_or(""), std::string("max"));

        // Wrap to 1 MUST be accepted!
        RenderCommit wrapOne;
        wrapOne.tabId = 1;
        wrapOne.sequence = 1;
        wrapOne.ops.push_back(RenderOp::setAttribute(1, "step", "wrapped-1"));
        const auto r1 = store.applyCommit(wrapOne);
        EXPECT_TRUE(r1.applied);
        EXPECT_EQ(store.lastAppliedSequence(), uint64_t{1});
        EXPECT_EQ(store.findNode(1)->attribute("step").value_or(""), std::string("wrapped-1"));
    }

    // 5. atomic_batch_rollback_duplicate_id
    {
        NodeStore store;
        RenderCommit setup;
        setup.tabId = 1;
        setup.sequence = 1;
        setup.ops.push_back(RenderOp::resetDocument(makeSimpleNode(1, "VStack")));
        EXPECT_TRUE(store.applyCommit(setup).applied);

        RenderCommit failing;
        failing.tabId = 1;
        failing.sequence = 2;
        failing.ops.push_back(RenderOp::setAttribute(1, "k", "v"));
        failing.ops.push_back(RenderOp::insertSubtree(1, std::nullopt, makeSimpleNode(1, "Text")));
        const auto res = store.applyCommit(failing);
        EXPECT_FALSE(res.applied);
        EXPECT_TRUE(res.needsResync);
        EXPECT_EQ(res.diagnosticCode, std::string("FYRE-BRIDGE-001"));
        EXPECT_EQ(store.lastAppliedSequence(), uint64_t{1});
        EXPECT_FALSE(store.findNode(1)->hasAttribute("k"));
        EXPECT_EQ(store.findNode(1)->childIds.size(), size_t{0});
    }

    // 6. atomic_batch_rollback_cycle (ancestor reference & intra-subtree duplicate)
    {
        NodeStore store;
        SubtreeNode root = makeSimpleNode(1, "VStack");
        root.children.push_back(makeSimpleNode(2, "HStack"));
        RenderCommit setup;
        setup.tabId = 1;
        setup.sequence = 1;
        setup.ops.push_back(RenderOp::resetDocument(std::move(root)));
        EXPECT_TRUE(store.applyCommit(setup).applied);

        // Subcase A: ancestor reference cycle (3 -> 1 where 1 already exists)
        {
            SubtreeNode bad = makeSimpleNode(3, "VStack");
            bad.children.push_back(makeSimpleNode(1, "VStack"));
            RenderCommit failing;
            failing.tabId = 1;
            failing.sequence = 2;
            failing.ops.push_back(RenderOp::setAttribute(2, "mutated", "true"));
            failing.ops.push_back(RenderOp::insertSubtree(2, std::nullopt, std::move(bad)));
            const auto res = store.applyCommit(failing);
            EXPECT_FALSE(res.applied);
            EXPECT_EQ(res.diagnosticCode, std::string("FYRE-BRIDGE-001"));
            EXPECT_EQ(store.lastAppliedSequence(), uint64_t{1});
            EXPECT_FALSE(store.findNode(2)->hasAttribute("mutated"));
            EXPECT_TRUE(store.findNode(3) == nullptr);
        }

        // Subcase B: intra-subtree duplicate ID (10 -> 10)
        {
            SubtreeNode bad = makeSimpleNode(10, "VStack");
            bad.children.push_back(makeSimpleNode(10, "Text"));
            RenderCommit failing;
            failing.tabId = 1;
            failing.sequence = 2;
            failing.ops.push_back(RenderOp::setAttribute(2, "mutated", "true"));
            failing.ops.push_back(RenderOp::insertSubtree(2, std::nullopt, std::move(bad)));
            const auto res = store.applyCommit(failing);
            EXPECT_FALSE(res.applied);
            EXPECT_EQ(res.diagnosticCode, std::string("FYRE-BRIDGE-001"));
            EXPECT_EQ(store.lastAppliedSequence(), uint64_t{1});
            EXPECT_FALSE(store.findNode(2)->hasAttribute("mutated"));
            EXPECT_TRUE(store.findNode(10) == nullptr);
        }
    }

    // 7. unidirectional_no_local_attr_mutation & SetControlState acknowledged_edit_revision
    {
        NodeStore store;
        SubtreeNode tf = makeSimpleNode(4, "TextField", {{"value", "initial"}, {"data-open", "false"}});
        tf.controlState = ControlState::text("initial", 7, 7);
        RenderCommit setup;
        setup.tabId = 1;
        setup.sequence = 1;
        setup.ops.push_back(RenderOp::resetDocument(std::move(tf)));
        EXPECT_TRUE(store.applyCommit(setup).applied);

        const uint64_t rev1 = store.recordLocalControlEdit(4, ControlState::text("H", 1, 1));
        const uint64_t rev2 = store.recordLocalControlEdit(4, ControlState::text("Hi", 2, 2));
        EXPECT_EQ(rev1, uint64_t{1});
        EXPECT_EQ(rev2, uint64_t{2});
        // DOM attributes MUST remain completely untouched!
        EXPECT_EQ(store.findNode(4)->attribute("value").value_or(""), std::string("initial"));
        EXPECT_EQ(store.findNode(4)->attribute("data-open").value_or(""), std::string("false"));

        // Stale echo (ack = 1 < local rev 2) ignored!
        RenderCommit c2;
        c2.tabId = 1;
        c2.sequence = 2;
        c2.ops.push_back(RenderOp::setControlState(4, ControlState::text("H", 1, 1), 1));
        EXPECT_TRUE(store.applyCommit(c2).applied);
        EXPECT_EQ(store.findNode(4)->displayedControlState().textValue, std::string("Hi"));
        EXPECT_EQ(store.findNode(4)->displayedControlState().selectionStart.value_or(-1), int32_t{2});

        // Matching ack (ack = 2) preserves text & cursor
        RenderCommit c3;
        c3.tabId = 1;
        c3.sequence = 3;
        c3.ops.push_back(RenderOp::setControlState(4, ControlState::text("Hi", 2, 2), 2));
        EXPECT_TRUE(store.applyCommit(c3).applied);
        EXPECT_EQ(store.findNode(4)->displayedControlState().textValue, std::string("Hi"));
        EXPECT_EQ(store.findNode(4)->displayedControlState().selectionStart.value_or(-1), int32_t{2});

        // Server override (ack = 0) ALWAYS wins!
        RenderCommit c4;
        c4.tabId = 1;
        c4.sequence = 4;
        c4.ops.push_back(RenderOp::setControlState(4, ControlState::text("SERVER_RESET", 12, 12), 0));
        EXPECT_TRUE(store.applyCommit(c4).applied);
        EXPECT_EQ(store.findNode(4)->displayedControlState().textValue, std::string("SERVER_RESET"));
        EXPECT_EQ(store.findNode(4)->displayedControlState().selectionStart.value_or(-1), int32_t{12});
    }

    // 8. ResetDocument preserves engine sequence + 2,000-deep tree apply/snapshot/remove
    {
        NodeStore store;
        const auto deepBin = readBinaryFile(tckFixturesDir() / "wire" / "deep_tree_2000.bin");
        const auto deepCommit = decodeRenderCommit(deepBin);
        EXPECT_TRUE(deepCommit.ok());
        EXPECT_TRUE(store.applyCommit(*deepCommit.value).applied);
        EXPECT_EQ(store.lastAppliedSequence(), uint64_t{1});
        EXPECT_EQ(store.nodeCount(), size_t{2001});
        EXPECT_EQ(store.collectText(1), std::string("deep-leaf-2000"));

        const auto snap = store.captureSnapshot("k1", "https://example.com/", "Deep");
        EXPECT_EQ(snap.nodes.size(), size_t{2001});

        // Second ResetDocument at sequence 2 preserves engine sequence 2
        RenderCommit reset2;
        reset2.tabId = 1;
        reset2.sequence = 2;
        reset2.ops.push_back(RenderOp::resetDocument(makeSimpleNode(50, "VStack")));
        EXPECT_TRUE(store.applyCommit(reset2).applied);
        EXPECT_EQ(store.lastAppliedSequence(), uint64_t{2});
        EXPECT_EQ(store.nodeCount(), size_t{1});

        // Sequence 3 incremental succeeds (sequence did NOT reset to 0!)
        RenderCommit inc3;
        inc3.tabId = 1;
        inc3.sequence = 3;
        inc3.ops.push_back(RenderOp::setAttribute(50, "ok", "1"));
        EXPECT_TRUE(store.applyCommit(inc3).applied);
        EXPECT_EQ(store.lastAppliedSequence(), uint64_t{3});

        // RemoveNode rollback restores removed subtree cleanly
        RenderCommit badRemove;
        badRemove.tabId = 1;
        badRemove.sequence = 4;
        badRemove.ops.push_back(RenderOp::removeNode(50));
        badRemove.ops.push_back(RenderOp::setAttribute(999999, "nope", "1")); // fails!
        EXPECT_FALSE(store.applyCommit(badRemove).applied);
        EXPECT_EQ(store.lastAppliedSequence(), uint64_t{3});
        EXPECT_TRUE(store.findNode(50) != nullptr);
    }
}

// ============================================================================
// Suite 4: Security — ALL 26 URL Vectors & ALL 14 Font Extension Vectors
// ============================================================================

void runSecuritySuite() {
    struct UrlVector {
        std::string url;
        std::vector<UrlContext> allowed;
        std::vector<UrlContext> denied;
    };

    const std::vector<UrlContext> all6 = {
        UrlContext::Navigation,
        UrlContext::Link,
        UrlContext::Share,
        UrlContext::Image,
        UrlContext::Font,
        UrlContext::DeepLink,
    };

    // Exact 26 URL vectors from fyre-tck/fixtures/security/url_and_injection.json
    const std::vector<UrlVector> vectors = {
        {"javascript:alert(1)", {}, all6},
        {"JAVASCRIPT:alert(1)", {}, all6},
        {":javascript:alert(1)", {}, all6},
        {"  javascript:alert(1)", {}, all6},
        {"vbscript:msgbox(1)", {}, all6},
        {"file:///etc/passwd", {}, all6},
        {"intent://scan/#Intent;end", {}, all6},
        {"content://settings/secure", {}, all6},
        {"data:text/html,<script>alert(1)</script>", {}, all6},
        {"data:image/svg+xml,<svg onload=alert(1)>", {}, all6},
        {"https://example.com/\r\nX-Injected: 1", {}, all6},
        {std::string("https://example.com/\0evil", 25), {}, all6},
        {"https://example.com/%0d%0aSet-Cookie:a=1", {}, all6},
        {"https://example.com/%00evil", {}, all6},
        {"//evil.example/phish", {}, all6},
        {"fyre://showcase/../../etc/passwd", {}, all6},
        {"fyre://showcase/%2e%2e/admin", {}, all6},
        {"https://user:pass@example.com/secret", {}, {UrlContext::DeepLink}},
        {"https://example.com/path?a=1", all6, {}},
        {"http://localhost:4000/page", all6, {}},
        {"fyre://showcase/vss",
         {UrlContext::Navigation, UrlContext::DeepLink},
         {UrlContext::Share, UrlContext::Image, UrlContext::Font}},
        {"/relative/route",
         {UrlContext::Navigation, UrlContext::Link, UrlContext::Image, UrlContext::Font},
         {UrlContext::Share, UrlContext::DeepLink}},
        {"mailto:support@fyre.dev",
         {UrlContext::Link},
         {UrlContext::Navigation, UrlContext::Share, UrlContext::Image, UrlContext::Font, UrlContext::DeepLink}},
        {"tel:+15551234567",
         {UrlContext::Link},
         {UrlContext::Navigation, UrlContext::Share, UrlContext::Image, UrlContext::Font, UrlContext::DeepLink}},
        {"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=",
         {UrlContext::Image},
         {UrlContext::Navigation, UrlContext::Link, UrlContext::Share, UrlContext::Font, UrlContext::DeepLink}},
        {"data:font/ttf;base64,AAEAAA==",
         {UrlContext::Font},
         {UrlContext::Navigation, UrlContext::Link, UrlContext::Share, UrlContext::Image, UrlContext::DeepLink}},
    };

    EXPECT_EQ(vectors.size(), size_t{26});
    for (const auto& v : vectors) {
        for (UrlContext ctx : v.allowed) {
            EXPECT_TRUE(sanitize_url(v.url, ctx).has_value());
        }
        for (UrlContext ctx : v.denied) {
            EXPECT_FALSE(sanitize_url(v.url, ctx).has_value());
        }
    }

    // Font extension allowlist (4 allowed + 10 denied = 14 vectors from url_and_injection.json)
    for (std::string_view ok : {"ttf", "otf", "woff2", "ttc"}) {
        EXPECT_TRUE(isSafeFontExtension(ok));
        EXPECT_EQ(sanitizeFontExtension(ok).value_or(""), std::string(ok));
    }
    const std::vector<std::string> deniedExts = {
        "../../../tmp/evil",
        "..\\evil.ttf",
        "exe",
        "sh",
        "",
        "ttf.exe",
        std::string("ttf\0.sh", 7),
        "svg",
        "html",
        "js",
    };
    EXPECT_EQ(deniedExts.size(), size_t{10});
    for (const auto& bad : deniedExts) {
        EXPECT_FALSE(isSafeFontExtension(bad));
        EXPECT_FALSE(sanitizeFontExtension(bad).has_value());
    }

    // Origin normalization & SHA-256 NIST vectors
    EXPECT_EQ(normalizeOrigin("HTTPS://Example.COM:443/path?q=1"), std::string("https://example.com"));
    EXPECT_EQ(normalizeOrigin("http://example.com:80/a"), std::string("http://example.com"));
    EXPECT_EQ(normalizeOrigin("https://example.com:8443/a"), std::string("https://example.com:8443"));
    EXPECT_EQ(normalizeOrigin("http://[::1]:8080/x"), std::string("http://[::1]:8080"));
    EXPECT_EQ(normalizeOrigin("/relative"), std::string("local://default"));

    EXPECT_EQ(
        sha256Hex(""),
        std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    EXPECT_EQ(
        sha256Hex("abc"),
        std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
}

// ============================================================================
// Suite 5: Origin-Keyed 4-Tier LifecycleTemplateStore & 32-Origin LRU Eviction
// ============================================================================

void runLifecycleSuite() {
    const std::filesystem::path tmpDir =
        std::filesystem::temp_directory_path() / "fyre-bridge-cpp-lifecycle-test";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);

    std::vector<std::string> diagCodes;
    auto onDiag = [&](std::string_view code, std::string_view) {
        diagCodes.emplace_back(code);
    };

    const std::string vmlOriginA =
        "<vml><head>"
        "<VStack template=\"disconnected\" presentation=\"overlay\"><Text>Origin A Offline</Text></VStack>"
        "<VStack template=\"error\" presentation=\"replace\"><Text context=\"errorMessage\">Origin A Error</Text></VStack>"
        "</head><body><Text>Body A</Text></body></vml>";

    const std::string vmlBundled =
        "<vml><head>"
        "<VStack template=\"disconnected\"><Text>Bundled Offline</Text></VStack>"
        "</head><body><Text>Bundled</Text></body></vml>";

    {
        LifecycleTemplateStore store(tmpDir, onDiag);
        EXPECT_TRUE(store.registerBundledVml(vmlBundled));

        // Ingest Origin A on default port :443
        EXPECT_EQ(store.ingestRemoteVml("https://alpha.example:443/home", vmlOriginA), size_t{2});

        // Tier 1 hits for Origin A (normalized origin without :443!)
        const auto resA = store.resolve(LifecycleKind::Disconnected, "https://alpha.example/settings");
        EXPECT_EQ(resA.tier, LifecycleTier::LiveRemoteHead);
        EXPECT_EQ(resA.presentation, LifecyclePresentation::Overlay);
        EXPECT_TRUE(resA.vmlMarkup.find("Origin A Offline") != std::string::npos);

        // Origin B MUST NOT see Origin A's Tier 1 live template -> falls back to Tier 3 Bundled!
        const auto resB = store.resolve(LifecycleKind::Disconnected, "https://beta.example/home");
        EXPECT_EQ(resB.tier, LifecycleTier::Bundled);
        EXPECT_TRUE(resB.vmlMarkup.find("Bundled Offline") != std::string::npos);

        // Non-destructive merge: page without lifecycle templates on Origin A preserves Tier 1 & Tier 2
        EXPECT_EQ(store.ingestRemoteVml("https://alpha.example/plain", "<vml><body><Text>Plain</Text></body></vml>"), size_t{0});
        const auto stillA = store.resolve(LifecycleKind::Error, "https://alpha.example/plain");
        EXPECT_EQ(stillA.tier, LifecycleTier::LiveRemoteHead);
        EXPECT_EQ(stillA.presentation, LifecyclePresentation::Replace);

        // Clearing Tier 1 falls back to Tier 2 PersistedRemoteHead for Origin A
        store.clearLiveTemplates("https://alpha.example/");
        const auto tier2A = store.resolve(LifecycleKind::Disconnected, "https://alpha.example/");
        EXPECT_EQ(tier2A.tier, LifecycleTier::PersistedRemoteHead);
        EXPECT_TRUE(tier2A.vmlMarkup.find("Origin A Offline") != std::string::npos);
    }

    // Cold reload from disk in a fresh store instance -> hits Tier 2 PersistedRemoteHead
    {
        LifecycleTemplateStore coldStore(tmpDir, onDiag);
        const auto coldA = coldStore.resolve(LifecycleKind::Disconnected, "https://alpha.example/");
        EXPECT_EQ(coldA.tier, LifecycleTier::PersistedRemoteHead);
        EXPECT_TRUE(coldA.rootNode.has_value());
        EXPECT_TRUE(coldA.vmlMarkup.find("Origin A Offline") != std::string::npos);

        // Unknown kind without bundled template -> Tier 4 BuiltIn
        const auto tier4 = coldStore.resolve(LifecycleKind::Launch, "https://alpha.example/");
        EXPECT_EQ(tier4.tier, LifecycleTier::BuiltIn);
        EXPECT_TRUE(tier4.rootNode.has_value());
    }

    // Corrupt cache file recovery emits FYRE-LIFECYCLE-001 and falls back cleanly
    {
        LifecycleTemplateStore corruptStore(tmpDir, onDiag);
        const auto corruptPath = corruptStore.diskPathForOrigin("https://corrupt.example");
        std::filesystem::create_directories(corruptPath.parent_path(), ec);
        {
            std::ofstream ofs(corruptPath, std::ios::binary | std::ios::trunc);
            ofs << "{not valid json!!!";
        }
        diagCodes.clear();
        const auto res = corruptStore.resolve(LifecycleKind::Error, "https://corrupt.example/x");
        EXPECT_EQ(res.tier, LifecycleTier::BuiltIn);
        EXPECT_FALSE(diagCodes.empty());
        EXPECT_EQ(diagCodes.front(), std::string("FYRE-LIFECYCLE-001"));
    }

    // Bounded 32-origin LRU eviction
    {
        const std::filesystem::path lruDir = tmpDir / "lru";
        LifecycleTemplateStore lruStore(lruDir, onDiag);
        for (int i = 0; i < 35; ++i) {
            const std::string origin = "https://origin" + std::to_string(i) + ".example/app";
            const std::string vml =
                "<vml><head><VStack template=\"error\"><Text>Err " + std::to_string(i)
                + "</Text></VStack></head><body><Text>OK</Text></body></vml>";
            EXPECT_EQ(lruStore.ingestRemoteVml(origin, vml), size_t{1});
        }
        EXPECT_EQ(lruStore.cachedOriginCount(), LifecycleTemplateStore::kMaxCachedOrigins);
        // Oldest 3 origins (0, 1, 2) evicted from disk; newest (34) present on disk!
        EXPECT_FALSE(std::filesystem::exists(lruStore.diskPathForOrigin("https://origin0.example")));
        EXPECT_FALSE(std::filesystem::exists(lruStore.diskPathForOrigin("https://origin2.example")));
        EXPECT_TRUE(std::filesystem::exists(lruStore.diskPathForOrigin("https://origin34.example")));
    }

    // Context text substitution
    LifecycleContextValues ctx{"Gateway Timeout", 504, "https://api.example/v1"};
    EXPECT_EQ(LifecycleTemplateStore::resolveContextText("errorMessage", "Fallback", ctx), std::string("Gateway Timeout"));
    EXPECT_EQ(LifecycleTemplateStore::resolveContextText("statusCode", "0", ctx), std::string("504"));
    EXPECT_EQ(LifecycleTemplateStore::resolveContextText("failedURL", "-", ctx), std::string("https://api.example/v1"));
    EXPECT_EQ(LifecycleTemplateStore::resolveContextText("errorMessage", "Fallback", LifecycleContextValues{}), std::string("Fallback"));

    std::filesystem::remove_all(tmpDir, ec);
}

} // namespace

int main(int argc, char** argv) {
    std::string suite = "all";
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string_view(argv[i]) == "--suite") {
            suite = argv[i + 1];
        }
    }

    if (suite == "all" || suite == "wire") {
        runWireSuite();
    }
    if (suite == "all" || suite == "cabi") {
        runCAbiSuite();
    }
    if (suite == "all" || suite == "store") {
        runStoreSuite();
    }
    if (suite == "all" || suite == "security") {
        runSecuritySuite();
    }
    if (suite == "all" || suite == "lifecycle") {
        runLifecycleSuite();
    }

    std::cout << "[fyre_bridge_tests:" << suite << "] passed=" << g_assertionsPassed
              << " failed=" << g_assertionsFailed << "\n";
    return g_assertionsFailed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
