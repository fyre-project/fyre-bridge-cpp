#pragma once

#include "fyre/bridge/engine_host.hpp"
#include "fyre/bridge/event_queue.hpp"
#include "fyre/bridge/geometry.hpp"
#include "fyre/bridge/lifecycle_store.hpp"
#include "fyre/bridge/node_store.hpp"
#include "fyre/bridge/types.hpp"
#include "fyre/bridge/url_sanitizer.hpp"
#include "fyre/bridge/wire_codec.hpp"

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace fyre::bridge {

struct VmlParseError {
    Status status = Status::ParseFailed;
    std::string message;
    uint32_t line = 0;
    uint32_t column = 0;
};

struct AcceptParseResult {
    ClientProfile profile;
    double quality = 1.0;
};

// Returns crane-mock semantic version (e.g. "0.3.0").
[[nodiscard]] std::string craneMockVersion();

// Stateless VML 2.1 parsing (delegated 100% to crane_vml_parse_ex).
[[nodiscard]] std::optional<SubtreeNode> parseVmlRaw(
    std::string_view vml,
    NodeId& ioNextNodeId,
    VmlParseError* outError = nullptr);

[[nodiscard]] std::optional<VmlEnvelopeResult> parseVmlEnvelope(
    std::string_view vml,
    NodeId& ioNextNodeId,
    VmlParseError* outError = nullptr);

// Iterative VML XML serializer (delegated to crane_vml_serialize).
[[nodiscard]] std::optional<std::string> serializeVml(const SubtreeNode& node);

// Stateless VSS 1.1 Core helpers (delegated to crane_vss_*).
[[nodiscard]] std::optional<std::string> stripVssComments(std::string_view css);

[[nodiscard]] std::optional<std::string> resolveVssUrl(
    std::string_view rawUrl,
    std::string_view baseUrl,
    bool allowDataScheme = false);

[[nodiscard]] std::optional<VssParsedStylesheet> parseVssStylesheet(
    std::string_view css,
    std::string_view baseUrl = {});

[[nodiscard]] std::optional<VssInlineStyle> parseVssInlineStyle(std::string_view styleText);

[[nodiscard]] std::optional<VssResolveResult> resolveVss(
    const VssResolveRequest& request,
    const SupportsProbeFn& probe = {});

// RFC 9110 Accept header parsing & formatting (accepts application/<dialect>+vml legacy alias).
[[nodiscard]] std::optional<AcceptParseResult> parseAcceptHeader(
    std::string_view header,
    std::string_view dialectFilter = {});

[[nodiscard]] std::optional<std::string> formatAcceptHeader(const ClientProfile& profile);

// Debug JSON formatting for FYRE_WIRE_V1 payloads (crane_wire_to_json, kinds 1..6).
[[nodiscard]] std::optional<std::string> wireToJson(
    WireJsonKind kind,
    std::span<const uint8_t> wireBytes);

} // namespace fyre::bridge
