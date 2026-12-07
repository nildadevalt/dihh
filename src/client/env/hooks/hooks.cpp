#include "client/env/hooks/hooks.hpp"

#include "client/env/libs/closures/closures.hpp"
#include "client/env/libs/http/http.hpp"
#include "client/env/libs/misc/misc.hpp"
#include "client/env/libs/oth/oth.hpp"
#include "client/env/libs/reflection/reflection.hpp"
#include "core/features/feature_gates.hpp"
#include "core/globals.hpp"

#include <lapi.h>
#include <ldebug.h>
#include <lgc.h>

#include <cstring>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

lua_CFunction original_index = nullptr;
lua_CFunction original_newindex = nullptr;
lua_CFunction original_namecall = nullptr;
static const char g_NativeInstanceIndexKey = 0;

static const std::unordered_set<std::string_view> purchase_funcs = {
    "PerformPurchase",
    "PerformPurchaseV2",
    "PerformBulkPurchase",
    "PerformSubscriptionPurchase",
    "PerformSubscriptionPurchaseV2",
    "PerformCancelSubscription",
    "PromptPurchase",
    "PromptProductPurchase",
    "PromptGamePassPurchase",
    "PromptBundlePurchase",
    "PromptBulkPurchase",
    "PromptRobloxPurchase",
    "PromptThirdPartyPurchase",
    "PromptPremiumPurchase",
    "PromptSubscriptionPurchase",
    "PromptCancelSubscription",
    "PromptNativePurchase",
    "PromptNativePurchaseWithLocalPlayer",
    "PromptNativePurchaseWithLocalPlayerWithPaymentSessionId",
    "PromptNativePurchaseWithPaymentSessionId",
    "PromptCollectiblesPurchase",
    "PrepareCollectiblesPurchase",
    "SetPurchasePromptIsShown",
};

static const std::unordered_set<std::string_view> blocked_funcs = {
    "Load",
    "OpenScreenshotsFolder",
    "OpenVideosFolder",
    "AddCoreScriptLocal",
    "SaveScriptProfilingData",
    "GetRobuxBalance",
    "PerformPurchase",
    "PerformPurchaseV2",
    "PerformBulkPurchase",
    "PerformSubscriptionPurchase",
    "PerformSubscriptionPurchaseV2",
    "PerformCancelSubscription",
    "PromptPurchase",
    "PromptProductPurchase",
    "PromptGamePassPurchase",
    "PromptBundlePurchase",
    "PromptBulkPurchase",
    "PromptRobloxPurchase",
    "PromptThirdPartyPurchase",
    "PromptPremiumPurchase",
    "PromptSubscriptionPurchase",
    "PromptCancelSubscription",
    "PromptNativePurchase",
    "PromptNativePurchaseWithLocalPlayer",
    "PromptNativePurchaseWithLocalPlayerWithPaymentSessionId",
    "PromptNativePurchaseWithPaymentSessionId",
    "PromptCollectiblesPurchase",
    "PrepareCollectiblesPurchase",
    "GetUserSubscriptionPaymentHistoryAsync",
    "GetUserSubscriptionDetailsInternalAsync",
    "GetUserSubscriptionStatusAsync",
    "ReportAbuse",
    "ReportAbuseV3",
    "TakeScreenshot",
    "ToggleRecording",
    "OpenBrowserWindow",
    "OpenNativeOverlay",
    "ExecuteJavaScript",
    "ReturnToJavaScript",
    "SendCommand",
    "EmitHybridEvent",
    "OpenWeChatAuthWindow",
    "BroadcastNotification",
    "OpenUrl",
    "DetectUrl",
    "RegisterLuaUrl",
    "StartLuaUrlDelivery",
    "StopLuaUrlDelivery",
    "SwitchToSettingsApp",
    "SupportsSwitchToSettingsApp",
    "GetLastLuaUrl",
    "GetAndClearLastPendingUrl",
    "IsUrlRegistered",
    "StartVideoCaptureAsync",
    "RequestInternal",
    "requestInternal",
    "RequestAsync",
    "GetAsync",
    "PostAsync",
    "GetAsyncFullUrl",
    "PostAsyncFullUrl",
    "RequestLimitedAsync",
    "HttpRequestAsync",
    "GetApiV1",
    "InvokeAsync",
    "RegisterOpenCloud",
    "CaptureScreenshot",
    "CreatePostAsync",
    "DeleteCapture",
    "DeleteCapturesAsync",
    "PromptAgeCheck",
    "GetCaptureFilePathAsync",
    "GetCaptureUploadDataAsync",
    "GetCaptureSizeAsync",
    "GetCaptureStorageSizeAsync",
    "RetrieveCaptures",
    "SaveCaptureToExternalStorage",
    "SaveCapturesToExternalStorageAsync",
    "SaveScreenshotCapture",
    "PromptSaveCapturesToGallery",
    "PromptShareCapture",
    "PostToFeedAsync",
    "Call",
    "GetLast",
    "GetMessageId",
    "GetProtocolMethodRequestMessageId",
    "GetProtocolMethodResponseMessageId",
    "MakeRequest",
    "Publish",
    "PublishProtocolMethodRequest",
    "PublishProtocolMethodResponse",
    "Subscribe",
    "SubscribeToProtocolMethodRequest",
    "SubscribeToProtocolMethodResponse",
    "GetCredentialsHeaders",
    "GetDeviceAccessToken",
    "GetDeviceIntegrityToken",
    "GetDeviceIntegrityTokenYield",
    "NoPromptApplyProfileConfiguration",
    "NoPromptCreateOutfit",
    "NoPromptDeleteOutfit",
    "NoPromptRenameOutfit",
    "NoPromptSaveAvatar",
    "NoPromptSaveAvatarThumbnailCustomization",
    "NoPromptSetFavorite",
    "NoPromptUpdateOutfit",
    "PerformCreateOutfitWithDescription",
    "PerformDeleteOutfit",
    "PerformRenameOutfit",
    "PerformSaveAvatarWithDescription",
    "PerformSetFavorite",
    "PerformUpdateOutfit",
    "PromptCreateOutfit",
    "PromptDeleteOutfit",
    "PromptRenameOutfit",
    "PromptSaveAvatar",
    "PromptSetFavorite",
    "PromptUpdateOutfit",
    "SetAllowInventoryReadAccess",
    "PromptAllowInventoryReadAccess",
    "SignalCreateOutfitFailed",
    "SignalCreateOutfitPermissionDenied",
    "SignalDeleteOutfitFailed",
    "SignalDeleteOutfitPermissionDenied",
    "SignalRenameOutfitFailed",
    "SignalRenameOutfitPermissionDenied",
    "SignalSaveAvatarPermissionDenied",
    "SignalSetFavoriteFailed",
    "SignalSetFavoritePermissionDenied",
    "SignalUpdateOutfitFailed",
    "SignalUpdateOutfitPermissionDenied",
    "GetLocalFileContents",
    "SetBaseUrl",
    "FetchAssetWithFormat",
    "RegisterUGCValidationFunction",
    "PerformManagedUpdate",
    "SetPurchasePromptIsShown",
    "DumpToFileAsync",
    "Run",
    "OpenInBrowser_DONOTUSE",
    "TryInstallPlugin",
    "PromptImportFile",
    "PromptImportFiles",
    "UninstallPlugin",
};

