#include "fyre/bridge/engine_host.hpp"

#include "crane_mock.h"
#include "fyre/bridge/wire_codec.hpp"

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <utility>

namespace fyre::bridge {

namespace {

thread_local int g_inCallbackDepth = 0;

struct CallbackDepthGuard {
    CallbackDepthGuard() noexcept { ++g_inCallbackDepth; }
    ~CallbackDepthGuard() noexcept { --g_inCallbackDepth; }
    CallbackDepthGuard(const CallbackDepthGuard&) = delete;
    CallbackDepthGuard& operator=(const CallbackDepthGuard&) = delete;
};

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

std::string_view fromCraneBytes(crane_bytes_t b) noexcept {
    if (b.ptr == nullptr || b.len == 0) {
        return {};
    }
    return {reinterpret_cast<const char*>(b.ptr), b.len};
}

crane_owned_bytes_t allocOwnedString(const std::string& s) noexcept {
    if (s.empty()) {
        return {nullptr, 0};
    }
    crane_owned_bytes_t out = crane_alloc_bytes(s.size());
    if (out.ptr != nullptr) {
        std::memcpy(out.ptr, s.data(), s.size());
    }
    return out;
}

} // namespace

namespace detail {

struct MockHostCallbackState {
    mutable std::mutex mutex;
    std::condition_variable idleCv;
    size_t activeCallbacks = 0;
    bool acceptingCallbacks = true;

    FyreEngineHostDelegate* delegate = nullptr;
    std::shared_ptr<HostEventQueue> eventQueue;
    CapabilityInvokeFn capabilityHook;
    NativeFunctionInvokeFn nativeFunctionHook;
    InputHookFn inputHook;
    DialogHookFn dialogHook;
    ProfileHookFn profileHook;

    struct ActiveGuard {
        MockHostCallbackState* state = nullptr;
        ~ActiveGuard() noexcept {
            if (state != nullptr) {
                std::lock_guard lock(state->mutex);
                if (state->activeCallbacks > 0) {
                    --state->activeCallbacks;
                }
                if (state->activeCallbacks == 0) {
                    state->idleCv.notify_all();
                }
            }
        }
    };

    void waitUntilIdleLocked(std::unique_lock<std::mutex>& lock) {
        if (g_inCallbackDepth == 0) {
            idleCv.wait(lock, [this] { return activeCallbacks == 0; });
        }
    }
};

struct MockHostHandleBox {
    // Declared BEFORE `raw` so `callbacks` always outlives `crane_mock_host_destroy(raw)`.
    std::shared_ptr<MockHostCallbackState> callbacks;
    crane_mock_host* raw = nullptr;

    MockHostHandleBox(std::shared_ptr<MockHostCallbackState> cb, crane_mock_host* h) noexcept
        : callbacks(std::move(cb)), raw(h) {}

    ~MockHostHandleBox() noexcept {
        if (raw != nullptr) {
            crane_mock_host_set_delegate(raw, nullptr, nullptr);
            crane_mock_host_set_capability_hook(raw, nullptr, nullptr, nullptr);
            crane_mock_host_set_native_function_hook(raw, nullptr, nullptr, nullptr);
            crane_mock_host_set_input_hook(raw, nullptr, nullptr, nullptr);
            crane_mock_host_set_dialog_hook(raw, nullptr, nullptr, nullptr);
            crane_mock_host_set_profile_hook(raw, nullptr, nullptr, nullptr);
            crane_mock_host_stop_devtools(raw);
            crane_mock_host_shutdown(raw);
            crane_mock_host_destroy(raw);
            raw = nullptr;
        }
    }

