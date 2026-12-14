#include "fyre/bridge/lifecycle_store.hpp"

#include "fyre/bridge/bridge.hpp"
#include "fyre/bridge/url_sanitizer.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>
#include <utility>

namespace fyre::bridge {

namespace {

uint64_t nowEpochMs() noexcept {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

void emitDiag(const LifecycleDiagnosticFn& cb, std::string_view code, std::string_view msg) {
    if (cb) {
        cb(code, msg);
    }
}

std::string jsonEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2u);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (c < 0x20u) {
                char buf[7];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

// Minimal strict JSON reader tailored for our schemaVersion=1 per-origin cache envelope.
class SimpleJsonReader {
public:
    explicit SimpleJsonReader(std::string_view s) noexcept : m_s(s) {}

    void skipWs() noexcept {
        while (m_pos < m_s.size()) {
            const char c = m_s[m_pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++m_pos;
            } else {
                break;
            }
        }
    }

    bool consume(char expected) noexcept {
        skipWs();
        if (m_pos < m_s.size() && m_s[m_pos] == expected) {
            ++m_pos;
            return true;
        }
        return false;
    }

    char peek() noexcept {
        skipWs();
        return m_pos < m_s.size() ? m_s[m_pos] : '\0';
    }

    bool readUint64(uint64_t& out) noexcept {
        skipWs();
        if (m_pos >= m_s.size() || m_s[m_pos] < '0' || m_s[m_pos] > '9') {
            return false;
        }
        uint64_t v = 0;
        while (m_pos < m_s.size() && m_s[m_pos] >= '0' && m_s[m_pos] <= '9') {
            const uint64_t d = static_cast<uint64_t>(m_s[m_pos] - '0');
            if (v > (std::numeric_limits<uint64_t>::max() - d) / 10ULL) {
                return false;
            }
            v = v * 10ULL + d;
            ++m_pos;
        }
        out = v;
        return true;
    }

    bool readString(std::string& out) {
        if (!consume('"')) {
            return false;
        }
        out.clear();
        while (m_pos < m_s.size()) {
            const char c = m_s[m_pos++];
            if (c == '"') {
                return true;
            }
            if (c == '\\') {
                if (m_pos >= m_s.size()) {
                    return false;
                }
                const char esc = m_s[m_pos++];
                switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'u': {
                    if (m_pos + 4u > m_s.size()) {
                        return false;
                    }
                    uint32_t cp = 0;
                    for (size_t i = 0; i < 4u; ++i) {
                        const char h = m_s[m_pos++];
                        cp <<= 4u;
                        if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(10 + h - 'a');
                        else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(10 + h - 'A');
                        else return false;
                    }
                    if (cp < 0x80u) {
                        out.push_back(static_cast<char>(cp));
                    } else if (cp < 0x800u) {
                        out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
                        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                    } else {
                        out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
                        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
                        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                    }
                    break;
                }
                default:
                    return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool skipValue(int depth = 0) {
        if (depth > 32) {
            return false;
        }
        const char ch = peek();
        if (ch == '"') {
            std::string tmp;
            return readString(tmp);
        }
        if (ch == '{') {
            ++m_pos;
            if (consume('}')) return true;
            while (true) {
                std::string k;
                if (!readString(k) || !consume(':') || !skipValue(depth + 1)) return false;
                if (consume('}')) return true;
                if (!consume(',')) return false;
            }
        }
        if (ch == '[') {
            ++m_pos;
            if (consume(']')) return true;
            while (true) {
                if (!skipValue(depth + 1)) return false;
                if (consume(']')) return true;
                if (!consume(',')) return false;
            }
        }
        if (m_s.substr(m_pos).starts_with("true")) { m_pos += 4u; return true; }
        if (m_s.substr(m_pos).starts_with("false")) { m_pos += 5u; return true; }
        if (m_s.substr(m_pos).starts_with("null")) { m_pos += 4u; return true; }
        if (ch == '-' || (ch >= '0' && ch <= '9')) {
            if (m_s[m_pos] == '-') ++m_pos;
            bool any = false;
            while (m_pos < m_s.size() && ((m_s[m_pos] >= '0' && m_s[m_pos] <= '9')
                || m_s[m_pos] == '.' || m_s[m_pos] == 'e' || m_s[m_pos] == 'E'
                || m_s[m_pos] == '+' || m_s[m_pos] == '-')) {
                any = true;
                ++m_pos;
            }
            return any;
        }
        return false;
    }

    bool atEnd() noexcept {
        skipWs();
        return m_pos == m_s.size();
    }

private:
    std::string_view m_s;
    size_t m_pos = 0;
};

} // namespace

LifecycleTemplateStore::LifecycleTemplateStore(
    std::filesystem::path cacheDir,
    LifecycleDiagnosticFn onDiagnostic)
    : m_cacheDir(std::move(cacheDir)), m_onDiagnostic(std::move(onDiagnostic)) {}

void LifecycleTemplateStore::setCacheDirectory(std::filesystem::path cacheDir) {
    std::lock_guard lock(m_mutex);
    m_cacheDir = std::move(cacheDir);
}

std::filesystem::path LifecycleTemplateStore::cacheDirectory() const {
    std::lock_guard lock(m_mutex);
    return m_cacheDir;
}

void LifecycleTemplateStore::setDiagnosticCallback(LifecycleDiagnosticFn onDiagnostic) {
    std::lock_guard lock(m_mutex);
    m_onDiagnostic = std::move(onDiagnostic);
}

std::string_view LifecycleTemplateStore::kindToKey(LifecycleKind kind) noexcept {
    switch (kind) {
    case LifecycleKind::Launch: return "launch";
    case LifecycleKind::Connecting: return "connecting";
    case LifecycleKind::Disconnected: return "disconnected";
    case LifecycleKind::Error: return "error";
    }
    return "error";
}

std::optional<LifecycleKind> LifecycleTemplateStore::kindFromKey(std::string_view key) noexcept {
    if (key == "launch") return LifecycleKind::Launch;
    if (key == "connecting") return LifecycleKind::Connecting;
    if (key == "disconnected") return LifecycleKind::Disconnected;
    if (key == "error") return LifecycleKind::Error;
    return std::nullopt;
}

std::string_view LifecycleTemplateStore::presentationToString(LifecyclePresentation pres) noexcept {
    switch (pres) {
    case LifecyclePresentation::Automatic: return "automatic";
    case LifecyclePresentation::Overlay: return "overlay";
    case LifecyclePresentation::Replace: return "replace";
    }
    return "automatic";
}

LifecyclePresentation LifecycleTemplateStore::presentationFromString(std::string_view raw) noexcept {
    if (raw == "overlay") return LifecyclePresentation::Overlay;
    if (raw == "replace") return LifecyclePresentation::Replace;
    return LifecyclePresentation::Automatic;
}

ResolvedLifecycleTemplate LifecycleTemplateStore::builtInTemplate(LifecycleKind kind) {
    ResolvedLifecycleTemplate out;
    out.kind = kind;
    out.presentation = LifecyclePresentation::Automatic;
    out.tier = LifecycleTier::BuiltIn;
    switch (kind) {
    case LifecycleKind::Launch:
        out.vmlMarkup = "<VStack><Text>Starting application...</Text></VStack>";
        break;
    case LifecycleKind::Connecting:
        out.vmlMarkup = "<VStack><Text>Connecting...</Text></VStack>";
        break;
    case LifecycleKind::Disconnected:
        out.vmlMarkup = "<VStack><Text>You are offline.</Text><Button action=\"retry\">Retry</Button></VStack>";
        break;
    case LifecycleKind::Error:
        out.vmlMarkup = "<VStack><Text context=\"errorMessage\">Unable to load page.</Text><Button action=\"retry\">Retry</Button></VStack>";
        break;
    }
    NodeId nextId = 1;
    out.rootNode = parseVmlRaw(out.vmlMarkup, nextId);
    return out;
}

std::filesystem::path LifecycleTemplateStore::diskPathForOrigin(std::string_view urlOrOrigin) const {
    std::lock_guard lock(m_mutex);
    if (m_cacheDir.empty()) {
        return {};
    }
    const std::string origin = normalizeOrigin(urlOrOrigin);
    return m_cacheDir / (sha256Hex(origin) + ".json");
}

size_t LifecycleTemplateStore::cachedOriginCount() const {
    std::lock_guard lock(m_mutex);
    return m_tier2Cache.size();
}

void LifecycleTemplateStore::touchOriginLruLocked(const std::string& origin) {
    m_tier2Lru.remove(origin);
    m_tier2Lru.push_front(origin);
}

void LifecycleTemplateStore::evictExcessOriginsLocked(
    std::vector<std::filesystem::path>& outFilesToDelete) {
    while (m_tier2Lru.size() > kMaxCachedOrigins) {
        const std::string oldest = m_tier2Lru.back();
        m_tier2Lru.pop_back();
        m_tier2Cache.erase(oldest);
        if (!m_cacheDir.empty()) {
            outFilesToDelete.push_back(m_cacheDir / (sha256Hex(oldest) + ".json"));
        }
    }
}

size_t LifecycleTemplateStore::ingestRemoteVml(
    std::string_view urlOrOrigin,
    std::string_view rawVml,
    bool persistToDisk) {
    NodeId nextId = 1;
    auto env = parseVmlEnvelope(rawVml, nextId);
    if (!env.has_value() || env->lifecycleTemplates.empty()) {
        // Non-destructive merge rule: document without lifecycle templates preserves prior cache!
        return 0;
    }
    ingestParsedTemplates(urlOrOrigin, env->lifecycleTemplates, persistToDisk);
    return env->lifecycleTemplates.size();
}

void LifecycleTemplateStore::ingestParsedTemplates(
    std::string_view urlOrOrigin,
    const std::vector<VmlLifecycleTemplate>& templates,
    bool persistToDisk) {
    if (templates.empty()) {
        // Non-destructive merge rule (SPEC.md §9.3).
        return;
    }

    const std::string origin = normalizeOrigin(urlOrOrigin);
    const uint64_t ts = nowEpochMs();

    // Serialize VML outside mutex so C ABI calls never execute under m_mutex.
    std::vector<std::pair<uint8_t, StoredTemplate>> prepared;
    prepared.reserve(templates.size());
    for (const auto& tmpl : templates) {
        StoredTemplate st;
        st.presentation = tmpl.presentation;
        st.parsedNode = tmpl.node.cloneIterative();
        if (auto xml = serializeVml(tmpl.node)) {
            st.vmlMarkup = std::move(*xml);
        }
        prepared.emplace_back(static_cast<uint8_t>(tmpl.kind), std::move(st));
    }

    std::filesystem::path persistPath;
    OriginBucket bucketCopy;
    LifecycleDiagnosticFn diagCopy;
    std::vector<std::filesystem::path> filesToDelete;

    {
        std::lock_guard lock(m_mutex);
        diagCopy = m_onDiagnostic;

        // Tier 1: Strictly origin-keyed live head map (non-destructive merge per kind).
        auto& liveBucket = m_tier1Live[origin];
        liveBucket.origin = origin;
        liveBucket.updatedAtMs = ts;
        for (const auto& [k, st] : prepared) {
            StoredTemplate copy;
            copy.presentation = st.presentation;
            copy.vmlMarkup = st.vmlMarkup;
            if (st.parsedNode.has_value()) {
                copy.parsedNode = st.parsedNode->cloneIterative();
            }
            liveBucket.templates.insert_or_assign(k, std::move(copy));
        }

        // Tier 2: Strictly origin-keyed 32-origin LRU cache (non-destructive merge).
        auto& diskBucket = m_tier2Cache[origin];
        diskBucket.origin = origin;
        diskBucket.updatedAtMs = ts;
        for (auto& [k, st] : prepared) {
            diskBucket.templates.insert_or_assign(k, std::move(st));
        }
        diskBucket.dirty = true;
        touchOriginLruLocked(origin);
        evictExcessOriginsLocked(filesToDelete);

        if (persistToDisk && !m_cacheDir.empty()) {
            persistPath = m_cacheDir / (sha256Hex(origin) + ".json");
            bucketCopy.origin = diskBucket.origin;
            bucketCopy.updatedAtMs = diskBucket.updatedAtMs;
            for (const auto& [k, st] : diskBucket.templates) {
                StoredTemplate copy;
                copy.presentation = st.presentation;
                copy.vmlMarkup = st.vmlMarkup;
                bucketCopy.templates.emplace(k, std::move(copy));
            }
            diskBucket.dirty = false;
        }
    }

    // Perform filesystem writes/deletions outside mutex.
    for (const auto& delPath : filesToDelete) {
        std::error_code ec;
        std::filesystem::remove(delPath, ec);
    }
    if (!persistPath.empty()) {
        (void)persistBucketToFile(persistPath, bucketCopy, diagCopy);
    }
}

bool LifecycleTemplateStore::registerBundledVml(std::string_view rawVml) {
    NodeId nextId = 1;
    auto env = parseVmlEnvelope(rawVml, nextId);
    if (!env.has_value() || env->lifecycleTemplates.empty()) {
        return false;
    }

    std::unordered_map<uint8_t, StoredTemplate> parsed;
    for (const auto& tmpl : env->lifecycleTemplates) {
        StoredTemplate st;
        st.presentation = tmpl.presentation;
        st.parsedNode = tmpl.node.cloneIterative();
        if (auto xml = serializeVml(tmpl.node)) {
            st.vmlMarkup = std::move(*xml);
        }
        parsed.insert_or_assign(static_cast<uint8_t>(tmpl.kind), std::move(st));
    }

    std::lock_guard lock(m_mutex);
    for (auto& [k, st] : parsed) {
        m_tier3Bundled.insert_or_assign(k, std::move(st));
    }
    return true;
}

void LifecycleTemplateStore::clearBundledTemplates() {
    std::lock_guard lock(m_mutex);
    m_tier3Bundled.clear();
}

ResolvedLifecycleTemplate LifecycleTemplateStore::resolve(
    LifecycleKind kind,
    std::string_view urlOrOrigin) {
    const std::string origin = normalizeOrigin(urlOrOrigin);
    const uint8_t kindKey = static_cast<uint8_t>(kind);

    std::filesystem::path diskPath;
    LifecycleDiagnosticFn diagCopy;

    {
        std::lock_guard lock(m_mutex);
        diagCopy = m_onDiagnostic;

        // Tier 1: Live remote <head> strictly for `origin`.
        if (auto oit = m_tier1Live.find(origin); oit != m_tier1Live.end()) {
            if (auto tit = oit->second.templates.find(kindKey); tit != oit->second.templates.end()) {
                ResolvedLifecycleTemplate res;
                res.kind = kind;
                res.presentation = tit->second.presentation;
                res.tier = LifecycleTier::LiveRemoteHead;
                res.vmlMarkup = tit->second.vmlMarkup;
                if (tit->second.parsedNode.has_value()) {
                    res.rootNode = tit->second.parsedNode->cloneIterative();
                }
                return res;
            }
        }

        // Tier 2 (in-memory mirror): Persisted remote <head> strictly for `origin`.
        if (auto oit = m_tier2Cache.find(origin); oit != m_tier2Cache.end()) {
            touchOriginLruLocked(origin);
            if (auto tit = oit->second.templates.find(kindKey); tit != oit->second.templates.end()) {
                ResolvedLifecycleTemplate res;
                res.kind = kind;
                res.presentation = tit->second.presentation;
                res.tier = LifecycleTier::PersistedRemoteHead;
                res.vmlMarkup = tit->second.vmlMarkup;
                if (tit->second.parsedNode.has_value()) {
                    res.rootNode = tit->second.parsedNode->cloneIterative();
                }
                return res;
            }
        } else if (!m_cacheDir.empty()) {
            diskPath = m_cacheDir / (sha256Hex(origin) + ".json");
        }
    }

    // Tier 2 (cold disk load outside lock if not yet in memory LRU).
    if (!diskPath.empty()) {
        std::error_code ec;
        if (std::filesystem::exists(diskPath, ec)) {
            if (auto loaded = loadBucketFromFile(diskPath, origin, diagCopy)) {
                std::vector<std::filesystem::path> filesToDelete;
                std::optional<ResolvedLifecycleTemplate> found;
                {
                    std::lock_guard lock(m_mutex);
                    if (auto tit = loaded->templates.find(kindKey); tit != loaded->templates.end()) {
                        ResolvedLifecycleTemplate res;
                        res.kind = kind;
                        res.presentation = tit->second.presentation;
                        res.tier = LifecycleTier::PersistedRemoteHead;
                        res.vmlMarkup = tit->second.vmlMarkup;
                        if (tit->second.parsedNode.has_value()) {
                            res.rootNode = tit->second.parsedNode->cloneIterative();
                        }
                        found = std::move(res);
                    }
                    m_tier2Cache.insert_or_assign(origin, std::move(*loaded));
                    touchOriginLruLocked(origin);
                    evictExcessOriginsLocked(filesToDelete);
                }
                for (const auto& delPath : filesToDelete) {
                    std::filesystem::remove(delPath, ec);
                }
                if (found.has_value()) {
                    return std::move(*found);
                }
            }
        }
    }

    // Tier 3: App-bundled templates.
    {
        std::lock_guard lock(m_mutex);
        if (auto bit = m_tier3Bundled.find(kindKey); bit != m_tier3Bundled.end()) {
            ResolvedLifecycleTemplate res;
            res.kind = kind;
            res.presentation = bit->second.presentation;
            res.tier = LifecycleTier::Bundled;
            res.vmlMarkup = bit->second.vmlMarkup;
            if (bit->second.parsedNode.has_value()) {
                res.rootNode = bit->second.parsedNode->cloneIterative();
            }
            return res;
        }
    }

    // Tier 4: Built-in minimal fallback.
    return builtInTemplate(kind);
}

void LifecycleTemplateStore::clearLiveTemplates(std::string_view urlOrOrigin) {
    std::lock_guard lock(m_mutex);
    if (urlOrOrigin.empty()) {
        m_tier1Live.clear();
    } else {
        m_tier1Live.erase(normalizeOrigin(urlOrOrigin));
    }
}

void LifecycleTemplateStore::flushToDisk() {
    std::vector<std::pair<std::filesystem::path, OriginBucket>> toWrite;
    LifecycleDiagnosticFn diagCopy;

    {
        std::lock_guard lock(m_mutex);
        if (m_cacheDir.empty()) {
            return;
        }
        diagCopy = m_onDiagnostic;
        for (auto& [origin, bucket] : m_tier2Cache) {
            if (!bucket.dirty) {
                continue;
            }
            OriginBucket snap;
            snap.origin = bucket.origin;
            snap.updatedAtMs = bucket.updatedAtMs;
            for (const auto& [k, st] : bucket.templates) {
                StoredTemplate copy;
                copy.presentation = st.presentation;
                copy.vmlMarkup = st.vmlMarkup;
                snap.templates.emplace(k, std::move(copy));
            }
            bucket.dirty = false;
            toWrite.emplace_back(m_cacheDir / (sha256Hex(origin) + ".json"), std::move(snap));
        }
    }

    for (const auto& [path, bucket] : toWrite) {
        (void)persistBucketToFile(path, bucket, diagCopy);
    }
}

bool LifecycleTemplateStore::persistBucketToFile(
    const std::filesystem::path& path,
    const OriginBucket& bucket,
    const LifecycleDiagnosticFn& diag) const {
    std::ostringstream oss;
    oss << "{\"schemaVersion\":" << kSchemaVersion
        << ",\"origin\":" << jsonEscape(bucket.origin)
        << ",\"updatedAt\":" << bucket.updatedAtMs
        << ",\"templates\":{";

    bool first = true;
    for (uint8_t k = 0; k <= static_cast<uint8_t>(LifecycleKind::Error); ++k) {
        const auto it = bucket.templates.find(k);
        if (it == bucket.templates.end()) {
            continue;
        }
        if (!first) {
            oss << ',';
        }
        first = false;
        const auto kind = static_cast<LifecycleKind>(k);
        oss << jsonEscape(kindToKey(kind))
            << ":{\"presentation\":" << jsonEscape(presentationToString(it->second.presentation))
            << ",\"vml\":" << jsonEscape(it->second.vmlMarkup)
            << '}';
    }
    oss << "}}";

    const std::string payload = oss.str();
    if (payload.size() > kMaxBytesPerOrigin) {
        emitDiag(diag, "FYRE-LIFECYCLE-001", "Origin lifecycle cache exceeds 128 KiB budget");
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        emitDiag(diag, "FYRE-LIFECYCLE-001", "Failed to create lifecycle cache directory");
        return false;
    }

    const std::filesystem::path tmpPath = path.string() + ".tmp";
    {
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            emitDiag(diag, "FYRE-LIFECYCLE-001", "Failed to open lifecycle cache temp file");
            return false;
        }
        ofs.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        ofs.flush();
        if (!ofs) {
            emitDiag(diag, "FYRE-LIFECYCLE-001", "Failed to write lifecycle cache temp file");
            std::filesystem::remove(tmpPath, ec);
            return false;
        }
    }

    std::filesystem::rename(tmpPath, path, ec);
    if (ec) {
        std::filesystem::remove(tmpPath, ec);
        emitDiag(diag, "FYRE-LIFECYCLE-001", "Failed to atomically commit lifecycle cache file");
        return false;
    }
    return true;
}

std::optional<LifecycleTemplateStore::OriginBucket> LifecycleTemplateStore::loadBucketFromFile(
    const std::filesystem::path& path,
    const std::string& expectedOrigin,
    const LifecycleDiagnosticFn& diag) const {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec || sz == 0 || sz > kMaxBytesPerOrigin) {
        emitDiag(diag, "FYRE-LIFECYCLE-001", "Discarded oversized or unreadable lifecycle cache file");
        std::filesystem::remove(path, ec);
        return std::nullopt;
    }

    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        emitDiag(diag, "FYRE-LIFECYCLE-001", "Failed to open lifecycle cache file");
        return std::nullopt;
    }
    std::string content(static_cast<size_t>(sz), '\0');
    ifs.read(content.data(), static_cast<std::streamsize>(sz));
    if (!ifs) {
        emitDiag(diag, "FYRE-LIFECYCLE-001", "Failed to read lifecycle cache file");
        return std::nullopt;
    }

    SimpleJsonReader reader(content);
    if (!reader.consume('{')) {
        emitDiag(diag, "FYRE-LIFECYCLE-001", "Corrupt lifecycle cache JSON");
        std::filesystem::remove(path, ec);
        return std::nullopt;
    }

    uint64_t schemaVersion = 0;
    bool hasSchema = false;
    std::string origin;
    uint64_t updatedAt = 0;
    OriginBucket bucket;

    if (!reader.consume('}')) {
        while (true) {
            std::string key;
            if (!reader.readString(key) || !reader.consume(':')) {
                emitDiag(diag, "FYRE-LIFECYCLE-001", "Corrupt lifecycle cache JSON field");
                std::filesystem::remove(path, ec);
                return std::nullopt;
            }
            if (key == "schemaVersion") {
                if (!reader.readUint64(schemaVersion)) {
                    emitDiag(diag, "FYRE-LIFECYCLE-001", "Invalid schemaVersion in lifecycle cache");
                    std::filesystem::remove(path, ec);
                    return std::nullopt;
                }
                hasSchema = true;
            } else if (key == "origin") {
                if (!reader.readString(origin)) {
                    emitDiag(diag, "FYRE-LIFECYCLE-001", "Invalid origin in lifecycle cache");
                    std::filesystem::remove(path, ec);
                    return std::nullopt;
                }
            } else if (key == "updatedAt") {
                if (!reader.readUint64(updatedAt)) {
                    emitDiag(diag, "FYRE-LIFECYCLE-001", "Invalid updatedAt in lifecycle cache");
                    std::filesystem::remove(path, ec);
                    return std::nullopt;
                }
            } else if (key == "templates") {
                if (!reader.consume('{')) {
                    emitDiag(diag, "FYRE-LIFECYCLE-001", "Invalid templates object in lifecycle cache");
                    std::filesystem::remove(path, ec);
                    return std::nullopt;
                }
                if (!reader.consume('}')) {
                    while (true) {
                        std::string kindStr;
                        if (!reader.readString(kindStr) || !reader.consume(':') || !reader.consume('{')) {
                            emitDiag(diag, "FYRE-LIFECYCLE-001", "Invalid template entry in lifecycle cache");
                            std::filesystem::remove(path, ec);
                            return std::nullopt;
                        }
                        std::string presStr;
                        std::string vml;
                        if (!reader.consume('}')) {
                            while (true) {
                                std::string fkey;
                                if (!reader.readString(fkey) || !reader.consume(':')) {
                                    emitDiag(diag, "FYRE-LIFECYCLE-001", "Corrupt template field");
                                    std::filesystem::remove(path, ec);
                                    return std::nullopt;
                                }
                                if (fkey == "presentation") {
                                    if (!reader.readString(presStr)) {
                                        emitDiag(diag, "FYRE-LIFECYCLE-001", "Invalid presentation field");
                                        std::filesystem::remove(path, ec);
                                        return std::nullopt;
                                    }
                                } else if (fkey == "vml") {
                                    if (!reader.readString(vml)) {
                                        emitDiag(diag, "FYRE-LIFECYCLE-001", "Invalid vml field");
                                        std::filesystem::remove(path, ec);
                                        return std::nullopt;
                                    }
                                } else if (!reader.skipValue()) {
                                    emitDiag(diag, "FYRE-LIFECYCLE-001", "Corrupt extra template field");
                                    std::filesystem::remove(path, ec);
                                    return std::nullopt;
                                }
                                if (reader.consume('}')) break;
                                if (!reader.consume(',')) {
                                    emitDiag(diag, "FYRE-LIFECYCLE-001", "Malformed template object");
                                    std::filesystem::remove(path, ec);
                                    return std::nullopt;
                                }
                            }
                        }
                        if (const auto kindOpt = kindFromKey(kindStr); kindOpt.has_value() && !vml.empty()) {
                            NodeId nextId = 1;
                            if (auto parsedNode = parseVmlRaw(vml, nextId)) {
                                StoredTemplate st;
                                st.presentation = presentationFromString(presStr);
                                st.vmlMarkup = std::move(vml);
                                st.parsedNode = std::move(*parsedNode);
                                bucket.templates.emplace(static_cast<uint8_t>(*kindOpt), std::move(st));
                            }
                        }
                        if (reader.consume('}')) break;
                        if (!reader.consume(',')) {
                            emitDiag(diag, "FYRE-LIFECYCLE-001", "Malformed templates map");
                            std::filesystem::remove(path, ec);
                            return std::nullopt;
                        }
                    }
                }
            } else if (!reader.skipValue()) {
                emitDiag(diag, "FYRE-LIFECYCLE-001", "Corrupt extra JSON field");
                std::filesystem::remove(path, ec);
                return std::nullopt;
            }
            if (reader.consume('}')) break;
            if (!reader.consume(',')) {
                emitDiag(diag, "FYRE-LIFECYCLE-001", "Malformed top-level cache JSON");
                std::filesystem::remove(path, ec);
                return std::nullopt;
            }
        }
    }

    if (!reader.atEnd() || !hasSchema || schemaVersion != kSchemaVersion || origin != expectedOrigin) {
        emitDiag(diag, "FYRE-LIFECYCLE-001", "Lifecycle cache schema or origin mismatch");
        std::filesystem::remove(path, ec);
        return std::nullopt;
    }

    bucket.origin = std::move(origin);
    bucket.updatedAtMs = updatedAt;
    bucket.dirty = false;
    return bucket;
}

std::string LifecycleTemplateStore::resolveContextText(
    std::string_view contextAttr,
    std::string_view fallbackText,
    const LifecycleContextValues& values) {
    if (contextAttr == "errorMessage") {
        if (values.errorMessage.has_value() && !values.errorMessage->empty()) {
            return *values.errorMessage;
        }
    } else if (contextAttr == "statusCode") {
        if (values.statusCode.has_value()) {
            return std::to_string(*values.statusCode);
        }
    } else if (contextAttr == "failedURL") {
        if (values.failedUrl.has_value() && !values.failedUrl->empty()) {
            return *values.failedUrl;
        }
    }
    return std::string(fallbackText);
}

} // namespace fyre::bridge