static bool is_blocked_key(std::string_view key)
{
    if (blocked_funcs.find(key) == blocked_funcs.end())
        return false;
    if (FeatureGates::Purchases() && purchase_funcs.find(key) != purchase_funcs.end())
        return false;
    return true;
}

static const std::unordered_set<std::string_view> blocked_services = {
    "BrowserService",      "ScriptContext",  "ScriptProfilerService", "MicroProfilerService", "TestService",
    "StudioService",       "AccountService", "MessageBusService",     "OpenCloudService",     "HttpRbxApiService",
    "AvatarEditorService", "CaptureService", "LinkingService",
};

static inline std::string_view sanitize_key_view(const char* str, size_t len, std::string& scratch)
{
    if (!str || len == 0)
        return {};
    if (!std::memchr(str, '\0', len) && !std::memchr(str, '\1', len))
        return std::string_view(str, len);

    scratch.clear();
    scratch.reserve(len);
    for (size_t i = 0; i < len; i++)
    {
        if (str[i] != '\0' && str[i] != '\1')
            scratch += str[i];
    }
    return scratch;
}

static inline bool has_hooked_c_closure()
{
    return Closures::HookedCClosureCount.load(std::memory_order_acquire) > 0;
}

static bool is_executor_state(lua_State* L)
{
    if (!L || !L->userdata)
        return false;

    if (Oth::g_trampolineGameThread.load(std::memory_order_acquire) > 0)
        return false;

    auto* data = static_cast<RobloxExtraSpace*>(L->userdata);

    if (!data->Script.expired())
        return false;

    if (Oth::g_inTrampoline.load(std::memory_order_acquire) && data->Capabilities != Shared::MaxCapabilities)
        return false;

    if (data->Capabilities == Shared::MaxCapabilities)
        return true;

    if (Shared::ExploitThread && L == Shared::ExploitThread)
        return true;

    // Parallel Actor game scripts live in a separate VM; skip main-VM closure set lookups.
    if (Shared::RobloxState && L->global != Shared::RobloxState->global)
        return false;

    // A destroyed game LocalScript also has data->Script.expired() == true;
    // identify executor threads by capabilities or executor-tagged callstack frames.
    if (L->ci && L->base_ci)
    {
        // Lock at most once for the whole walk: taking/dropping a shared_lock per
        // frame thrashed the mutex on deep callstacks for every hooked metamethod.
        std::shared_lock<std::shared_mutex> lk(Shared::ExecutorClosuresMutex, std::defer_lock);
        for (CallInfo* ci = L->ci; ci > L->base_ci; --ci)
        {
            if (!ci->func || !ttisfunction(ci->func))
                continue;
            Closure* cl = clvalue(ci->func);
            if (!cl->isC)
            {
                if (cl->l.p && cl->l.p->userdata == &Shared::MaxCapabilities)
                    return true;
            }
            else
            {
                if (!lk.owns_lock())
                    lk.lock();
                if (Shared::ExecutorClosures.contains(cl))
                    return true;
            }
        }
    }

    return false;
}