    MockHostHandleBox(const MockHostHandleBox&) = delete;
    MockHostHandleBox& operator=(const MockHostHandleBox&) = delete;
};

} // namespace detail

namespace {

using CallbackState = detail::MockHostCallbackState;
using HostHandleBox = detail::MockHostHandleBox;

struct DynamicRouteCtx {
    std::shared_ptr<CallbackState> state;
    DynamicRouteFn fn;
};

struct SupportsProbeCtx {
    std::shared_ptr<CallbackState> state;
    SupportsProbeFn fn;
};

extern "C" void destroyDynamicRouteCtx(void* ctx) noexcept {
    try {
        delete static_cast<DynamicRouteCtx*>(ctx);
    } catch (...) {
    }
}

extern "C" void destroySupportsProbeCtx(void* ctx) noexcept {
    try {
        delete static_cast<SupportsProbeCtx*>(ctx);
    } catch (...) {
    }
}

extern "C" crane_owned_bytes_t dynamicRouteTrampoline(
    void* ctx,
    crane_bytes_t url,
    crane_bytes_t acceptHeader,
    crane_bytes_t parsedProfileWire) noexcept {
    try {
        if (ctx == nullptr) {
            return {nullptr, 0};
        }
        const auto* holder = static_cast<const DynamicRouteCtx*>(ctx);
        if (!holder->fn || !holder->state) {
            return {nullptr, 0};
        }
        CallbackState::ActiveGuard activeGuard;
        {
            std::lock_guard lock(holder->state->mutex);
            if (!holder->state->acceptingCallbacks) {
                return {nullptr, 0};
            }
            ++holder->state->activeCallbacks;
            activeGuard.state = holder->state.get();
        }
        CallbackDepthGuard depthGuard;

        ClientProfile profile;
        if (parsedProfileWire.ptr != nullptr && parsedProfileWire.len > 0) {
            WireDecoder dec(parsedProfileWire.ptr, parsedProfileWire.len);
            (void)dec.readClientProfile(profile);
        }
        const std::string vml = holder->fn(
            fromCraneBytes(url),
            fromCraneBytes(acceptHeader),
            profile);
        return allocOwnedString(vml);
    } catch (...) {
        return {nullptr, 0};
    }
}

extern "C" bool supportsProbeTrampoline(void* ctx, crane_bytes_t stmt) noexcept {
    try {
        if (ctx == nullptr) {
            return false;
        }
        const auto* holder = static_cast<const SupportsProbeCtx*>(ctx);
        if (!holder->fn || !holder->state) {
            return false;
        }
        CallbackState::ActiveGuard activeGuard;
        {
            std::lock_guard lock(holder->state->mutex);
            if (!holder->state->acceptingCallbacks) {
                return false;
            }
            ++holder->state->activeCallbacks;
            activeGuard.state = holder->state.get();
        }
        CallbackDepthGuard depthGuard;
        return holder->fn(fromCraneBytes(stmt));
    } catch (...) {
        return false;
    }
}

extern "C" void onEventTrampoline(
    void* ctx,
    uint32_t kind,
    crane_tab_id tabId,
    crane_bytes_t payload) noexcept {
    try {
        if (ctx == nullptr) {
            return;
        }
        auto* state = static_cast<CallbackState*>(ctx);
        FyreEngineHostDelegate* delegate = nullptr;
        std::shared_ptr<HostEventQueue> queue;
        CallbackState::ActiveGuard activeGuard;
        {
            std::lock_guard lock(state->mutex);
            if (!state->acceptingCallbacks) {
                return;
            }
            delegate = state->delegate;
            queue = state->eventQueue;
            if (delegate == nullptr && !queue) {
                return;
            }
            ++state->activeCallbacks;
            activeGuard.state = state;
        }
        CallbackDepthGuard depthGuard;

        WireDecoder dec(payload.ptr, payload.len);
        switch (kind) {
        case CRANE_EVENT_RENDER_COMMIT: {
            RenderCommit commit;
            if (dec.readRenderCommit(commit)) {
                if (delegate != nullptr) {
                    delegate->onRenderCommit(commit);
                }
                if (queue) {
                    (void)queue->push(HostEvent::renderCommit(tabId, std::move(commit)));
                }
            }
            break;
        }
        case CRANE_EVENT_NAVIGATION: {
            NavigationEvent ev;
            if (dec.readNavigationEvent(ev) && dec.expectEnd()) {
                if (delegate != nullptr) {
                    delegate->onNavigationEvent(ev);
                }
                if (queue) {
                    (void)queue->push(HostEvent::navigation(tabId, std::move(ev)));
                }
            }
            break;
        }
        case CRANE_EVENT_DIALOG_REQUEST: {
            DialogRequest req;
            if (dec.readDialogRequest(req) && dec.expectEnd()) {
                if (delegate != nullptr) {
                    delegate->onDialogRequest(req);
                }
                if (queue) {
                    (void)queue->push(HostEvent::dialogRequest(tabId, std::move(req)));
                }
            }
            break;
        }
        case CRANE_EVENT_CONSOLE: {
            ConsoleMessage msg;
            if (dec.readConsoleMessage(msg) && dec.expectEnd()) {
                if (delegate != nullptr) {
                    delegate->onConsoleMessage(msg);
                }
                if (queue) {
                    (void)queue->push(HostEvent::consoleMessage(tabId, std::move(msg)));
                }
            }
            break;
        }
        case CRANE_EVENT_NAVIGATION_FAILURE: {
            NavigationFailure fail;
            if (dec.readNavigationFailure(fail) && dec.expectEnd()) {
                if (delegate != nullptr) {
                    delegate->onNavigationFailure(fail);
                }
                if (queue) {
                    (void)queue->push(HostEvent::navigationFailure(tabId, std::move(fail)));
                }
            }
            break;
        }
        case CRANE_EVENT_CONNECTION_STATE: {
            ConnectionState st;
            if (dec.readConnectionState(st) && dec.expectEnd()) {
                if (delegate != nullptr) {
                    delegate->onConnectionStateChanged(tabId, st);
                }
                if (queue) {
                    (void)queue->push(HostEvent::connectionState(tabId, std::move(st)));
                }
            }
            break;
        }
        case CRANE_EVENT_FONT_FACE: {
            FontFacePayload ff;
            if (dec.readFontFacePayload(ff) && dec.expectEnd()) {
                if (delegate != nullptr) {
                    delegate->onFontFace(tabId, ff);
                }
                if (queue) {
                    (void)queue->push(HostEvent::fontFace(tabId, std::move(ff)));
                }
            }
            break;
        }
        default:
            break;
        }
    } catch (...) {
        // Never allow C++ exceptions to unwind across FFI into Zig/C.
    }
}

extern "C" crane_owned_bytes_t onCapabilityTrampoline(
    void* ctx,
    crane_bytes_t capId,
    crane_bytes_t method,
    crane_bytes_t payloadJson) noexcept {
    try {
        if (ctx == nullptr) {
            return {nullptr, 0};
        }
        auto* state = static_cast<CallbackState*>(ctx);
        CapabilityInvokeFn hook;
        CallbackState::ActiveGuard activeGuard;
        {
            std::lock_guard lock(state->mutex);
            if (!state->acceptingCallbacks || !state->capabilityHook) {
                return {nullptr, 0};
            }
            hook = state->capabilityHook;
            ++state->activeCallbacks;
            activeGuard.state = state;
        }
        CallbackDepthGuard depthGuard;
        const std::string res = hook(
            fromCraneBytes(capId),
            fromCraneBytes(method),
            fromCraneBytes(payloadJson));
        return allocOwnedString(res);
    } catch (...) {
        return {nullptr, 0};
    }
}

extern "C" crane_owned_bytes_t onNativeFunctionTrampoline(
    void* ctx,
    crane_tab_id tabId,
    crane_node_id nodeId,
    crane_bytes_t fnName,
    crane_bytes_t argJson) noexcept {
    try {
        if (ctx == nullptr) {
            return {nullptr, 0};
        }
        auto* state = static_cast<CallbackState*>(ctx);
        NativeFunctionInvokeFn hook;
        CallbackState::ActiveGuard activeGuard;
        {
            std::lock_guard lock(state->mutex);
            if (!state->acceptingCallbacks || !state->nativeFunctionHook) {
                return {nullptr, 0};
            }
            hook = state->nativeFunctionHook;
            ++state->activeCallbacks;
            activeGuard.state = state;
        }
        CallbackDepthGuard depthGuard;
        const std::string res = hook(
            tabId,
            nodeId,
            fromCraneBytes(fnName),
            fromCraneBytes(argJson));
        return allocOwnedString(res);
    } catch (...) {
        return {nullptr, 0};
    }
}

extern "C" void onInputHookTrampoline(
    void* ctx,
    crane_tab_id tabId,
    crane_bytes_t inputWire) noexcept {
    try {
        if (ctx == nullptr) {
            return;
        }
        auto* state = static_cast<CallbackState*>(ctx);
        InputHookFn hook;
        CallbackState::ActiveGuard activeGuard;
        {
            std::lock_guard lock(state->mutex);
            if (!state->acceptingCallbacks || !state->inputHook) {
                return;
            }
            hook = state->inputHook;
            ++state->activeCallbacks;
            activeGuard.state = state;
        }
        CallbackDepthGuard depthGuard;
        WireDecoder dec(inputWire.ptr, inputWire.len);
        InputEvent ev;
        if (dec.readInputEvent(ev) && dec.expectEnd()) {
            hook(tabId, ev);
        }
    } catch (...) {
    }
}

extern "C" void onDialogHookTrampoline(
    void* ctx,
    uint64_t requestId,
    crane_bytes_t respWire) noexcept {
    try {
        if (ctx == nullptr) {
            return;
        }
        auto* state = static_cast<CallbackState*>(ctx);
        DialogHookFn hook;
        CallbackState::ActiveGuard activeGuard;
        {
            std::lock_guard lock(state->mutex);
            if (!state->acceptingCallbacks || !state->dialogHook) {
                return;
            }
            hook = state->dialogHook;
            ++state->activeCallbacks;
            activeGuard.state = state;
        }
        CallbackDepthGuard depthGuard;
        WireDecoder dec(respWire.ptr, respWire.len);
        DialogResponse resp;
        if (dec.readDialogResponse(resp) && dec.expectEnd()) {
            hook(requestId, resp);
        }
    } catch (...) {
    }
}

extern "C" void onProfileHookTrampoline(void* ctx, crane_bytes_t profileWire) noexcept {
    try {
        if (ctx == nullptr) {
            return;
        }
        auto* state = static_cast<CallbackState*>(ctx);
        ProfileHookFn hook;
        CallbackState::ActiveGuard activeGuard;
        {
            std::lock_guard lock(state->mutex);
            if (!state->acceptingCallbacks || !state->profileHook) {
                return;
            }
            hook = state->profileHook;
            ++state->activeCallbacks;
            activeGuard.state = state;
        }
        CallbackDepthGuard depthGuard;
        WireDecoder dec(profileWire.ptr, profileWire.len);
        ClientProfile prof;
        if (dec.readClientProfile(prof) && dec.expectEnd()) {
            hook(prof);
        }
    } catch (...) {
    }
}

} // namespace

// ============================================================================
// CraneMockHost Lifecycle & Safe Teardown
// ============================================================================

CraneMockHost::CraneMockHost(uint32_t mode, std::string_view dialect) {
    auto callbacks = std::make_shared<CallbackState>();

    crane_mock_host_options_t opts{};
    opts.struct_size = sizeof(crane_mock_host_options_t);
    opts.mode = mode;
    opts.dialect = toCraneBytes(dialect);
    opts.on_event = &onEventTrampoline;
    opts.event_ctx = callbacks.get();

    crane_mock_host* raw = crane_mock_host_create(&opts);
    if (raw != nullptr) {
        m_handle = std::make_shared<HostHandleBox>(std::move(callbacks), raw);
    }
}

CraneMockHost::~CraneMockHost() {
    std::shared_ptr<HostHandleBox> handle;
    {
        std::lock_guard lock(m_handleMutex);
        handle = std::move(m_handle);
    }
    if (handle) {
        quiesceAndClearHooks(handle, true);
    }
    {
        std::lock_guard lock(m_geometryMutex);
        m_geometries.clear();
    }
}

std::shared_ptr<detail::MockHostHandleBox> CraneMockHost::acquireHandle() const {
    std::lock_guard lock(m_handleMutex);
    return m_handle;
}

void CraneMockHost::quiesceAndClearHooks(
    const std::shared_ptr<detail::MockHostHandleBox>& handle,
    bool permanentShutdown) {
    if (!handle) {
        return;
    }

    // 1. Clear C ABI callbacks FIRST so crane-mock cannot start new callbacks during shutdown.
    if (handle->raw != nullptr) {
        crane_mock_host_set_delegate(handle->raw, nullptr, nullptr);
        crane_mock_host_set_capability_hook(handle->raw, nullptr, nullptr, nullptr);
        crane_mock_host_set_native_function_hook(handle->raw, nullptr, nullptr, nullptr);
        crane_mock_host_set_input_hook(handle->raw, nullptr, nullptr, nullptr);
        crane_mock_host_set_dialog_hook(handle->raw, nullptr, nullptr, nullptr);
        crane_mock_host_set_profile_hook(handle->raw, nullptr, nullptr, nullptr);
        crane_mock_host_stop_devtools(handle->raw);
    }

    // 2. Disable acceptance, wait for any in-flight callbacks to quiesce, and release C++ closures.
    if (handle->callbacks) {
        std::unique_lock lock(handle->callbacks->mutex);
        handle->callbacks->acceptingCallbacks = false;
        handle->callbacks->delegate = nullptr;
        handle->callbacks->waitUntilIdleLocked(lock);
        handle->callbacks->eventQueue.reset();
        handle->callbacks->capabilityHook = {};
        handle->callbacks->nativeFunctionHook = {};
        handle->callbacks->inputHook = {};
        handle->callbacks->dialogHook = {};
        handle->callbacks->profileHook = {};
    }

    // 3. Shut down native host handle AFTER hooks are cleared and quiesced.
    if (handle->raw != nullptr && permanentShutdown) {
        crane_mock_host_shutdown(handle->raw);
    }
}

Status CraneMockHost::start() {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    return static_cast<Status>(crane_mock_host_start(handle->raw));
}

void CraneMockHost::shutdown() {
    auto handle = acquireHandle();
    if (handle) {
        quiesceAndClearHooks(handle, true);
    }
    std::lock_guard lock(m_geometryMutex);
    m_geometries.clear();
}

void CraneMockHost::setDelegate(FyreEngineHostDelegate* delegate) {
    auto handle = acquireHandle();
    if (!handle || !handle->callbacks) {
        return;
    }
    std::unique_lock lock(handle->callbacks->mutex);
    handle->callbacks->delegate = delegate;
    if (delegate == nullptr) {
        handle->callbacks->waitUntilIdleLocked(lock);
    }
}

void CraneMockHost::setEventQueue(std::shared_ptr<HostEventQueue> queue) {
    auto handle = acquireHandle();
    if (!handle || !handle->callbacks) {
        return;
    }
    std::lock_guard lock(handle->callbacks->mutex);
    handle->callbacks->eventQueue = std::move(queue);
}

std::shared_ptr<HostEventQueue> CraneMockHost::eventQueue() const {
    auto handle = acquireHandle();
    if (!handle || !handle->callbacks) {
        return nullptr;
    }
    std::lock_guard lock(handle->callbacks->mutex);
    return handle->callbacks->eventQueue;
}

Status CraneMockHost::createTab(std::string_view initialUrl, TabId& outTabId) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    crane_tab_id tid = 0;
    const Status st = static_cast<Status>(
        crane_mock_host_create_tab(handle->raw, toCraneBytes(initialUrl), &tid));
    if (st == Status::Ok) {
        outTabId = tid;
        std::lock_guard lock(m_geometryMutex);
        if (m_geometries.find(tid) == m_geometries.end()) {
            m_geometries.emplace(tid, std::make_shared<GeometrySnapshot>());
        }
    }
    return st;
}

