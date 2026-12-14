#pragma once

#include "fyre/bridge/event_queue.hpp"
#include "fyre/bridge/geometry.hpp"
#include "fyre/bridge/types.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fyre::bridge {

namespace detail {
struct MockHostCallbackState;
struct MockHostHandleBox;
} // namespace detail

// Delegate interface receiving all 7 normative Host Events (crane_mock_event_kind 1..7).
class FyreEngineHostDelegate {
public:
    virtual ~FyreEngineHostDelegate() = default;

    virtual void onRenderCommit(const RenderCommit& commit) = 0;
    virtual void onNavigationEvent(const NavigationEvent& event) = 0;
    virtual void onDialogRequest(const DialogRequest& request) = 0;
    virtual void onConsoleMessage(const ConsoleMessage& message) = 0;
    virtual void onNavigationFailure(const NavigationFailure& failure) = 0;
    virtual void onConnectionStateChanged(TabId tabId, const ConnectionState& state) = 0;
    virtual void onFontFace(TabId tabId, const FontFacePayload& fontFace) = 0;
};

using SupportsProbeFn = std::function<bool(std::string_view modifierStatement)>;
using DynamicRouteFn = std::function<std::string(
    std::string_view url,
    std::string_view acceptHeader,
    const ClientProfile& parsedProfile)>;
using InputHookFn = std::function<void(TabId tabId, const InputEvent& event)>;
using DialogHookFn = std::function<void(uint64_t requestId, const DialogResponse& response)>;
using ProfileHookFn = std::function<void(const ClientProfile& profile)>;
using CapabilityInvokeFn = std::function<std::string(
    std::string_view capabilityId,
    std::string_view method,
    std::string_view payloadJson)>;
using NativeFunctionInvokeFn = std::function<std::string(
    TabId tabId,
    NodeId nodeId,
    std::string_view functionName,
    std::string_view argumentJson)>;

// Abstract Layer-1 Engine Host Contract (SPEC.md §4.1).
// Swapping crane-mock for real Crane implements this interface with zero Layer-2 changes.
class FyreEngineHost {
public:
    virtual ~FyreEngineHost() = default;

    virtual Status start() = 0;
    virtual void shutdown() = 0;
    virtual void setDelegate(FyreEngineHostDelegate* delegate) = 0;
    virtual void setEventQueue(std::shared_ptr<HostEventQueue> queue) = 0;

    virtual Status createTab(std::string_view initialUrl, TabId& outTabId) = 0;
    virtual void closeTab(TabId tabId) = 0;
    virtual void navigate(TabId tabId, std::string_view url) = 0;
    virtual void reload(TabId tabId) = 0;
    virtual void goHistory(TabId tabId, int64_t delta) = 0;
    virtual void requestResync(TabId tabId) = 0;

    virtual void dispatchInput(TabId tabId, const InputEvent& event) = 0;
    virtual void respondDialog(uint64_t requestId, const DialogResponse& response) = 0;

    virtual void setClientProfile(const ClientProfile& profile) = 0;
    virtual void setDialectCapabilities(const DialectCapabilities& caps, SupportsProbeFn probe = {}) = 0;
    virtual Status registerDialectManifest(const DialectManifest& manifest) = 0;

    virtual void setNetworkReachability(const ReachabilityState& state) = 0;
    virtual void setVisibility(TabId tabId, bool visible) = 0;
    virtual void setViewport(TabId tabId, const ViewportMetrics& metrics) = 0;
    virtual void setCssEnv(TabId tabId, const CSSEnv& env) = 0;
    virtual void setPreferences(const UserPreferences& prefs) = 0;

    virtual void notifyLayoutUpdated(TabId tabId) = 0;
    virtual void notifyMemoryPressure(uint8_t level) = 0;
    virtual void flushStorage() = 0;

    virtual void registerCapabilityId(std::string_view capabilityId) = 0;
    virtual void unregisterCapabilityId(std::string_view capabilityId) = 0;
    virtual void setCapabilityHook(CapabilityInvokeFn hook) = 0;
    virtual Status invokeCapability(
        std::string_view capabilityId,
        std::string_view method,
        std::string_view payloadJson,
        std::string& outResultJson) = 0;