#include "client/env/libs/signals/signals.hpp"

static int BindToRenderStep_Wrapper(lua_State* L)
{
    Signals::RecordRenderStepBinding(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

static int UnbindFromRenderStep_Wrapper(lua_State* L)
{
    Signals::ForgetRenderStepBindingByArg(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

static bool push_executor_method(lua_State* L, std::string_view key)
{
    if (key.empty() || (key[0] != 'H' && key[0] != 'G'))
        return false;

    lua_CFunction function = nullptr;
    const char* registryKey = nullptr;
    const char* debugName = nullptr;
    if (key == "HttpGet")
    {
        function = module::core::environment::c_http::http_get;
        registryKey = "module.instance_method.HttpGet";
        debugName = "HttpGet";
    }
    else if (key == "HttpGetAsync")
    {
        function = module::core::environment::c_http::http_get;
        registryKey = "module.instance_method.HttpGetAsync";
        debugName = "HttpGetAsync";
    }
    else if (key == "HttpPost")
    {
        function = module::core::environment::c_http::http_post;
        registryKey = "module.instance_method.HttpPost";
        debugName = "HttpPost";
    }
    else if (key == "HttpPostAsync")
    {
        function = module::core::environment::c_http::http_post;
        registryKey = "module.instance_method.HttpPostAsync";
        debugName = "HttpPostAsync";
    }
    else if (key == "GetObjects")
    {
        function = Miscellaneous::GetObjects;
        registryKey = "module.instance_method.GetObjects";
        debugName = "GetObjects";
    }
    else if (key == "GetObjectsAsync")
    {
        function = Miscellaneous::GetObjects;
        registryKey = "module.instance_method.GetObjectsAsync";
        debugName = "GetObjectsAsync";
    }
    else
        return false;

    lua_rawgetfield(L, LUA_REGISTRYINDEX, registryKey);
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 1);
        lua_Continuation cont = (function == module::core::environment::c_http::http_get)
                                    ? module::core::environment::c_http::http_get_cont
                                    : nullptr;
        lua_pushcclosurek(L, function, debugName, 0, cont);
        lua_pushvalue(L, -1);
        lua_rawsetfield(L, LUA_REGISTRYINDEX, registryKey);
    }
    return true;
}

static inline void sync_executor_tls_capabilities(lua_State* L)
{
    if (!L || !L->userdata)
        return;

    auto* data = static_cast<RobloxExtraSpace*>(L->userdata);
    if (data->Capabilities != Shared::MaxCapabilities)
        return;

    const uintptr_t identity_ptr =
        Roblox::GetIdentityStruct(*reinterpret_cast<uintptr_t*>(Offsets::RobloxThread::IdentityPtr));
    if (!identity_ptr)
        return;

    auto* tlsId = reinterpret_cast<uint64_t*>(identity_ptr);
    auto* tlsCaps = reinterpret_cast<uint64_t*>(identity_ptr + Offsets::Capabilities::Capabilities);
    if (*tlsId != static_cast<uint64_t>(data->Identity) || (*tlsCaps & 0x3FULL) != 0x3FULL)
    {
        *tlsId = static_cast<uint64_t>(data->Identity);
        *tlsCaps = data->Capabilities;
    }
}

static bool SafeReadPtr(uintptr_t addr, uintptr_t& out)
{
    if (!addr || addr < 0x10000)
        return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
        return false;
    if ((mbi.State & MEM_COMMIT) == 0 || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
        return false;
    out = *reinterpret_cast<const uintptr_t*>(addr);
    return true;
}

static bool IsHiddenGuiOrDescendant(lua_State* L, int idx)
{
    const uintptr_t hidden = Shared::HiddenGuiPtr.load(std::memory_order_acquire);
    if (!hidden || lua_type(L, idx) != LUA_TUSERDATA)
        return false;
    const void* ud = lua_touserdata(L, idx);
    if (!ud)
        return false;
    uintptr_t cur = *static_cast<const uintptr_t*>(ud);
    for (int depth = 0; cur && depth < 64; ++depth)
    {
        if (cur == hidden)
            return true;
        uintptr_t parent = 0;
        if (!SafeReadPtr(cur + Offsets::Instance::Parent, parent))
            break;
        cur = parent;
    }
    return false;
}

static lua_CFunction g_origPreloadAsync = nullptr;
static Closure* g_hookedPreloadAsyncClosure = nullptr;

struct ScopedMaxCapabilities
{
    lua_State* L;
    RobloxExtraSpace* data = nullptr;
    int oldIdentity = 0;
    uint64_t oldCaps = 0;
    uintptr_t identityPtr = 0;
    uint64_t oldTlsId = 0;
    uint64_t oldTlsCaps = 0;

    explicit ScopedMaxCapabilities(lua_State* state) : L(state)
    {
        if (L && L->userdata)
        {
            data = static_cast<RobloxExtraSpace*>(L->userdata);
            oldIdentity = data->Identity;
            oldCaps = data->Capabilities;
            data->Identity = 8;
            data->Capabilities = MaxCapabilities;
        }
        if (Offsets::RobloxThread::IdentityPtr)
        {
            // Same caching as setthreadidentity: the TLS slot can be null on
            // some threads, so reuse the last valid block.
            static uintptr_t cachedRaw = 0;
            uintptr_t raw = *reinterpret_cast<uintptr_t*>(Offsets::RobloxThread::IdentityPtr);
            if (!raw)
                raw = cachedRaw;
            if (raw)
                cachedRaw = raw;
            if (raw)
            {
                identityPtr = Roblox::GetIdentityStruct(raw);
                if (identityPtr)
                {
                    oldTlsId = *reinterpret_cast<uint64_t*>(identityPtr);
                    oldTlsCaps = *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities);
                    *reinterpret_cast<uint64_t*>(identityPtr) = 8;
                    *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities) = MaxCapabilities;
                }
            }
        }
    }

    ~ScopedMaxCapabilities()
    {
        if (data)
        {
            data->Identity = oldIdentity;
            data->Capabilities = oldCaps;
        }
        if (identityPtr)
        {
            *reinterpret_cast<uint64_t*>(identityPtr) = oldTlsId;
            *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities) = oldTlsCaps;
        }
    }
};