void CraneMockHost::closeTab(TabId tabId) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_close_tab(handle->raw, tabId);
    }
    std::lock_guard lock(m_geometryMutex);
    m_geometries.erase(tabId);
}

void CraneMockHost::navigate(TabId tabId, std::string_view url) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_navigate(handle->raw, tabId, toCraneBytes(url));
    }
}

void CraneMockHost::reload(TabId tabId) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_reload(handle->raw, tabId);
    }
}

void CraneMockHost::goHistory(TabId tabId, int64_t delta) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_go_history(handle->raw, tabId, delta);
    }
}

void CraneMockHost::requestResync(TabId tabId) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_request_resync(handle->raw, tabId);
    }
}

void CraneMockHost::dispatchInput(TabId tabId, const InputEvent& event) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    enc.writeInputEvent(event);
    crane_mock_host_dispatch_input(handle->raw, tabId, toCraneBytes(enc.span()));
}

void CraneMockHost::respondDialog(uint64_t requestId, const DialogResponse& response) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    enc.writeDialogResponse(response);
    crane_mock_host_respond_dialog(handle->raw, requestId, toCraneBytes(enc.span()));
}

void CraneMockHost::setClientProfile(const ClientProfile& profile) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    enc.writeClientProfile(profile);
    crane_mock_host_set_client_profile(handle->raw, toCraneBytes(enc.span()));
}

