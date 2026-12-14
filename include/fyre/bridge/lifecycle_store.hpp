#pragma once

#include "fyre/bridge/types.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fyre::bridge {

enum class LifecycleTier : uint8_t {
    LiveRemoteHead = 1,
    PersistedRemoteHead = 2,
    Bundled = 3,
    BuiltIn = 4,
};

struct ResolvedLifecycleTemplate {
    LifecycleKind kind = LifecycleKind::Launch;
    LifecyclePresentation presentation = LifecyclePresentation::Automatic;
    LifecycleTier tier = LifecycleTier::BuiltIn;
    std::string vmlMarkup;
    std::optional<SubtreeNode> rootNode;
};

struct LifecycleContextValues {
    std::optional<std::string> errorMessage;
    std::optional<int32_t> statusCode;
    std::optional<std::string> failedUrl;
};

using LifecycleDiagnosticFn = std::function<void(std::string_view code, std::string_view message)>;

// Strictly origin-keyed 4-Tier <head> Lifecycle Template Store (SPEC.md §9.3).
// - BOTH Tier 1 (live in-memory) AND Tier 2 (per-origin SHA-256 disk JSON cache) are strictly
//   partitioned by canonical origin (`scheme://host[:port]`, normalizing default ports 80/443).
// - Bounded 32-origin LRU eviction & 128 KiB per-origin disk budget (schemaVersion = 1).
// - Non-destructive merge: a page omitting lifecycle templates never wipes prior cached templates.
// - Corrupt/oversized cache files are discarded cleanly with FYRE-LIFECYCLE-001.
class LifecycleTemplateStore {
public:
    static constexpr uint32_t kSchemaVersion = 1;
    static constexpr size_t kMaxBytesPerOrigin = 128u * 1024u; // 131,072 bytes
    static constexpr size_t kMaxCachedOrigins = 32u;

    explicit LifecycleTemplateStore(
        std::filesystem::path cacheDir = {},
        LifecycleDiagnosticFn onDiagnostic = {});

    void setCacheDirectory(std::filesystem::path cacheDir);
    [[nodiscard]] std::filesystem::path cacheDirectory() const;
    void setDiagnosticCallback(LifecycleDiagnosticFn onDiagnostic);

    // Tier 1 + Tier 2 ingestion from remote VML document (delegates XML parsing to crane_vml_parse_ex).
    // Returns number of lifecycle templates extracted; non-destructive if 0.
    size_t ingestRemoteVml(std::string_view urlOrOrigin, std::string_view rawVml, bool persistToDisk = true);

    // Tier 1 + Tier 2 ingestion from already-parsed VmlLifecycleTemplate entries.
    void ingestParsedTemplates(
        std::string_view urlOrOrigin,
        const std::vector<VmlLifecycleTemplate>& templates,
        bool persistToDisk = true);

    // Tier 3: Register app-bundled VML containing <head> lifecycle templates.
    bool registerBundledVml(std::string_view rawVml);
    void clearBundledTemplates();

    // Resolves (kind, urlOrOrigin) strictly in priority order: Tier 1 -> Tier 2 -> Tier 3 -> Tier 4.
    [[nodiscard]] ResolvedLifecycleTemplate resolve(
        LifecycleKind kind,
        std::string_view urlOrOrigin);

    // Clear Tier 1 live-head templates (optionally for a single origin; leaves Tier 2 disk & Tier 3 intact).
    void clearLiveTemplates(std::string_view urlOrOrigin = {});

    // Flushes all dirty Tier 2 origin buckets to disk safely (atomic write-temp + rename).
    void flushToDisk();

    // Deterministic SHA-256 cache file path for canonical origin.
    [[nodiscard]] std::filesystem::path diskPathForOrigin(std::string_view urlOrOrigin) const;

    // Number of origins currently tracked in the Tier 2 LRU cache.
    [[nodiscard]] size_t cachedOriginCount() const;

    // Evaluates `<Text context="errorMessage|statusCode|failedURL">fallback</Text>`.
    [[nodiscard]] static std::string resolveContextText(
        std::string_view contextAttr,
        std::string_view fallbackText,
        const LifecycleContextValues& values);

    [[nodiscard]] static std::string_view kindToKey(LifecycleKind kind) noexcept;
    [[nodiscard]] static std::optional<LifecycleKind> kindFromKey(std::string_view key) noexcept;
    [[nodiscard]] static std::string_view presentationToString(LifecyclePresentation pres) noexcept;
    [[nodiscard]] static LifecyclePresentation presentationFromString(std::string_view raw) noexcept;
    [[nodiscard]] static ResolvedLifecycleTemplate builtInTemplate(LifecycleKind kind);

private:
    struct StoredTemplate {
        LifecyclePresentation presentation = LifecyclePresentation::Automatic;
        std::string vmlMarkup;
        std::optional<SubtreeNode> parsedNode;
    };

    struct OriginBucket {
        std::string origin;
        uint64_t updatedAtMs = 0;
        std::unordered_map<uint8_t, StoredTemplate> templates;
        bool dirty = false;
    };

    void touchOriginLruLocked(const std::string& origin);
    void evictExcessOriginsLocked(std::vector<std::filesystem::path>& outFilesToDelete);
    bool persistBucketToFile(
        const std::filesystem::path& path,
        const OriginBucket& bucket,
        const LifecycleDiagnosticFn& diag) const;
    std::optional<OriginBucket> loadBucketFromFile(
        const std::filesystem::path& path,
        const std::string& expectedOrigin,
        const LifecycleDiagnosticFn& diag) const;

    mutable std::mutex m_mutex;
    std::filesystem::path m_cacheDir;
    LifecycleDiagnosticFn m_onDiagnostic;

    // Tier 1: Strictly keyed by canonical origin (`scheme://host[:port]`).
    std::unordered_map<std::string, OriginBucket> m_tier1Live;

    // Tier 2: Bounded 32-origin LRU keyed by canonical origin + mirrored to disk.
    std::unordered_map<std::string, OriginBucket> m_tier2Cache;
    std::list<std::string> m_tier2Lru;

    // Tier 3: App-bundled templates (origin-independent fallback).
    std::unordered_map<uint8_t, StoredTemplate> m_tier3Bundled;
};

using FyreLifecycleTemplateStore = LifecycleTemplateStore;

} // namespace fyre::bridge