static bool IsSameOrDescendantLua(lua_State* W, int itemIdx, int targetIdx)
{
    const int absItem = lua_absindex(W, itemIdx);
    const int absTarget = lua_absindex(W, targetIdx);
    if (lua_rawequal(W, absItem, absTarget))
        return true;

    lua_pushcfunction(
        W,
        [](lua_State* L1) -> int
        {
            lua_getfield(L1, 1, ("IsDescendantOf"));
            lua_pushvalue(L1, 1);
            lua_pushvalue(L1, 2);
            lua_call(L1, 2, 1);
            return 1;
        },
        ("isDesc"));
    lua_pushvalue(W, absItem);
    lua_pushvalue(W, absTarget);
    const bool res = (lua_pcall(W, 2, 1, 0) == LUA_OK && lua_toboolean(W, -1) != 0);
    lua_pop(W, 1);
    return res;
}

static void ExpandInstanceExcludingHiddenLua(lua_State* W, int instIdx, int hiddenIdx, int outTblIdx, int& outPos)
{
    const int absInst = lua_absindex(W, instIdx);
    const int absHidden = lua_absindex(W, hiddenIdx);
    const int absOut = lua_absindex(W, outTblIdx);

    lua_pushcfunction(
        W,
        [](lua_State* L1) -> int
        {
            lua_getfield(L1, 1, ("GetChildren"));
            lua_pushvalue(L1, 1);
            lua_call(L1, 1, 1);
            return 1;
        },
        ("getChildren"));
    lua_pushvalue(W, absInst);
    if (lua_pcall(W, 1, 1, 0) != LUA_OK || !lua_istable(W, -1))
    {
        lua_pop(W, 1);
        return;
    }

    const int childrenIdx = lua_gettop(W);
    const int n = static_cast<int>(lua_objlen(W, childrenIdx));
    for (int i = 1; i <= n; ++i)
    {
        lua_rawgeti(W, childrenIdx, i);
        if (IsSameOrDescendantLua(W, -1, absHidden))
        {
            lua_pop(W, 1);
        }
        else if (IsSameOrDescendantLua(W, absHidden, -1))
        {
            ExpandInstanceExcludingHiddenLua(W, -1, absHidden, absOut, outPos);
            lua_pop(W, 1);
        }
        else
        {
            lua_rawseti(W, absOut, ++outPos);
        }
    }
    lua_pop(W, 1);
}