void CraneMockHost::setDialectCapabilities(const DialectCapabilities& caps, SupportsProbeFn probe) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    enc.writeDialectCapabilities(caps);
    if (probe) {
        auto* ctx = new SupportsProbeCtx{handle->callbacks, std::move(probe)};
        crane_mock_host_set_dialect_capabilities(
            handle->raw,
            toCraneBytes(enc.span()),
            &supportsProbeTrampoline,
            ctx,
            &destroySupportsProbeCtx);
    } else {
        crane_mock_host_set_dialect_capabilities(
            handle->raw,
            toCraneBytes(enc.span()),
            nullptr,
            nullptr,
            nullptr);
    }
}

Status CraneMockHost::registerDialectManifest(const DialectManifest& manifest) {
    WireEncoder enc;
    enc.writeDialectManifest(manifest);
    return registerDialectManifestRaw(enc.span());
}

Status CraneMockHost::registerDialectManifestRaw(std::span<const uint8_t> wireBytes) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    return static_cast<Status>(
        crane_mock_host_register_dialect_manifest(handle->raw, toCraneBytes(wireBytes)));
}

void CraneMockHost::setNetworkReachability(const ReachabilityState& state) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    enc.writeReachabilityState(state);
    crane_mock_host_set_network_reachability(handle->raw, toCraneBytes(enc.span()));
}