    virtual void setNativeFunctionHook(NativeFunctionInvokeFn hook) = 0;
    virtual Status invokeNativeFunction(
        TabId tabId,
        NodeId nodeId,
        std::string_view functionName,
        std::string_view argumentJson,
        std::string& outResultJson) = 0;

    virtual Status startDevTools(const DevToolsOptions& options, DevToolsInfo& outInfo) = 0;
    virtual void stopDevTools() = 0;

    virtual std::shared_ptr<GeometrySnapshot> geometrySnapshot(TabId tabId) = 0;
};

// Thread-safe, exception-safe C++20 wrapper over `crane_mock_host_t` v0.3.0
// (mode 0 = LocalVML, mode 1 = Programmatic).
// - All extern "C" callback trampolines are `noexcept` and catch all exceptions.
// - Lifetime-refcounted native handle eliminates UAF races across concurrent shutdown.
// - Quiescence teardown clears all hooks before shutting down or destroying the native handle.
class CraneMockHost : public FyreEngineHost {
public:
    CraneMockHost(uint32_t mode, std::string_view dialect);
    ~CraneMockHost() override;

    CraneMockHost(const CraneMockHost&) = delete;
    CraneMockHost& operator=(const CraneMockHost&) = delete;

    // FyreEngineHost implementation
    Status start() override;
    void shutdown() override;
    void setDelegate(FyreEngineHostDelegate* delegate) override;
    void setEventQueue(std::shared_ptr<HostEventQueue> queue) override;
    [[nodiscard]] std::shared_ptr<HostEventQueue> eventQueue() const;

    Status createTab(std::string_view initialUrl, TabId& outTabId) override;
    void closeTab(TabId tabId) override;
    void navigate(TabId tabId, std::string_view url) override;
    void reload(TabId tabId) override;
    void goHistory(TabId tabId, int64_t delta) override;
    void requestResync(TabId tabId) override;

    void dispatchInput(TabId tabId, const InputEvent& event) override;
    void respondDialog(uint64_t requestId, const DialogResponse& response) override;

    void setClientProfile(const ClientProfile& profile) override;
    void setDialectCapabilities(const DialectCapabilities& caps, SupportsProbeFn probe = {}) override;
    Status registerDialectManifest(const DialectManifest& manifest) override;

    void setNetworkReachability(const ReachabilityState& state) override;
    void setVisibility(TabId tabId, bool visible) override;
    void setViewport(TabId tabId, const ViewportMetrics& metrics) override;
    void setCssEnv(TabId tabId, const CSSEnv& env) override;
    void setPreferences(const UserPreferences& prefs) override;

    void notifyLayoutUpdated(TabId tabId) override;
    void notifyMemoryPressure(uint8_t level) override;
    void flushStorage() override;

    void registerCapabilityId(std::string_view capabilityId) override;
    void unregisterCapabilityId(std::string_view capabilityId) override;
    void setCapabilityHook(CapabilityInvokeFn hook) override;
    Status invokeCapability(
        std::string_view capabilityId,
        std::string_view method,
        std::string_view payloadJson,
        std::string& outResultJson) override;

    void setNativeFunctionHook(NativeFunctionInvokeFn hook) override;
    Status invokeNativeFunction(
        TabId tabId,
        NodeId nodeId,
        std::string_view functionName,
        std::string_view argumentJson,
        std::string& outResultJson) override;

    Status startDevTools(const DevToolsOptions& options, DevToolsInfo& outInfo) override;
    void stopDevTools() override;

    std::shared_ptr<GeometrySnapshot> geometrySnapshot(TabId tabId) override;

    // Route & stylesheet registration
    Status registerRoute(std::string_view pathOrUrl, std::string_view vml, bool offlineCached = false);
    Status registerDynamicRoute(
        std::string_view pathOrUrl,
        DynamicRouteFn handler,
        bool offlineCached = false);
    Status registerFailingRoute(
        std::string_view pathOrUrl,
        std::optional<int32_t> statusCode,
        std::string_view message,
        bool isOffline = false);

    Status registerStylesheet(
        std::string_view pathOrUrl,
        std::string_view contentType,
        std::string_view body,
        bool offlineCached = false);
    Status registerFailingStylesheet(
        std::string_view pathOrUrl,
        int32_t statusCode,
        std::string_view message);
    void unregisterStylesheet(std::string_view pathOrUrl);