static void FilterPreloadAsyncList(lua_State* L, int listIdx)
{
    const int absList = lua_absindex(L, listIdx);
    if (!lua_istable(L, absList))
        return;

    const int hiddenRef = Shared::HiddenGuiRef.load(std::memory_order_acquire);
    if (hiddenRef == LUA_NOREF)
        return;

    const int n = static_cast<int>(lua_objlen(L, absList));
    bool hasUserdata = false;
    for (int i = 1; i <= n; ++i)
    {
        lua_rawgeti(L, absList, i);
        if (lua_isuserdata(L, -1))
            hasUserdata = true;
        lua_pop(L, 1);
        if (hasUserdata)
            break;
    }
    if (!hasUserdata)
        return;

    TString* savedNamecall = L->namecall;
    const int savedSlot = L->cachedslot;
    const int top = lua_gettop(L);

    lua_State* E = Shared::ExploitThread;
    if (!E || E->global != L->global)
        E = L;
    lua_State* W = lua_newthread(E);
    {
        ScopedMaxCapabilities capGuard(W);
        lua_getref(W, hiddenRef);
        if (lua_isuserdata(W, -1))
        {
            const int hiddenIdx = lua_gettop(W);
            lua_pushvalue(L, absList);
            lua_xmove(L, W, 1);
            const int wListIdx = lua_gettop(W);

            bool needsRewrite = false;
            for (int i = 1; i <= n; ++i)
            {
                lua_rawgeti(W, wListIdx, i);
                if (lua_isuserdata(W, -1) &&
                    (IsSameOrDescendantLua(W, -1, hiddenIdx) || IsSameOrDescendantLua(W, hiddenIdx, -1)))
                {
                    needsRewrite = true;
                }
                lua_pop(W, 1);
                if (needsRewrite)
                    break;
            }

            if (needsRewrite)
            {
                lua_createtable(W, n, 0);
                const int outIdx = lua_gettop(W);
                int outPos = 0;
                for (int i = 1; i <= n; ++i)
                {
                    lua_rawgeti(W, wListIdx, i);
                    if (lua_isuserdata(W, -1))
                    {
                        if (IsSameOrDescendantLua(W, -1, hiddenIdx))
                        {
                            lua_pop(W, 1);
                        }
                        else if (IsSameOrDescendantLua(W, hiddenIdx, -1))
                        {
                            ExpandInstanceExcludingHiddenLua(W, -1, hiddenIdx, outIdx, outPos);
                            lua_pop(W, 1);
                        }
                        else
                        {
                            lua_rawseti(W, outIdx, ++outPos);
                        }
                    }
                    else
                    {
                        lua_rawseti(W, outIdx, ++outPos);
                    }
                }
                lua_xmove(W, L, 1);
                lua_replace(L, absList);
            }
        }
        lua_settop(W, 0);
    }
    lua_pop(E, 1); // worker thread
    lua_settop(L, top);
    L->namecall = savedNamecall;
    L->cachedslot = savedSlot;
}

static int PreloadAsync_Hook(lua_State* L)
{
    if (!is_executor_state(L) && Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0 &&
        lua_gettop(L) >= 2 && lua_istable(L, 2))
    {
        FilterPreloadAsyncList(L, 2);
    }
    return g_origPreloadAsync(L);
}

static void EnsurePreloadAsyncHooked(Closure* cl)
{
    if (!cl || !cl->isC || cl->c.f == PreloadAsync_Hook)
        return;
    if (g_origPreloadAsync == nullptr)
    {
        g_origPreloadAsync = cl->c.f;
        g_hookedPreloadAsyncClosure = cl;
    }
    if (cl == g_hookedPreloadAsyncClosure)
        cl->c.f = PreloadAsync_Hook;
}

int index_hook(lua_State* L)
{
    sync_executor_tls_capabilities(L);

    if (!is_executor_state(L))
    {
        const int res = original_index(L);
        if (res == 1)
        {
            if (Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0 && IsHiddenGuiOrDescendant(L, -1))
            {
                lua_pop(L, 1);
                lua_pushnil(L);
                return 1;
            }
            if (lua_isstring(L, 2) && lua_isfunction(L, -1))
            {
                const char* keyStr = lua_tostring(L, 2);
                if (keyStr && std::strcmp(keyStr, ("PreloadAsync")) == 0)
                    EnsurePreloadAsyncHooked(clvalue(luaA_toobject(L, -1)));
            }
        }
        return res;
    }

    std::string scratch;
    std::string_view key;
    if (lua_isstring(L, 2))
    {
        size_t len = 0;
        const char* str = lua_tolstring(L, 2, &len);
        if (str)
            key = sanitize_key_view(str, len, scratch);
    }

    if (key.empty())
        return original_index(L);

    if (is_blocked_key(key))
    {
        luaL_error(L, "attempt to access blocked function '%.*s'", static_cast<int>(key.size()), key.data());
        return 0;
    }

    if (push_executor_method(L, key))
        return 1;
    else if (key == "BindToRenderStep")
    {
        int res = original_index(L);
        if (res == 1 && lua_isfunction(L, -1))
        {
            lua_pushcclosure(L, BindToRenderStep_Wrapper, "BindToRenderStep", 1);
            return 1;
        }
        return res;
    }
    else if (key == "UnbindFromRenderStep")
    {
        int res = original_index(L);
        if (res == 1 && lua_isfunction(L, -1))
        {
            lua_pushcclosure(L, UnbindFromRenderStep_Wrapper, "UnbindFromRenderStep", 1);
            return 1;
        }
        return res;
    }

    const char* keyCStr = scratch.empty() ? key.data() : scratch.c_str();
    if (Reflection::try_push_overridden_property(L, 1, keyCStr))
        return 1;
    Reflection::ScopedScriptable scopedScriptable(L, 1, keyCStr);
    return original_index(L);
}