void CraneMockHost::setVisibility(TabId tabId, bool visible) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_set_visibility(handle->raw, tabId, visible);
    }
}

void CraneMockHost::setViewport(TabId tabId, const ViewportMetrics& metrics) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    const crane_viewport_metrics_t raw{
        metrics.width,
        metrics.height,
        metrics.scaleFactor,
        metrics.refreshRateHz,
    };
    crane_mock_host_set_viewport(handle->raw, tabId, raw);
    if (auto geom = geometrySnapshot(tabId)) {
        geom->updateViewport(metrics);
    }
}

void CraneMockHost::setCssEnv(TabId tabId, const CSSEnv& env) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    enc.writeCssEnv(env);
    crane_mock_host_set_css_env(handle->raw, tabId, toCraneBytes(enc.span()));
}

void CraneMockHost::setPreferences(const UserPreferences& prefs) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    enc.writeUserPreferences(prefs);
    crane_mock_host_set_preferences(handle->raw, toCraneBytes(enc.span()));
}

void CraneMockHost::notifyLayoutUpdated(TabId tabId) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_notify_layout_updated(handle->raw, tabId);
    }
}

void CraneMockHost::notifyMemoryPressure(uint8_t level) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_notify_memory_pressure(handle->raw, level);
    }
}

void CraneMockHost::flushStorage() {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_flush_storage(handle->raw);
    }
}

void CraneMockHost::registerCapabilityId(std::string_view capabilityId) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_register_capability_id(handle->raw, toCraneBytes(capabilityId));
    }
}

void CraneMockHost::unregisterCapabilityId(std::string_view capabilityId) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_unregister_capability_id(handle->raw, toCraneBytes(capabilityId));
    }
}

void CraneMockHost::setCapabilityHook(CapabilityInvokeFn hook) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr || !handle->callbacks) {
        return;
    }
    const bool hasHook = static_cast<bool>(hook);
    {
        std::unique_lock lock(handle->callbacks->mutex);
        handle->callbacks->capabilityHook = std::move(hook);
        if (!hasHook) {
            handle->callbacks->waitUntilIdleLocked(lock);
        }
    }
    crane_mock_host_set_capability_hook(
        handle->raw,
        hasHook ? &onCapabilityTrampoline : nullptr,
        hasHook ? handle->callbacks.get() : nullptr,
        nullptr);
}

Status CraneMockHost::invokeCapability(
    std::string_view capabilityId,
    std::string_view method,
    std::string_view payloadJson,
    std::string& outResultJson) {
    outResultJson.clear();
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    OwnedBytes out;
    const Status st = static_cast<Status>(crane_mock_host_invoke_capability(
        handle->raw,
        toCraneBytes(capabilityId),
        toCraneBytes(method),
        toCraneBytes(payloadJson),
        out.out()));
    if (st == Status::Ok) {
        outResultJson = out.toString();
    }
    return st;
}

void CraneMockHost::setNativeFunctionHook(NativeFunctionInvokeFn hook) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr || !handle->callbacks) {
        return;
    }
    const bool hasHook = static_cast<bool>(hook);
    {
        std::unique_lock lock(handle->callbacks->mutex);
        handle->callbacks->nativeFunctionHook = std::move(hook);
        if (!hasHook) {
            handle->callbacks->waitUntilIdleLocked(lock);
        }
    }
    crane_mock_host_set_native_function_hook(
        handle->raw,
        hasHook ? &onNativeFunctionTrampoline : nullptr,
        hasHook ? handle->callbacks.get() : nullptr,
        nullptr);
}

Status CraneMockHost::invokeNativeFunction(
    TabId tabId,
    NodeId nodeId,
    std::string_view functionName,
    std::string_view argumentJson,
    std::string& outResultJson) {
    outResultJson.clear();
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    OwnedBytes out;
    const Status st = static_cast<Status>(crane_mock_host_invoke_native_function(
        handle->raw,
        tabId,
        nodeId,
        toCraneBytes(functionName),
        toCraneBytes(argumentJson),
        out.out()));
    if (st == Status::Ok) {
        outResultJson = out.toString();
    }
    return st;
}

Status CraneMockHost::startDevTools(const DevToolsOptions& options, DevToolsInfo& outInfo) {
    outInfo = {};
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    WireEncoder enc;
    enc.writeDevToolsOptions(options);
    OwnedBytes infoWire;
    const Status st = static_cast<Status>(
        crane_mock_host_start_devtools(handle->raw, toCraneBytes(enc.span()), infoWire.out()));
    if (st != Status::Ok) {
        return st;
    }
    WireDecoder dec(infoWire.span());
    if (!dec.readDevToolsInfo(outInfo) || !dec.expectEnd()) {
        return Status::ParseFailed;
    }
    return Status::Ok;
}

void CraneMockHost::stopDevTools() {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_stop_devtools(handle->raw);
    }
}

