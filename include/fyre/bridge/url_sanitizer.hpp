#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace fyre::bridge {

// Strict per-context URL allowlist contexts matching SPEC.md §5.3 & fyre-tck url_and_injection.json.
enum class UrlContext : uint8_t {
    Navigation = 0,
    Link = 1,
    Share = 2,
    Image = 3,
    Font = 4,
    DeepLink = 5,
};

// Sanitizes and validates `url` against the strict per-context allowlist & injection filters.
// Unconditionally rejects:
//  - javascript:, vbscript:, file://, intent://, content://, malformed leading colon (:javascript:)
//  - data:text/html, data:image/svg+xml (only safe raster data:image/* in Image, data:font/* in Font)
//  - raw ASCII control chars (\r, \n, \0, < 0x20, 0x7F) and percent-encoded control chars (%00..%1F, %7F)
//  - protocol-relative URLs (//evil.example)
//  - backslashes (\, %5c) and dot-segment path traversal (.., ., %2e, %2E)
//  - userinfo (user:pass@) in authority URLs
// Returns the trimmed sanitized URL if allowed, or std::nullopt if rejected.
[[nodiscard]] std::optional<std::string> sanitizeUrl(std::string_view url, UrlContext context);

// Snake-case convenience alias.
[[nodiscard]] inline std::optional<std::string> sanitize_url(std::string_view url, UrlContext context) {
    return sanitizeUrl(url, context);
}

// Strict font filename extension allowlist ("ttf", "otf", "woff2", "ttc" ONLY — exact lowercase ASCII match,
// rejecting paths, dots, NUL bytes, scripts, and executables).
[[nodiscard]] bool isSafeFontExtension(std::string_view extension) noexcept;

[[nodiscard]] inline bool is_safe_font_extension(std::string_view extension) noexcept {
    return isSafeFontExtension(extension);
}

// Returns the canonical lowercase allowed font extension, or std::nullopt if rejected.
[[nodiscard]] std::optional<std::string> sanitizeFontExtension(std::string_view extension);

[[nodiscard]] inline std::optional<std::string> sanitize_font_extension(std::string_view extension) {
    return sanitizeFontExtension(extension);
}

// Normalizes a URL into canonical `scheme://host[:port]` origin (lowercased scheme & host;
// strips default ports :80 for http and :443 for https; strips userinfo/path/query/fragment).
[[nodiscard]] std::string normalizeOrigin(std::string_view url);

// Pure C++20 SHA-256 hex digest (64 lowercase hex characters; zero external crypto deps).
[[nodiscard]] std::string sha256Hex(std::string_view input);

} // namespace fyre::bridge