int newindex_hook(lua_State* L)
{
    sync_executor_tls_capabilities(L);

    if (!is_executor_state(L) || !lua_isstring(L, 2))
        return original_newindex(L);

    size_t len = 0;
    const char* str = lua_tolstring(L, 2, &len);
    std::string scratch;
    std::string_view key = str ? sanitize_key_view(str, len, scratch) : std::string_view{};

    // Record callback-property assignments (e.g. game.OnClose = func) so
    // getcallbackvalue can return them for instances whose native callback
    // chain is not readable (DataModel in particular).
    if (lua_isfunction(L, 3))
        Reflection::TrackCallbackValue(L, 1, 2, 3);
    else if (lua_isnil(L, 3))
        Reflection::ClearTrackedCallback(L, 1, 2);

    const char* keyCStr = scratch.empty() ? (key.empty() ? "" : key.data()) : scratch.c_str();
    Reflection::ScopedScriptable scopedScriptable(L, 1, keyCStr);
    return original_newindex(L);
}

static std::mutex g_namecallYieldMutex;
static std::unordered_map<uint64_t, int> g_namecallYieldNargs;

static inline uint64_t MakeNamecallYieldKey(lua_State* L) noexcept
{
    const int depth = (L && L->ci && L->base_ci) ? static_cast<int>(L->ci - L->base_ci) : 0;
    return reinterpret_cast<uintptr_t>(L) ^ (static_cast<uint64_t>(depth & 0xFFFF) << 48);
}

static inline int RecordNamecallResult(lua_State* L, int nargs, int ret)
{
    if (ret < 0 || L->status == LUA_YIELD)
    {
        std::lock_guard<std::mutex> lk(g_namecallYieldMutex);
        g_namecallYieldNargs[MakeNamecallYieldKey(L)] = nargs;
    }
    return ret;
}