std::shared_ptr<GeometrySnapshot> CraneMockHost::geometrySnapshot(TabId tabId) {
    std::lock_guard lock(m_geometryMutex);
    auto it = m_geometries.find(tabId);
    if (it != m_geometries.end()) {
        return it->second;
    }
    auto geom = std::make_shared<GeometrySnapshot>();
    m_geometries.emplace(tabId, geom);
    return geom;
}

Status CraneMockHost::registerRoute(
    std::string_view pathOrUrl,
    std::string_view vml,
    bool offlineCached) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    return static_cast<Status>(crane_mock_host_register_route(
        handle->raw,
        toCraneBytes(pathOrUrl),
        toCraneBytes(vml),
        offlineCached));
}

Status CraneMockHost::registerDynamicRoute(
    std::string_view pathOrUrl,
    DynamicRouteFn handler,
    bool offlineCached) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr || !handler) {
        return Status::InvalidArgument;
    }
    auto* ctx = new DynamicRouteCtx{handle->callbacks, std::move(handler)};
    return static_cast<Status>(crane_mock_host_register_dynamic_route(
        handle->raw,
        toCraneBytes(pathOrUrl),
        &dynamicRouteTrampoline,
        ctx,
        &destroyDynamicRouteCtx,
        offlineCached));
}

Status CraneMockHost::registerFailingRoute(
    std::string_view pathOrUrl,
    std::optional<int32_t> statusCode,
    std::string_view message,
    bool isOffline) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    return static_cast<Status>(crane_mock_host_register_failing_route(
        handle->raw,
        toCraneBytes(pathOrUrl),
        statusCode.has_value(),
        statusCode.value_or(0),
        toCraneBytes(message),
        isOffline));
}

Status CraneMockHost::registerStylesheet(
    std::string_view pathOrUrl,
    std::string_view contentType,
    std::string_view body,
    bool offlineCached) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    return static_cast<Status>(crane_mock_host_register_stylesheet(
        handle->raw,
        toCraneBytes(pathOrUrl),
        toCraneBytes(contentType),
        toCraneBytes(body),
        offlineCached));
}

Status CraneMockHost::registerFailingStylesheet(
    std::string_view pathOrUrl,
    int32_t statusCode,
    std::string_view message) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    return static_cast<Status>(crane_mock_host_register_failing_stylesheet(
        handle->raw,
        toCraneBytes(pathOrUrl),
        statusCode,
        toCraneBytes(message)));
}

void CraneMockHost::unregisterStylesheet(std::string_view pathOrUrl) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_unregister_stylesheet(handle->raw, toCraneBytes(pathOrUrl));
    }
}

void CraneMockHost::setInputHook(InputHookFn hook) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr || !handle->callbacks) {
        return;
    }
    const bool hasHook = static_cast<bool>(hook);
    {
        std::unique_lock lock(handle->callbacks->mutex);
        handle->callbacks->inputHook = std::move(hook);
        if (!hasHook) {
            handle->callbacks->waitUntilIdleLocked(lock);
        }
    }
    crane_mock_host_set_input_hook(
        handle->raw,
        hasHook ? &onInputHookTrampoline : nullptr,
        hasHook ? handle->callbacks.get() : nullptr,
        nullptr);
}

void CraneMockHost::setDialogHook(DialogHookFn hook) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr || !handle->callbacks) {
        return;
    }
    const bool hasHook = static_cast<bool>(hook);
    {
        std::unique_lock lock(handle->callbacks->mutex);
        handle->callbacks->dialogHook = std::move(hook);
        if (!hasHook) {
            handle->callbacks->waitUntilIdleLocked(lock);
        }
    }
    crane_mock_host_set_dialog_hook(
        handle->raw,
        hasHook ? &onDialogHookTrampoline : nullptr,
        hasHook ? handle->callbacks.get() : nullptr,
        nullptr);
}

void CraneMockHost::setProfileHook(ProfileHookFn hook) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr || !handle->callbacks) {
        return;
    }
    const bool hasHook = static_cast<bool>(hook);
    {
        std::unique_lock lock(handle->callbacks->mutex);
        handle->callbacks->profileHook = std::move(hook);
        if (!hasHook) {
            handle->callbacks->waitUntilIdleLocked(lock);
        }
    }
    crane_mock_host_set_profile_hook(
        handle->raw,
        hasHook ? &onProfileHookTrampoline : nullptr,
        hasHook ? handle->callbacks.get() : nullptr,
        nullptr);
}

void CraneMockHost::setSimulatedOffline(bool offline) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_set_simulated_offline(handle->raw, offline);
    }
}

bool CraneMockHost::isSimulatedOffline() const {
    auto handle = acquireHandle();
    return handle && handle->raw != nullptr && crane_mock_host_is_simulated_offline(handle->raw);
}

Status CraneMockHost::loadVml(
    TabId tabId,
    std::string_view url,
    std::string_view vml,
    std::optional<RenderCommit>* outCommit) {
    return loadVmlEx(tabId, url, vml, PresentationHint::None, outCommit);
}

Status CraneMockHost::loadVmlEx(
    TabId tabId,
    std::string_view url,
    std::string_view vml,
    PresentationHint hint,
    std::optional<RenderCommit>* outCommit) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    OwnedBytes commitWire;
    const Status st = static_cast<Status>(crane_mock_host_load_vml_ex(
        handle->raw,
        tabId,
        toCraneBytes(url),
        toCraneBytes(vml),
        static_cast<uint8_t>(hint),
        outCommit != nullptr ? commitWire.out() : nullptr));
    if (outCommit != nullptr) {
        outCommit->reset();
        if (st == Status::Ok && !commitWire.span().empty()) {
            WireDecoder dec(commitWire.span());
            RenderCommit rc;
            if (dec.readRenderCommit(rc)) {
                *outCommit = std::move(rc);
            }
        }
    }
    return st;
}

