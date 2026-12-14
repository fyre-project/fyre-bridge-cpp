#include "fyre/bridge/bridge.hpp"

#include "crane_mock.h"

#include <utility>

namespace fyre::bridge {

namespace {

struct OwnedBytes {
    crane_owned_bytes_t raw{nullptr, 0};

    OwnedBytes() = default;
    ~OwnedBytes() { reset(); }
    OwnedBytes(const OwnedBytes&) = delete;
    OwnedBytes& operator=(const OwnedBytes&) = delete;

    void reset() noexcept {
        if (raw.ptr != nullptr || raw.len != 0) {
            crane_bytes_free(raw);
            raw = {nullptr, 0};
        }
    }

    [[nodiscard]] crane_owned_bytes_t* out() noexcept {
        reset();
        return &raw;
    }

    [[nodiscard]] std::string toString() const {
        if (raw.ptr == nullptr || raw.len == 0) {
            return {};
        }
        return std::string(reinterpret_cast<const char*>(raw.ptr), raw.len);
    }

    [[nodiscard]] std::span<const uint8_t> span() const noexcept {
        return raw.ptr != nullptr
            ? std::span<const uint8_t>(raw.ptr, raw.len)
            : std::span<const uint8_t>{};
    }
};

crane_bytes_t toCraneBytes(std::string_view sv) noexcept {
    if (sv.empty()) {
        return {nullptr, 0};
    }
    return {reinterpret_cast<const uint8_t*>(sv.data()), sv.size()};
}

crane_bytes_t toCraneBytes(std::span<const uint8_t> sp) noexcept {
    if (sp.empty()) {
        return {nullptr, 0};
    }
    return {sp.data(), sp.size()};
}

extern "C" bool statelessSupportsProbeTrampoline(void* ctx, crane_bytes_t stmt) noexcept {
    try {
        if (ctx == nullptr) {
            return false;
        }
        const auto* fn = static_cast<const SupportsProbeFn*>(ctx);
        if (!(*fn)) {
            return false;
        }
        std::string_view sv;
        if (stmt.ptr != nullptr && stmt.len > 0) {
            sv = {reinterpret_cast<const char*>(stmt.ptr), stmt.len};
        }
        return (*fn)(sv);
    } catch (...) {
        return false;
    }
}

} // namespace

std::string craneMockVersion() {
    const char* ver = crane_mock_version();
    return ver != nullptr ? std::string(ver) : std::string{};
}

std::optional<SubtreeNode> parseVmlRaw(
    std::string_view vml,
    NodeId& ioNextNodeId,
    VmlParseError* outError) {
    OwnedBytes wireOut;
    OwnedBytes errOut;
    uint32_t errLine = 0;
    uint32_t errCol = 0;
    crane_node_id nextId = ioNextNodeId;

    const Status st = static_cast<Status>(crane_vml_parse_ex(
        toCraneBytes(vml),
        &nextId,
        false,
        wireOut.out(),
        errOut.out(),
        &errLine,
        &errCol));

    if (st != Status::Ok) {
        if (outError != nullptr) {
            outError->status = st;
            outError->message = errOut.toString();
            outError->line = errLine;
            outError->column = errCol;
        }
        return std::nullopt;
    }

    WireDecoder dec(wireOut.span());
    SubtreeNode root;
    if (!dec.readSubtreeNode(root, true) || !dec.expectEnd()) {
        if (outError != nullptr) {
            outError->status = Status::ParseFailed;
            outError->message = "Failed to decode FYRE_WIRE_V1 SubtreeNode";
            outError->line = 0;
            outError->column = 0;
        }
        return std::nullopt;
    }

    ioNextNodeId = nextId;
    return root;
}

std::optional<VmlEnvelopeResult> parseVmlEnvelope(
    std::string_view vml,
    NodeId& ioNextNodeId,
    VmlParseError* outError) {
    OwnedBytes wireOut;
    OwnedBytes errOut;
    uint32_t errLine = 0;
    uint32_t errCol = 0;
    crane_node_id nextId = ioNextNodeId;

    const Status st = static_cast<Status>(crane_vml_parse_ex(
        toCraneBytes(vml),
        &nextId,
        true,
        wireOut.out(),
        errOut.out(),
        &errLine,
        &errCol));

    if (st != Status::Ok) {
        if (outError != nullptr) {
            outError->status = st;
            outError->message = errOut.toString();
            outError->line = errLine;
            outError->column = errCol;
        }
        return std::nullopt;
    }

    WireDecoder dec(wireOut.span());
    VmlEnvelopeResult env;
    if (!dec.readVmlEnvelopeResult(env) || !dec.expectEnd()) {
        if (outError != nullptr) {
            outError->status = Status::ParseFailed;
            outError->message = "Failed to decode FYRE_WIRE_V1 VmlEnvelopeResult";
            outError->line = 0;
            outError->column = 0;
        }
        return std::nullopt;
    }

    ioNextNodeId = nextId;
    return env;
}

std::optional<std::string> serializeVml(const SubtreeNode& node) {
    WireEncoder enc;
    if (!enc.writeSubtreeNode(node)) {
        return std::nullopt;
    }
    OwnedBytes out;
    const Status st = static_cast<Status>(crane_vml_serialize(toCraneBytes(enc.span()), out.out()));
    if (st != Status::Ok) {
        return std::nullopt;
    }
    return out.toString();
}

std::optional<std::string> stripVssComments(std::string_view css) {
    OwnedBytes out;
    const Status st = static_cast<Status>(crane_vss_strip_comments(toCraneBytes(css), out.out()));
    if (st != Status::Ok) {
        return std::nullopt;
    }
    return out.toString();
}

std::optional<std::string> resolveVssUrl(
    std::string_view rawUrl,
    std::string_view baseUrl,
    bool allowDataScheme) {
    OwnedBytes out;
    const Status st = static_cast<Status>(crane_vss_resolve_url_ex(
        toCraneBytes(rawUrl),
        toCraneBytes(baseUrl),
        allowDataScheme,
        out.out()));
    if (st != Status::Ok) {
        return std::nullopt;
    }
    return out.toString();
}

std::optional<VssParsedStylesheet> parseVssStylesheet(
    std::string_view css,
    std::string_view baseUrl) {
    OwnedBytes wireOut;
    const Status st = static_cast<Status>(crane_vss_parse(
        toCraneBytes(css),
        toCraneBytes(baseUrl),
        wireOut.out()));
    if (st != Status::Ok) {
        return std::nullopt;
    }
    WireDecoder dec(wireOut.span());
    VssParsedStylesheet parsed;
    if (!dec.readVssParsedStylesheet(parsed) || !dec.expectEnd()) {
        return std::nullopt;
    }
    return parsed;
}

std::optional<VssInlineStyle> parseVssInlineStyle(std::string_view styleText) {
    OwnedBytes wireOut;
    const Status st = static_cast<Status>(crane_vss_parse_inline_style(
        toCraneBytes(styleText),
        wireOut.out()));
    if (st != Status::Ok) {
        return std::nullopt;
    }
    WireDecoder dec(wireOut.span());
    VssInlineStyle parsed;
    if (!dec.readVssInlineStyle(parsed) || !dec.expectEnd()) {
        return std::nullopt;
    }
    return parsed;
}

std::optional<VssResolveResult> resolveVss(
    const VssResolveRequest& request,
    const SupportsProbeFn& probe) {
    WireEncoder enc;
    if (!enc.writeVssResolveRequest(request)) {
        return std::nullopt;
    }
    OwnedBytes wireOut;
    const Status st = static_cast<Status>(crane_vss_resolve(
        toCraneBytes(enc.span()),
        probe ? &statelessSupportsProbeTrampoline : nullptr,
        probe ? const_cast<SupportsProbeFn*>(&probe) : nullptr,
        wireOut.out()));
    if (st != Status::Ok) {
        return std::nullopt;
    }
    WireDecoder dec(wireOut.span());
    VssResolveResult result;
    if (!dec.readVssResolveResult(result) || !dec.expectEnd()) {
        return std::nullopt;
    }
    return result;
}

std::optional<AcceptParseResult> parseAcceptHeader(
    std::string_view header,
    std::string_view dialectFilter) {
    OwnedBytes wireOut;
    double quality = 0.0;
    const Status st = static_cast<Status>(crane_accept_parse_detailed(
        toCraneBytes(header),
        toCraneBytes(dialectFilter),
        wireOut.out(),
        &quality));
    if (st != Status::Ok) {
        return std::nullopt;
    }
    WireDecoder dec(wireOut.span());
    ClientProfile profile;
    if (!dec.readClientProfile(profile) || !dec.expectEnd()) {
        return std::nullopt;
    }
    return AcceptParseResult{std::move(profile), quality};
}

std::optional<std::string> formatAcceptHeader(const ClientProfile& profile) {
    WireEncoder enc;
    enc.writeClientProfile(profile);
    OwnedBytes out;
    const Status st = static_cast<Status>(crane_accept_format(toCraneBytes(enc.span()), out.out()));
    if (st != Status::Ok) {
        return std::nullopt;
    }
    return out.toString();
}

std::optional<std::string> wireToJson(WireJsonKind kind, std::span<const uint8_t> wireBytes) {
    OwnedBytes out;
    const Status st = static_cast<Status>(crane_wire_to_json(
        static_cast<uint32_t>(kind),
        toCraneBytes(wireBytes),
        out.out()));
    if (st != Status::Ok) {
        return std::nullopt;
    }
    return out.toString();
}

} // namespace fyre::bridge