int namecall_hook(lua_State* L)
{
    Closures::RestoreNamecallAtom(L);
    sync_executor_tls_capabilities(L);
    const int entryNargs = lua_gettop(L);
    const bool executorState = is_executor_state(L);

    if (!executorState && !has_hooked_c_closure() && Shared::HiddenGuiPtr.load(std::memory_order_acquire) == 0)
        return RecordNamecallResult(L, entryNargs, original_namecall(L));

    std::string scratch;
    std::string_view key;
    if (L->namecall)
    {
        const char* str = L->namecall->data;
        size_t len = L->namecall->len;
        if (str)
            key = sanitize_key_view(str, len, scratch);
    }

    if (key.empty())
        return RecordNamecallResult(L, entryNargs, original_namecall(L));

    if (!executorState && Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0)
    {
        if (key == "GetChildren" || key == "GetDescendants" || key == "children")
        {
            const int res = original_namecall(L);
            if (res == 1 && lua_istable(L, -1))
            {
                const int tblIdx = lua_gettop(L);
                const int n = static_cast<int>(lua_objlen(L, tblIdx));
                lua_createtable(L, n, 0);
                const int outIdx = lua_gettop(L);
                int outPos = 0;
                for (int i = 1; i <= n; ++i)
                {
                    lua_rawgeti(L, tblIdx, i);
                    if (!IsHiddenGuiOrDescendant(L, -1))
                        lua_rawseti(L, outIdx, ++outPos);
                    else
                        lua_pop(L, 1);
                }
                lua_remove(L, tblIdx);
            }
            return RecordNamecallResult(L, entryNargs, res);
        }
        if (key == "FindFirstChild" || key == "FindFirstChildOfClass" || key == "FindFirstChildWhichIsA" ||
            key == "WaitForChild")
        {
            const int res = original_namecall(L);
            if (res == 1 && IsHiddenGuiOrDescendant(L, -1))
            {
                lua_pop(L, 1);
                lua_pushnil(L);
            }
            return RecordNamecallResult(L, entryNargs, res);
        }
        if (key == "PreloadAsync" && lua_isuserdata(L, 1) && lua_gettop(L) >= 2 && lua_istable(L, 2))
        {
            // Must dispatch through the native __namecall: the PreloadAsync C
            // entrypoint relies on its own closure's upvalues and crashes when
            // invoked under the generic __namecall frame.
            FilterPreloadAsyncList(L, 2);
            return RecordNamecallResult(L, entryNargs, original_namecall(L));
        }
    }

    if (!executorState && !has_hooked_c_closure())
        return RecordNamecallResult(L, entryNargs, original_namecall(L));

    if (executorState)
    {
        if (blocked_services.find(key) != blocked_services.end())
        {
            luaL_error(L, "attempt to access blocked service '%.*s'", static_cast<int>(key.size()), key.data());
            return 0;
        }

        if (is_blocked_key(key))
        {
            luaL_error(L, "attempt to access blocked function '%.*s'", static_cast<int>(key.size()), key.data());
            return 0;
        }

        if (push_executor_method(L, key))
        {
            Closure* method = clvalue(luaA_toobject(L, -1));
            bool isHooked = false;
            {
                std::shared_lock<std::shared_mutex> lk(Closures::HookRecordsMutex);
                isHooked = Closures::HookRecords.contains(method);
            }
            if (isHooked)
            {
                lua_insert(L, 1);
                luaD_callint(L, L->base, LUA_MULTRET, lua_isyieldable(L) != 0);
                return RecordNamecallResult(L, entryNargs, Closures::finish_yieldable_call(L));
            }
            lua_pop(L, 1);
        }
        if (key == "HttpGet" || key == "HttpGetAsync")
            return RecordNamecallResult(L, entryNargs, module::core::environment::c_http::http_get(L));
        else if (key == "HttpPost" || key == "HttpPostAsync")
            return RecordNamecallResult(L, entryNargs, module::core::environment::c_http::http_post(L));
        else if (key == "GetObjects" || key == "GetObjectsAsync")
            return RecordNamecallResult(L, entryNargs, Miscellaneous::GetObjects(L));
        else if (key == "BindToRenderStep")
        {
            Signals::RecordRenderStepBinding(L);
            return RecordNamecallResult(L, entryNargs, original_namecall(L));
        }
        else if (key == "UnbindFromRenderStep")
        {
            Signals::ForgetRenderStepBindingByArg(L);
            return RecordNamecallResult(L, entryNargs, original_namecall(L));
        }
    }

    if (!has_hooked_c_closure() || (Shared::RobloxState && L->global != Shared::RobloxState->global))
        return RecordNamecallResult(L, entryNargs, original_namecall(L));

    // A shared method hook applies to every caller of that closure, including
    // ordinary game threads. Executor-specific methods remain in the gate above.
    // A bound method closure and the generic __namecall closure are distinct.
    // Route only an explicitly hooked method through its own closure so
    // instance:Method(...) and instance.Method(instance, ...) agree.
    // Resolving a colon-call's bound method must not also invoke a user
    // __index hook: the VM's namecall dispatch never does that.
    TString* methodName = L->namecall;
    const int methodSlot = L->cachedslot;
    // The native index closure carries its own cache upvalues. Calling its
    // C entrypoint under a __namecall frame would supply the wrong upvalues.
    lua_pushlightuserdata(L, const_cast<char*>(&g_NativeInstanceIndexKey));
    lua_rawget(L, LUA_REGISTRYINDEX);
    lua_pushvalue(L, 1);
    lua_pushlstring(L, key.data(), key.size());
    // A missing method must be diagnosed by the native namecall body.
    // Letting the lookup raise here changes both the error's stack frame
    // and the behavior of error handlers that inspect the failing call.
    const int lookupStatus = lua_pcall(L, 2, 1, 0);
    L->namecall = methodName;
    L->cachedslot = methodSlot;
    if (lookupStatus != LUA_OK)
    {
        lua_pop(L, 1);
        return RecordNamecallResult(L, entryNargs, original_namecall(L));
    }
    if (lua_isfunction(L, -1))
    {
        Closure* method = clvalue(luaA_toobject(L, -1));
        bool isHooked = false;
        {
            std::shared_lock<std::shared_mutex> lk(Closures::HookRecordsMutex);
            isHooked = Closures::HookRecords.contains(method);
        }
        if (isHooked)
        {
            lua_insert(L, 1);
            luaD_callint(L, L->base, LUA_MULTRET, lua_isyieldable(L) != 0);
            return RecordNamecallResult(L, entryNargs, Closures::finish_yieldable_call(L));
        }
    }
    lua_pop(L, 1);
    return RecordNamecallResult(L, entryNargs, original_namecall(L));
}