Status CraneMockHost::allocateNodeIds(TabId tabId, uint64_t count, NodeId& outBaseId) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    crane_node_id base = 0;
    const Status st = static_cast<Status>(
        crane_mock_host_allocate_node_ids(handle->raw, tabId, count, &base));
    if (st == Status::Ok) {
        outBaseId = base;
    }
    return st;
}

Status CraneMockHost::emitOps(
    TabId tabId,
    const std::vector<RenderOp>& ops,
    std::optional<uint64_t> explicitSequence,
    std::optional<RenderCommit>* outCommit) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return Status::Internal;
    }
    WireEncoder enc;
    if (!enc.writeRenderOpList(ops)) {
        return Status::InvalidArgument;
    }
    OwnedBytes commitWire;
    const Status st = static_cast<Status>(crane_mock_host_emit_ops(
        handle->raw,
        tabId,
        toCraneBytes(enc.span()),
        explicitSequence.has_value(),
        explicitSequence.value_or(0),
        outCommit != nullptr ? commitWire.out() : nullptr));
    if (outCommit != nullptr) {
        outCommit->reset();
        if (st == Status::Ok && !commitWire.span().empty()) {
            WireDecoder dec(commitWire.span());
            RenderCommit rc;
            if (dec.readRenderCommit(rc)) {
                *outCommit = std::move(rc);
            }
        }
    }
    return st;
}

void CraneMockHost::emitCommit(const RenderCommit& commit) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    if (enc.writeRenderCommit(commit)) {
        crane_mock_host_emit_commit(handle->raw, toCraneBytes(enc.span()));
    }
}

void CraneMockHost::emitNavigation(const NavigationEvent& event) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    enc.writeNavigationEvent(event);
    crane_mock_host_emit_navigation(handle->raw, toCraneBytes(enc.span()));
}

void CraneMockHost::emitNavigationFailure(TabId tabId, const NavigationFailure& failure) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    enc.writeNavigationFailure(failure);
    crane_mock_host_emit_navigation_failure(handle->raw, tabId, toCraneBytes(enc.span()));
}

void CraneMockHost::emitDialog(const DialogRequest& request) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    enc.writeDialogRequest(request);
    crane_mock_host_emit_dialog(handle->raw, toCraneBytes(enc.span()));
}

void CraneMockHost::emitConsole(ConsoleLevel level, std::string_view message) {
    auto handle = acquireHandle();
    if (handle && handle->raw != nullptr) {
        crane_mock_host_emit_console(
            handle->raw,
            static_cast<uint8_t>(level),
            toCraneBytes(message));
    }
}

void CraneMockHost::emitFontFace(const FontFacePayload& fontFace) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    enc.writeFontFacePayload(fontFace);
    crane_mock_host_emit_font_face(handle->raw, toCraneBytes(enc.span()));
}

void CraneMockHost::simulateConnectionState(TabId tabId, const ConnectionState& state) {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return;
    }
    WireEncoder enc;
    enc.writeConnectionState(state);
    crane_mock_host_simulate_connection_state(handle->raw, tabId, toCraneBytes(enc.span()));
}

// ============================================================================
// State Introspection Queries (CRANE_QUERY_* 1..15)
// ============================================================================

std::optional<HostQuerySummary> CraneMockHost::querySummary() const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return std::nullopt;
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_SUMMARY, 0, out.out()) != CRANE_MOCK_OK) {
        return std::nullopt;
    }
    WireDecoder dec(out.span());
    HostQuerySummary summary;
    if (!dec.readHostQuerySummary(summary) || !dec.expectEnd()) {
        return std::nullopt;
    }
    return summary;
}

std::vector<TabId> CraneMockHost::queryOpenTabs() const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return {};
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_OPEN_TABS, 0, out.out()) != CRANE_MOCK_OK) {
        return {};
    }
    WireDecoder dec(out.span());
    uint32_t count = 0;
    if (!dec.readU32(count) || static_cast<size_t>(count) > dec.remaining() / 8u) {
        return {};
    }
    std::vector<TabId> tabs;
    tabs.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        TabId tid = kInvalidTabId;
        if (!dec.readU64(tid)) {
            return {};
        }
        tabs.push_back(tid);
    }
    return tabs;
}

std::optional<SubtreeNode> CraneMockHost::queryTabTree(TabId tabId) const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return std::nullopt;
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_TAB_TREE, tabId, out.out()) != CRANE_MOCK_OK) {
        return std::nullopt;
    }
    if (out.span().empty()) {
        return std::nullopt;
    }
    WireDecoder dec(out.span());
    SubtreeNode root;
    if (!dec.readSubtreeNode(root, true) || !dec.expectEnd()) {
        return std::nullopt;
    }
    return root;
}

std::optional<TabHistory> CraneMockHost::queryTabHistory(TabId tabId) const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return std::nullopt;
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_TAB_HISTORY, tabId, out.out()) != CRANE_MOCK_OK) {
        return std::nullopt;
    }
    WireDecoder dec(out.span());
    TabHistory hist;
    if (!dec.readTabHistory(hist) || !dec.expectEnd()) {
        return std::nullopt;
    }
    return hist;
}

std::string CraneMockHost::queryLastAcceptHeader(TabId tabId) const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return {};
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_LAST_ACCEPT_HEADER, tabId, out.out()) != CRANE_MOCK_OK) {
        return {};
    }
    return out.toString();
}