    // Observation hooks & offline simulation
    void setInputHook(InputHookFn hook);
    void setDialogHook(DialogHookFn hook);
    void setProfileHook(ProfileHookFn hook);

    void setSimulatedOffline(bool offline);
    [[nodiscard]] bool isSimulatedOffline() const;

    // Direct VML, op & event emission
    Status loadVml(
        TabId tabId,
        std::string_view url,
        std::string_view vml,
        std::optional<RenderCommit>* outCommit = nullptr);
    Status loadVmlEx(
        TabId tabId,
        std::string_view url,
        std::string_view vml,
        PresentationHint hint,
        std::optional<RenderCommit>* outCommit = nullptr);

    Status allocateNodeIds(TabId tabId, uint64_t count, NodeId& outBaseId);
    Status emitOps(
        TabId tabId,
        const std::vector<RenderOp>& ops,
        std::optional<uint64_t> explicitSequence = std::nullopt,
        std::optional<RenderCommit>* outCommit = nullptr);

    void emitCommit(const RenderCommit& commit);
    void emitNavigation(const NavigationEvent& event);
    void emitNavigationFailure(TabId tabId, const NavigationFailure& failure);
    void emitDialog(const DialogRequest& request);
    void emitConsole(ConsoleLevel level, std::string_view message);
    void emitFontFace(const FontFacePayload& fontFace);
    void simulateConnectionState(TabId tabId, const ConnectionState& state);

    // Raw manifest registration (useful for verifying invalid magic / malformed wire rejection)
    Status registerDialectManifestRaw(std::span<const uint8_t> wireBytes);

    // State Introspection Queries (all 15 CRANE_QUERY_* values)
    [[nodiscard]] std::optional<HostQuerySummary> querySummary() const;
    [[nodiscard]] std::vector<TabId> queryOpenTabs() const;
    [[nodiscard]] std::optional<SubtreeNode> queryTabTree(TabId tabId) const;
    [[nodiscard]] std::optional<TabHistory> queryTabHistory(TabId tabId) const;
    [[nodiscard]] std::string queryLastAcceptHeader(TabId tabId) const;
    [[nodiscard]] std::vector<RecordedInput> queryRecordedInputs() const;
    [[nodiscard]] std::vector<RecordedNavigation> queryRecordedNavs() const;
    [[nodiscard]] std::vector<RecordedDialog> queryRecordedDialogs() const;
    [[nodiscard]] std::vector<ClientProfile> queryRecordedProfiles() const;
    [[nodiscard]] std::vector<ReachabilityState> queryRecordedReachability() const;
    [[nodiscard]] std::vector<UserPreferences> queryRecordedPreferences() const;
    [[nodiscard]] std::vector<uint8_t> queryRecordedMemoryPressure() const;
    [[nodiscard]] std::vector<std::string> queryCapabilityIds() const;
    [[nodiscard]] std::optional<DialectManifest> queryDialectManifest() const;
    [[nodiscard]] std::optional<DevToolsInfo> queryDevToolsInfo() const;

private:
    [[nodiscard]] std::shared_ptr<detail::MockHostHandleBox> acquireHandle() const;
    void quiesceAndClearHooks(
        const std::shared_ptr<detail::MockHostHandleBox>& handle,
        bool permanentShutdown);

    mutable std::mutex m_handleMutex;
    std::shared_ptr<detail::MockHostHandleBox> m_handle;

    mutable std::mutex m_geometryMutex;
    std::unordered_map<TabId, std::shared_ptr<GeometrySnapshot>> m_geometries;
};

using CraneMockHostBase = CraneMockHost;

// Local VML 2.1 + VSS 1.1 Mock Host (CRANE_HOST_MODE_LOCAL_VML = 0)
class LocalVmlMockHost final : public CraneMockHost {
public:
    explicit LocalVmlMockHost(std::string_view dialect);
};

// Programmatic Mock Host (CRANE_HOST_MODE_PROGRAMMATIC = 1)
class ProgrammaticMockHost final : public CraneMockHost {
public:
    explicit ProgrammaticMockHost(std::string_view dialect);
};

} // namespace fyre::bridge