static int namecall_cont(lua_State* L, int status)
{
    int savedNargs = 0;
    {
        std::lock_guard<std::mutex> lk(g_namecallYieldMutex);
        const uint64_t key = MakeNamecallYieldKey(L);
        auto it = g_namecallYieldNargs.find(key);
        if (it != g_namecallYieldNargs.end())
        {
            savedNargs = it->second;
            g_namecallYieldNargs.erase(it);
        }
    }
    module::core::environment::c_http::check_http_error(L, status);
    const int top = lua_gettop(L);
    return (top > savedNargs) ? (top - savedNargs) : 0;
}

static std::unordered_map<Closure*, lua_CFunction> g_extraIndexOriginals;
static std::shared_mutex g_extraIndexMutex;

static int extra_index_hook(lua_State* L)
{
    sync_executor_tls_capabilities(L);

    Closure* cl = curr_func(L);
    lua_CFunction orig = nullptr;
    {
        std::shared_lock<std::shared_mutex> lk(g_extraIndexMutex);
        auto it = g_extraIndexOriginals.find(cl);
        if (it != g_extraIndexOriginals.end())
            orig = it->second;
    }

    if (!orig)
        return 0;

    if (!is_executor_state(L) || !lua_isstring(L, 2))
        return orig(L);

    size_t len = 0;
    const char* str = lua_tolstring(L, 2, &len);
    std::string scratch;
    std::string_view key = str ? sanitize_key_view(str, len, scratch) : std::string_view{};
    if (key.empty())
        return orig(L);

    const char* keyCStr = scratch.empty() ? key.data() : scratch.c_str();
    if (Reflection::try_push_overridden_property(L, 1, keyCStr))
        return 1;
    Reflection::ScopedScriptable scopedScriptable(L, 1, keyCStr);
    return orig(L);
}

void EnsureExtraIndexHook(lua_State* L, int udIndex)
{
    udIndex = lua_absindex(L, udIndex);
    if (!lua_getmetatable(L, udIndex))
        return;
    lua_rawgetfield(L, -1, "__index");
    if (lua_isfunction(L, -1))
    {
        Closure* idxCl = clvalue(luaA_toobject(L, -1));
        if (idxCl && idxCl->isC && idxCl->c.f != index_hook && idxCl->c.f != extra_index_hook)
        {
            std::unique_lock<std::shared_mutex> lk(g_extraIndexMutex);
            if (!g_extraIndexOriginals.contains(idxCl))
            {
                g_extraIndexOriginals[idxCl] = idxCl->c.f;
                idxCl->c.f = extra_index_hook;
            }
        }
    }
    lua_pop(L, 2);
}

bool IsInstanceNamecallFunction(lua_CFunction function)
{
    return function == namecall_hook || function == original_namecall;
}

bool IsInstanceMetamethodFunction(lua_CFunction function)
{
    return function == index_hook || function == original_index || function == newindex_hook ||
           function == original_newindex || function == namecall_hook || function == original_namecall;
}

void initialize_hooks(lua_State* L)
{
    int original_top = lua_gettop(L);

    lua_getglobal(L, "game");

    luaL_getmetafield(L, -1, "__index");
    if (lua_type(L, -1) == LUA_TFUNCTION)
    {
        Closure* index_closure = clvalue(luaA_toobject(L, -1));
        if (original_index == nullptr)
            original_index = index_closure->c.f;
        lua_pushlightuserdata(L, const_cast<char*>(&g_NativeInstanceIndexKey));
        lua_rawget(L, LUA_REGISTRYINDEX);
        if (!lua_isfunction(L, -1))
        {
            lua_pop(L, 1);
            Closure* native = Closures::clone_closure(L, index_closure);
            native->c.f = original_index;
            Closures::push_closure(L, native);
            lua_pushlightuserdata(L, const_cast<char*>(&g_NativeInstanceIndexKey));
            lua_insert(L, -2);
            lua_rawset(L, LUA_REGISTRYINDEX);
        }
        else
            lua_pop(L, 1);
        index_closure->c.f = index_hook;
    }
    lua_pop(L, 1);

    luaL_getmetafield(L, -1, "__newindex");
    if (lua_type(L, -1) == LUA_TFUNCTION)
    {
        Closure* newindex_closure = clvalue(luaA_toobject(L, -1));
        if (original_newindex == nullptr)
            original_newindex = newindex_closure->c.f;
        newindex_closure->c.f = newindex_hook;
    }
    lua_pop(L, 1);

    luaL_getmetafield(L, -1, "__namecall");
    if (lua_type(L, -1) == LUA_TFUNCTION)
    {
        Closure* namecall_closure = clvalue(luaA_toobject(L, -1));
        if (original_namecall == nullptr)
            original_namecall = namecall_closure->c.f;
        namecall_closure->c.f = namecall_hook;
        if (namecall_closure->c.cont == nullptr)
            namecall_closure->c.cont = namecall_cont;
    }
    lua_pop(L, 1);

    lua_settop(L, original_top);
}