std::vector<RecordedInput> CraneMockHost::queryRecordedInputs() const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return {};
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_RECORDED_INPUTS, 0, out.out()) != CRANE_MOCK_OK) {
        return {};
    }
    WireDecoder dec(out.span());
    std::vector<RecordedInput> items;
    if (!dec.readRecordedInputs(items) || !dec.expectEnd()) {
        return {};
    }
    return items;
}

std::vector<RecordedNavigation> CraneMockHost::queryRecordedNavs() const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return {};
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_RECORDED_NAVS, 0, out.out()) != CRANE_MOCK_OK) {
        return {};
    }
    WireDecoder dec(out.span());
    std::vector<RecordedNavigation> items;
    if (!dec.readRecordedNavs(items) || !dec.expectEnd()) {
        return {};
    }
    return items;
}

std::vector<RecordedDialog> CraneMockHost::queryRecordedDialogs() const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return {};
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_RECORDED_DIALOGS, 0, out.out()) != CRANE_MOCK_OK) {
        return {};
    }
    WireDecoder dec(out.span());
    std::vector<RecordedDialog> items;
    if (!dec.readRecordedDialogs(items) || !dec.expectEnd()) {
        return {};
    }
    return items;
}

std::vector<ClientProfile> CraneMockHost::queryRecordedProfiles() const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return {};
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_RECORDED_PROFILES, 0, out.out()) != CRANE_MOCK_OK) {
        return {};
    }
    WireDecoder dec(out.span());
    uint32_t count = 0;
    if (!dec.readU32(count) || static_cast<size_t>(count) > dec.remaining() / 12u) {
        return {};
    }
    std::vector<ClientProfile> items;
    items.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        ClientProfile p;
        if (!dec.readClientProfile(p)) {
            return {};
        }
        items.push_back(std::move(p));
    }
    return items;
}

std::vector<ReachabilityState> CraneMockHost::queryRecordedReachability() const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return {};
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_RECORDED_REACHABILITY, 0, out.out()) != CRANE_MOCK_OK) {
        return {};
    }
    WireDecoder dec(out.span());
    uint32_t count = 0;
    if (!dec.readU32(count) || static_cast<size_t>(count) > dec.remaining() / 7u) {
        return {};
    }
    std::vector<ReachabilityState> items;
    items.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        ReachabilityState r;
        if (!dec.readReachabilityState(r)) {
            return {};
        }
        items.push_back(std::move(r));
    }
    return items;
}

std::vector<UserPreferences> CraneMockHost::queryRecordedPreferences() const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return {};
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_RECORDED_PREFS, 0, out.out()) != CRANE_MOCK_OK) {
        return {};
    }
    WireDecoder dec(out.span());
    uint32_t count = 0;
    if (!dec.readU32(count) || static_cast<size_t>(count) > dec.remaining() / 3u) {
        return {};
    }
    std::vector<UserPreferences> items;
    items.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        UserPreferences p;
        if (!dec.readUserPreferences(p)) {
            return {};
        }
        items.push_back(std::move(p));
    }
    return items;
}

std::vector<uint8_t> CraneMockHost::queryRecordedMemoryPressure() const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return {};
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_RECORDED_MEMORY, 0, out.out()) != CRANE_MOCK_OK) {
        return {};
    }
    WireDecoder dec(out.span());
    uint32_t count = 0;
    if (!dec.readU32(count) || static_cast<size_t>(count) > dec.remaining()) {
        return {};
    }
    std::vector<uint8_t> items;
    items.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t lvl = 0;
        if (!dec.readU8(lvl)) {
            return {};
        }
        items.push_back(lvl);
    }
    return items;
}

std::vector<std::string> CraneMockHost::queryCapabilityIds() const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return {};
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_CAPABILITY_IDS, 0, out.out()) != CRANE_MOCK_OK) {
        return {};
    }
    WireDecoder dec(out.span());
    std::vector<std::string> ids;
    if (!dec.readStrList(ids) || !dec.expectEnd()) {
        return {};
    }
    return ids;
}

std::optional<DialectManifest> CraneMockHost::queryDialectManifest() const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return std::nullopt;
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_DIALECT_MANIFEST, 0, out.out()) != CRANE_MOCK_OK) {
        return std::nullopt;
    }
    WireDecoder dec(out.span());
    DialectManifest manifest;
    if (!dec.readDialectManifest(manifest)) {
        return std::nullopt;
    }
    return manifest;
}

std::optional<DevToolsInfo> CraneMockHost::queryDevToolsInfo() const {
    auto handle = acquireHandle();
    if (!handle || handle->raw == nullptr) {
        return std::nullopt;
    }
    OwnedBytes out;
    if (crane_mock_host_query(handle->raw, CRANE_QUERY_DEVTOOLS_INFO, 0, out.out()) != CRANE_MOCK_OK) {
        return std::nullopt;
    }
    WireDecoder dec(out.span());
    DevToolsInfo info;
    if (!dec.readDevToolsInfo(info) || !dec.expectEnd()) {
        return std::nullopt;
    }
    return info;
}

LocalVmlMockHost::LocalVmlMockHost(std::string_view dialect)
    : CraneMockHost(CRANE_HOST_MODE_LOCAL_VML, dialect) {}

ProgrammaticMockHost::ProgrammaticMockHost(std::string_view dialect)
    : CraneMockHost(CRANE_HOST_MODE_PROGRAMMATIC, dialect) {}

} // namespace fyre::bridge
