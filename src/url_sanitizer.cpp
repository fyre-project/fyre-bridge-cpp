#include "fyre/bridge/url_sanitizer.hpp"

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace fyre::bridge {

namespace {

[[nodiscard]] char toLowerAsciiChar(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

[[nodiscard]] std::string toLowerAscii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(toLowerAsciiChar(c));
    }
    return out;
}

[[nodiscard]] int hexNibble(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

[[nodiscard]] bool hasDangerousRawOrEncodedChars(std::string_view raw, std::string_view trimmed) noexcept {
    // 1. Check raw bytes BEFORE trimming for any ASCII control char (< 0x20 or 0x7F),
    //    rejecting \r, \n, \0, \t, etc.
    for (unsigned char ch : raw) {
        if (ch < 0x20u || ch == 0x7Fu) {
            return true;
        }
    }

    // 2. Check trimmed URL for backslashes and dangerous percent-encodings
    //    (%00..%1F, %7F, %5c/\, %2e/.).
    for (size_t i = 0; i < trimmed.size(); ++i) {
        const char ch = trimmed[i];
        if (ch == '\\') {
            return true;
        }
        if (ch == '%' && i + 2u < trimmed.size()) {
            const int hi = hexNibble(trimmed[i + 1u]);
            const int lo = hexNibble(trimmed[i + 2u]);
            if (hi >= 0 && lo >= 0) {
                const uint8_t decoded = static_cast<uint8_t>((hi << 4) | lo);
                if (decoded < 0x20u || decoded == 0x7Fu || decoded == '\\' || decoded == '.') {
                    return true;
                }
            }
        }
    }
    return false;
}

[[nodiscard]] bool hasDotSegmentInPath(std::string_view path) noexcept {
    size_t pos = 0;
    while (pos <= path.size()) {
        const size_t slash = path.find('/', pos);
        const std::string_view seg =
            (slash == std::string_view::npos) ? path.substr(pos) : path.substr(pos, slash - pos);
        if (seg == "." || seg == "..") {
            return true;
        }
        if (slash == std::string_view::npos) {
            break;
        }
        pos = slash + 1u;
    }
    return false;
}

[[nodiscard]] bool isValidSchemeSyntax(std::string_view scheme) noexcept {
    if (scheme.empty()) {
        return false;
    }
    const unsigned char first = static_cast<unsigned char>(scheme[0]);
    if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z'))) {
        return false;
    }
    for (size_t i = 1; i < scheme.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(scheme[i]);
        const bool ok = (c >= 'a' && c <= 'z')
            || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9')
            || c == '+' || c == '-' || c == '.';
        if (!ok) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool isAllowedDataImageMime(std::string_view mimeLower) noexcept {
    // Strictly raster formats ONLY; explicitly rejects image/svg+xml and text/html!
    return mimeLower == "image/png"
        || mimeLower == "image/jpeg"
        || mimeLower == "image/jpg"
        || mimeLower == "image/gif"
        || mimeLower == "image/webp"
        || mimeLower == "image/avif"
        || mimeLower == "image/bmp"
        || mimeLower == "image/x-icon";
}

[[nodiscard]] bool isAllowedDataFontMime(std::string_view mimeLower) noexcept {
    return mimeLower == "font/ttf"
        || mimeLower == "font/otf"
        || mimeLower == "font/woff2"
        || mimeLower == "font/woff"
        || mimeLower == "font/collection"
        || mimeLower == "application/font-sfnt"
        || mimeLower == "application/x-font-ttf"
        || mimeLower == "application/x-font-opentype";
}

[[nodiscard]] uint32_t rotr32(uint32_t x, unsigned n) noexcept {
    return (x >> n) | (x << (32u - n));
}

} // namespace

std::optional<std::string> sanitizeUrl(std::string_view url, UrlContext context) {
    if (url.empty()) {
        return std::nullopt;
    }

    // Trim leading/trailing ASCII space (0x20) only; control chars (< 0x20, 0x7F) are rejected below.
    size_t start = 0;
    size_t end = url.size();
    while (start < end && url[start] == ' ') {
        ++start;
    }
    while (end > start && url[end - 1u] == ' ') {
        --end;
    }
    const std::string_view trimmed = url.substr(start, end - start);
    if (trimmed.empty()) {
        return std::nullopt;
    }

    if (hasDangerousRawOrEncodedChars(url, trimmed)) {
        return std::nullopt;
    }

    // Reject protocol-relative URLs (//evil.example/...)
    if (trimmed.size() >= 2u && trimmed[0] == '/' && trimmed[1] == '/') {
        return std::nullopt;
    }

    // Reject malformed leading colon (:javascript:alert(1))
    if (trimmed[0] == ':') {
        return std::nullopt;
    }

    // Relative root-anchored paths (/relative/route)
    if (trimmed[0] == '/') {
        const size_t qf = trimmed.find_first_of("?#");
        const std::string_view path =
            (qf == std::string_view::npos) ? trimmed : trimmed.substr(0, qf);
        if (hasDotSegmentInPath(path)) {
            return std::nullopt;
        }
        switch (context) {
        case UrlContext::Navigation:
        case UrlContext::Link:
        case UrlContext::Image:
        case UrlContext::Font:
            return std::string(trimmed);
        case UrlContext::Share:
        case UrlContext::DeepLink:
            return std::nullopt;
        }
        return std::nullopt;
    }

    // Require an explicit scheme before any '/', '?', '#'
    const size_t colonPos = trimmed.find(':');
    const size_t delimPos = trimmed.find_first_of("/?#");
    if (colonPos == std::string_view::npos || (delimPos != std::string_view::npos && delimPos < colonPos)) {
        return std::nullopt;
    }

    const std::string_view rawScheme = trimmed.substr(0, colonPos);
    if (!isValidSchemeSyntax(rawScheme)) {
        return std::nullopt;
    }
    const std::string scheme = toLowerAscii(rawScheme);

    if (scheme == "http" || scheme == "https" || scheme == "fyre") {
        // Check context allowlist for custom "fyre" scheme
        if (scheme == "fyre"
            && context != UrlContext::Navigation
            && context != UrlContext::DeepLink) {
            return std::nullopt;
        }

        // Must have "://" followed by non-empty authority
        if (trimmed.size() < colonPos + 4u
            || trimmed[colonPos + 1u] != '/'
            || trimmed[colonPos + 2u] != '/') {
            return std::nullopt;
        }
        const std::string_view rest = trimmed.substr(colonPos + 3u);
        const size_t authEnd = rest.find_first_of("/?#");
        const std::string_view authority =
            (authEnd == std::string_view::npos) ? rest : rest.substr(0, authEnd);
        if (authority.empty()) {
            return std::nullopt;
        }

        // Reject userinfo (user:pass@host)
        if (authority.find('@') != std::string_view::npos) {
            return std::nullopt;
        }

        if (authEnd != std::string_view::npos && rest[authEnd] == '/') {
            const std::string_view pathAndRest = rest.substr(authEnd);
            const size_t qf = pathAndRest.find_first_of("?#");
            const std::string_view path =
                (qf == std::string_view::npos) ? pathAndRest : pathAndRest.substr(0, qf);
            if (hasDotSegmentInPath(path)) {
                return std::nullopt;
            }
        }
        return std::string(trimmed);
    }

    if (scheme == "mailto" || scheme == "tel") {
        if (context != UrlContext::Link) {
            return std::nullopt;
        }
        const std::string_view body = trimmed.substr(colonPos + 1u);
        if (body.empty() || body.find(' ') != std::string_view::npos) {
            return std::nullopt;
        }
        return std::string(trimmed);
    }

    if (scheme == "data") {
        if (context != UrlContext::Image && context != UrlContext::Font) {
            return std::nullopt;
        }
        const std::string_view rest = trimmed.substr(colonPos + 1u);
        const size_t commaPos = rest.find(',');
        if (commaPos == std::string_view::npos) {
            return std::nullopt;
        }
        const std::string_view header = rest.substr(0, commaPos);
        const size_t semiPos = header.find(';');
        const std::string_view mime =
            (semiPos == std::string_view::npos) ? header : header.substr(0, semiPos);
        const std::string mimeLower = toLowerAscii(mime);

        if (context == UrlContext::Image && isAllowedDataImageMime(mimeLower)) {
            return std::string(trimmed);
        }
        if (context == UrlContext::Font && isAllowedDataFontMime(mimeLower)) {
            return std::string(trimmed);
        }
        return std::nullopt;
    }

    // All other schemes (javascript, vbscript, file, intent, content, etc.) unconditionally denied.
    return std::nullopt;
}

bool isSafeFontExtension(std::string_view extension) noexcept {
    if (extension.empty() || extension.size() > 8u) {
        return false;
    }
    char lower[8]{};
    for (size_t i = 0; i < extension.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(extension[i]);
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
            return false;
        }
        lower[i] = toLowerAsciiChar(static_cast<char>(c));
    }
    const std::string_view sv(lower, extension.size());
    return sv == "ttf" || sv == "otf" || sv == "woff2" || sv == "ttc";
}

std::optional<std::string> sanitizeFontExtension(std::string_view extension) {
    if (!isSafeFontExtension(extension)) {
        return std::nullopt;
    }
    return toLowerAscii(extension);
}

std::string normalizeOrigin(std::string_view url) {
    size_t start = 0;
    size_t end = url.size();
    while (start < end && url[start] == ' ') {
        ++start;
    }
    while (end > start && url[end - 1u] == ' ') {
        --end;
    }
    const std::string_view sv = url.substr(start, end - start);

    const size_t schemeEnd = sv.find("://");
    if (schemeEnd == std::string_view::npos || schemeEnd == 0) {
        return "local://default";
    }
    const std::string_view rawScheme = sv.substr(0, schemeEnd);
    if (!isValidSchemeSyntax(rawScheme)) {
        return "local://default";
    }
    const std::string scheme = toLowerAscii(rawScheme);

    const std::string_view afterScheme = sv.substr(schemeEnd + 3u);
    const size_t authEnd = afterScheme.find_first_of("/?#");
    std::string_view authority =
        (authEnd == std::string_view::npos) ? afterScheme : afterScheme.substr(0, authEnd);

    // Strip any userinfo before '@'
    if (const size_t at = authority.rfind('@'); at != std::string_view::npos) {
        authority = authority.substr(at + 1u);
    }
    if (authority.empty()) {
        return "local://default";
    }

    std::string_view host;
    std::string_view port;

    if (authority.front() == '[') {
        const size_t closeBracket = authority.find(']');
        if (closeBracket == std::string_view::npos) {
            return "local://default";
        }
        host = authority.substr(0, closeBracket + 1u);
        if (closeBracket + 1u < authority.size() && authority[closeBracket + 1u] == ':') {
            port = authority.substr(closeBracket + 2u);
        }
    } else {
        const size_t colon = authority.rfind(':');
        if (colon != std::string_view::npos) {
            host = authority.substr(0, colon);
            port = authority.substr(colon + 1u);
        } else {
            host = authority;
        }
    }

    if (host.empty()) {
        return "local://default";
    }

    std::string origin = scheme + "://" + toLowerAscii(host);
    // Normalize default ports for http (:80) and https (:443)
    const bool isDefaultPort =
        port.empty()
        || (scheme == "http" && port == "80")
        || (scheme == "https" && port == "443");
    if (!isDefaultPort) {
        origin += ':';
        origin.append(port);
    }
    return origin;
}

std::string sha256Hex(std::string_view input) {
    static constexpr std::array<uint32_t, 64> kK = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };

    std::array<uint32_t, 8> h = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };

    auto processBlock = [&](const uint8_t block[64]) {
        uint32_t w[64]{};
        for (size_t i = 0; i < 16u; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4u]) << 24u)
                | (static_cast<uint32_t>(block[i * 4u + 1u]) << 16u)
                | (static_cast<uint32_t>(block[i * 4u + 2u]) << 8u)
                | static_cast<uint32_t>(block[i * 4u + 3u]);
        }
        for (size_t i = 16u; i < 64u; ++i) {
            const uint32_t s0 = rotr32(w[i - 15u], 7u) ^ rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
            const uint32_t s1 = rotr32(w[i - 2u], 17u) ^ rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
            w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
        }

        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];

        for (size_t i = 0; i < 64u; ++i) {
            const uint32_t S1 = rotr32(e, 6u) ^ rotr32(e, 11u) ^ rotr32(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = hh + S1 + ch + kK[i] + w[i];
            const uint32_t S0 = rotr32(a, 2u) ^ rotr32(a, 13u) ^ rotr32(a, 22u);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = S0 + maj;

            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    };

    const auto* data = reinterpret_cast<const uint8_t*>(input.data());
    const size_t totalLen = input.size();
    size_t offset = 0;
    while (offset + 64u <= totalLen) {
        processBlock(data + offset);
        offset += 64u;
    }

    uint8_t tail[128]{};
    const size_t rem = totalLen - offset;
    if (rem > 0) {
        std::memcpy(tail, data + offset, rem);
    }
    tail[rem] = 0x80u;

    const size_t paddedLen = (rem + 1u + 8u <= 64u) ? 64u : 128u;
    const uint64_t bitLen = static_cast<uint64_t>(totalLen) * 8ULL;
    for (size_t i = 0; i < 8u; ++i) {
        tail[paddedLen - 1u - i] = static_cast<uint8_t>((bitLen >> (i * 8u)) & 0xFFu);
    }
    processBlock(tail);
    if (paddedLen == 128u) {
        processBlock(tail + 64u);
    }

    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64u);
    for (uint32_t word : h) {
        for (int shift = 28; shift >= 0; shift -= 4) {
            out.push_back(kHex[(word >> static_cast<unsigned>(shift)) & 0xFu]);
        }
    }
    return out;
}

} // namespace fyre::bridge
