#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/config/lua/objects/LuaWindow.hpp>
#include <hyprland/src/desktop/state/ViewState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>
#include <hyprland/src/ipc/s2/S2.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/target/Target.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include "../common/plugin_api.hpp"

#include <cstdint>
#include <cstdio>
#include <chrono>
#include <format>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

namespace {

    // Hyprland clears the controller latch after invoking a bind, but zero disables the threshold entirely.
    constexpr bool interactionThresholdReached(Config::INTEGER configuredThreshold, bool controllerReached) {
        return configuredThreshold <= 0 || controllerReached;
    }

    static_assert(interactionThresholdReached(0, false));
    static_assert(!interactionThresholdReached(1, false));
    static_assert(interactionThresholdReached(1, true));

    struct SPendingUpdate {
        PHLMONITORREF monitor;
        CBox          geometry;
    };

    struct SInteraction {
        PHLWINDOWREF                  window;
        std::string                   kind;
        bool                          sourceWasTiled = false;
        std::optional<Vector2D>       releasePosition;
        std::optional<CBox>           lastGeometry;
        std::optional<SPendingUpdate> pendingUpdate;
    };

    HANDLE                             g_handle = nullptr;
    CHyprSignalListener                g_configPreReloadListener;
    SP<Event::CEventBus::CCustomEvent> g_finishedEvent;
    SP<Event::CEventBus::CCustomEvent> g_updatedEvent;
    SP<Event::CEventBus::CCustomEvent> g_droppedEvent;
    CHyprSignalListener                g_motionListener;
    CHyprSignalListener                g_endedListener;
    CHyprSignalListener                g_mouseButtonListener;
    CHyprSignalListener                g_keyListener;
    CHyprSignalListener                g_renderPreListener;
    std::optional<SInteraction>        g_interaction;
    std::vector<SInteraction>          g_finished;
    uint64_t                           g_finishSequence = 0;
    uint64_t                           g_deliverySequence = 0;
    std::string                        g_targetEpoch;

    std::string makeTargetEpoch() {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        std::random_device random;
        return std::format("{}-{:08x}-{:08x}", now, random(), random());
    }

    void pushCapturedTarget(lua_State* state, PHLWINDOW window) {
        if (!window || !Desktop::View::validMapped(window) || g_targetEpoch.empty()) {
            lua_pushnil(state);
            return;
        }

        Config::Lua::Objects::CLuaWindow::push(state, window);
        lua_pushlstring(state, g_targetEpoch.data(), g_targetEpoch.size());
    }

    PHLWINDOW checkedWindowArgument(lua_State* state, int index, const char* functionName) {
        auto* reference = static_cast<PHLWINDOWREF*>(luaL_testudata(state, index, "HL.Window"));
        if (!reference) {
            luaL_error(state, "%s: expected an HL.Window object", functionName);
            return nullptr;
        }

        return reference->lock();
    }

    int captureAtCursor(lua_State* state) {
        if (!g_pInputManager) {
            lua_pushnil(state);
            return 1;
        }
        const auto window = Desktop::viewState()->hitTest().windowAt(
            g_pInputManager->getMouseCoordsInternal(),
            Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS | Desktop::View::ALLOW_FLOATING);
        pushCapturedTarget(state, window);
        return window && Desktop::View::validMapped(window) && !g_targetEpoch.empty() ? 2 : 1;
    }

    int captureWindow(lua_State* state) {
        if (lua_isnil(state, 1)) {
            lua_pushnil(state);
            return 1;
        }

        const auto window = checkedWindowArgument(state, 1, "capture_window");
        pushCapturedTarget(state, window);
        return window && Desktop::View::validMapped(window) && !g_targetEpoch.empty() ? 2 : 1;
    }

    int resolveTarget(lua_State* state) {
        // Lua errors longjmp, so validate before acquiring a strong window reference.
        if (lua_type(state, 2) != LUA_TSTRING)
            return luaL_error(state, "resolve_target: expected an epoch string");
        const auto window = checkedWindowArgument(state, 1, "resolve_target");

        size_t      epochLength = 0;
        const char* epoch       = lua_tolstring(state, 2, &epochLength);
        if (!window || g_targetEpoch.empty() || std::string_view{epoch, epochLength} != g_targetEpoch || !Desktop::View::validMapped(window)) {
            lua_pushnil(state);
            return 1;
        }

        Config::Lua::Objects::CLuaWindow::push(state, window);
        return 1;
    }

    std::optional<std::string_view> interactionKind(eMouseBindMode mode) {
        switch (mode) {
            case MBIND_MOVE: return "move";
            case MBIND_RESIZE:
            case MBIND_RESIZE_FORCE_RATIO:
            case MBIND_RESIZE_BLOCK_RATIO: return "resize";
            default: return std::nullopt;
        }
    }

    bool sameGeometry(const CBox& first, const CBox& second) {
        return first.x == second.x && first.y == second.y && first.width == second.width && first.height == second.height;
    }

    void postSocketUpdate(PHLWINDOW window, PHLMONITOR monitor, std::string_view kind, const CBox& geometry) {
        if (!window || !monitor || !IPC::Socket2::sock())
            return;

        IPC::Socket2::sock()->postEvent({
            .event = "windowinteractionupdated",
            .data  = std::format(
                "0x{:x},{},{},{},{},{},{}",
                reinterpret_cast<uintptr_t>(window.get()),
                kind,
                monitor->m_id,
                geometry.x,
                geometry.y,
                geometry.width,
                geometry.height),
        });
    }

    void cancelPendingDelivery() {
        if (g_deliverySequence && g_pEventLoopManager)
            g_pEventLoopManager->removeDoLater(g_deliverySequence);
        g_deliverySequence = 0;
    }

    using CustomEvent = Event::CEventBus::CCustomEvent;

    void emitEvent(const SP<CustomEvent>& event, const std::vector<CustomEvent::ValidVariant>& args) {
        if (const auto result = event->emit(args); !result)
            std::fprintf(stderr, "window-interaction-hooks: %s: %s\n", event->m_name.c_str(), result.error().c_str());
    }

    void deliverUpdate(SInteraction& interaction, const SPendingUpdate& update) {
        const auto window = interaction.window.lock();
        if (!Desktop::View::validMapped(window))
            return;

        if (interaction.lastGeometry && sameGeometry(*interaction.lastGeometry, update.geometry))
            return;

        if (g_updatedEvent) {
            emitEvent(g_updatedEvent, {
                window,
                interaction.kind,
                update.geometry.x,
                update.geometry.y,
                update.geometry.width,
                update.geometry.height,
            });
        }

        postSocketUpdate(window, update.monitor.lock(), interaction.kind, update.geometry);
        interaction.lastGeometry = update.geometry;
    }

    void deliverPendingUpdate() {
        g_deliverySequence = 0;
        if (!g_interaction || !g_interaction->pendingUpdate)
            return;

        auto update = std::move(*g_interaction->pendingUpdate);
        g_interaction->pendingUpdate.reset();
        deliverUpdate(*g_interaction, update);
    }

    void schedulePendingDelivery() {
        if (g_deliverySequence || !g_pEventLoopManager)
            return;

        g_deliverySequence = g_pEventLoopManager->doLater([] { deliverPendingUpdate(); });
    }

    bool captureActiveInteraction() {
        if (!g_handle || !g_layoutManager)
            return false;

        const auto& controller = g_layoutManager->dragController();
        if (!controller)
            return false;

        static auto PDRAGTHRESHOLD = CConfigValue<Config::INTEGER>("binds:drag_threshold");

        const auto  target = controller->target();
        if (!target || !interactionThresholdReached(*PDRAGTHRESHOLD, controller->dragThresholdReached()))
            return false;

        const auto kind   = interactionKind(controller->mode());
        const auto window = target->window();
        if (!kind || !Desktop::View::validMapped(window))
            return false;

        const auto captured = g_interaction ? g_interaction->window.lock() : nullptr;
        if (!g_interaction || captured != window || g_interaction->kind != *kind) {
            cancelPendingDelivery();
            g_interaction = SInteraction{
                .window         = window,
                .kind           = std::string{*kind},
                .sourceWasTiled = controller->draggingTiled(),
            };
        }

        return true;
    }

    void captureFrameUpdate(PHLMONITOR monitor) {
        if (!monitor || !captureActiveInteraction() || !g_interaction)
            return;

        const auto window = g_interaction->window.lock();
        if (!Desktop::View::validMapped(window) || window->m_monitor.lock() != monitor)
            return;

        const auto geometry = window->layoutBox();
        if (g_interaction->lastGeometry && sameGeometry(*g_interaction->lastGeometry, geometry))
            return;
        if (g_interaction->pendingUpdate && sameGeometry(g_interaction->pendingUpdate->geometry, geometry))
            return;

        g_interaction->pendingUpdate = SPendingUpdate{.monitor = monitor, .geometry = geometry};
        schedulePendingDelivery();
    }

    void emitDropped(const SInteraction& interaction) {
        if (!interaction.sourceWasTiled || interaction.kind != "move" || !interaction.releasePosition || !g_droppedEvent)
            return;

        const auto window = interaction.window.lock();
        if (!Desktop::View::validMapped(window))
            return;

        const auto workspace = window->m_workspace;
        if (!workspace)
            return;

        emitEvent(g_droppedEvent, {window, workspace, interaction.releasePosition->x, interaction.releasePosition->y});
        if (const auto monitor = workspace->m_monitor.lock(); monitor && g_layoutManager)
            g_layoutManager->recalculateMonitor(monitor);
    }

    void emitFinished(const SInteraction& interaction) {
        if (!g_finishedEvent)
            return;

        const auto window = interaction.window.lock();
        if (!Desktop::View::validMapped(window))
            return;

        const auto geometry = window->layoutBox();
        emitEvent(g_finishedEvent, {
            window,
            interaction.kind,
            geometry.x,
            geometry.y,
            geometry.width,
            geometry.height,
        });
    }

    void captureRelease() {
        // Input precedes dragEnd, which clears the target and can warp the pointer.
        if (captureActiveInteraction() && g_pInputManager)
            g_interaction->releasePosition = g_pInputManager->getMouseCoordsInternal();
    }

    void scheduleDragEnd() {
        if (!g_interaction || !g_pEventLoopManager)
            return;

        // A new drag can start before idle. Keep each completed target separate
        // and deliver Lua callbacks outside the controller's dragEnd stack.
        cancelPendingDelivery();
        g_finished.push_back(std::move(*g_interaction));
        g_interaction.reset();
        if (g_finishSequence)
            return;

        g_finishSequence = g_pEventLoopManager->doLater([] {
            g_finishSequence = 0;
            auto finished = std::exchange(g_finished, {});
            for (auto& interaction : finished) {
                const auto window = interaction.window.lock();
                if (!Desktop::View::validMapped(window))
                    continue;
                deliverUpdate(interaction, {.monitor = window->m_monitor, .geometry = window->layoutBox()});
                emitFinished(interaction);
                emitDropped(interaction);
            }
        });
    }

    void cleanupPluginState() {
        if (g_finishSequence && g_pEventLoopManager)
            g_pEventLoopManager->removeDoLater(g_finishSequence);
        g_finishSequence = 0;
        cancelPendingDelivery();

        g_motionListener.reset();
        g_endedListener.reset();
        g_mouseButtonListener.reset();
        g_keyListener.reset();
        g_renderPreListener.reset();
        g_configPreReloadListener.reset();
        g_interaction.reset();
        g_finished.clear();
        g_targetEpoch.clear();

        if (g_handle && g_finishedEvent)
            HyprlandAPI::removeEvent(g_handle, g_finishedEvent->m_name);
        if (g_handle && g_updatedEvent)
            HyprlandAPI::removeEvent(g_handle, g_updatedEvent->m_name);
        if (g_handle && g_droppedEvent)
            HyprlandAPI::removeEvent(g_handle, g_droppedEvent->m_name);

        g_finishedEvent.reset();
        g_updatedEvent.reset();
        g_droppedEvent.reset();
        g_handle = nullptr;
    }

    class CPluginInitializationGuard final {
      public:
        CPluginInitializationGuard() = default;

        ~CPluginInitializationGuard() {
            if (m_active)
                cleanupPluginState();
        }

        CPluginInitializationGuard(const CPluginInitializationGuard&)            = delete;
        CPluginInitializationGuard& operator=(const CPluginInitializationGuard&) = delete;
        CPluginInitializationGuard(CPluginInitializationGuard&&)                 = delete;
        CPluginInitializationGuard& operator=(CPluginInitializationGuard&&)      = delete;

        void release() noexcept {
            m_active = false;
        }

      private:
        bool m_active = true;
    };

    // Config reloads replace Lua handlers without notifying already-loaded
    // plugins. Re-registering the custom events exposes them to the new Lua state.
    int rebindEvents(lua_State* state) {
        if (!g_handle || !g_finishedEvent || !g_updatedEvent || !g_droppedEvent) {
            lua_pushboolean(state, false);
            return 1;
        }

        HyprlandAPI::removeEvent(g_handle, g_finishedEvent->m_name);
        HyprlandAPI::removeEvent(g_handle, g_updatedEvent->m_name);
        HyprlandAPI::removeEvent(g_handle, g_droppedEvent->m_name);

        const bool finished = HyprlandAPI::addEvent(g_handle, g_finishedEvent);
        const bool updated  = HyprlandAPI::addEvent(g_handle, g_updatedEvent);
        const bool dropped  = HyprlandAPI::addEvent(g_handle, g_droppedEvent);
        if (!finished || !updated || !dropped) {
            if (finished)
                HyprlandAPI::removeEvent(g_handle, g_finishedEvent->m_name);
            if (updated)
                HyprlandAPI::removeEvent(g_handle, g_updatedEvent->m_name);
            if (dropped)
                HyprlandAPI::removeEvent(g_handle, g_droppedEvent->m_name);
        }

        lua_pushboolean(state, finished && updated && dropped);
        return 1;
    }

    int supportsUpdates(lua_State* state) {
        lua_pushboolean(state, true);
        return 1;
    }

    int supportsTargetHandles(lua_State* state) {
        lua_pushboolean(state, true);
        return 1;
    }

} // namespace

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    plugin_api::requireMatchingBuild("window-interaction-hooks");
    if (!g_layoutManager || !g_layoutManager->dragController() || !g_pEventLoopManager)
        throw std::runtime_error("window-interaction-hooks: drag controller or event loop unavailable");
    g_handle        = handle;
    g_targetEpoch   = makeTargetEpoch();
    g_finishedEvent = makeShared<Event::CEventBus::CCustomEvent>(
        "window_interaction_hooks.finished",
        std::vector{
            Event::CEventBus::CCustomEvent::TYPE_WINDOW,
            Event::CEventBus::CCustomEvent::TYPE_STRING,
            Event::CEventBus::CCustomEvent::TYPE_DOUBLE,
            Event::CEventBus::CCustomEvent::TYPE_DOUBLE,
            Event::CEventBus::CCustomEvent::TYPE_DOUBLE,
            Event::CEventBus::CCustomEvent::TYPE_DOUBLE,
        });
    g_updatedEvent = makeShared<Event::CEventBus::CCustomEvent>(
        "window_interaction_hooks.updated",
        std::vector{
            Event::CEventBus::CCustomEvent::TYPE_WINDOW,
            Event::CEventBus::CCustomEvent::TYPE_STRING,
            Event::CEventBus::CCustomEvent::TYPE_DOUBLE,
            Event::CEventBus::CCustomEvent::TYPE_DOUBLE,
            Event::CEventBus::CCustomEvent::TYPE_DOUBLE,
            Event::CEventBus::CCustomEvent::TYPE_DOUBLE,
        });
    g_droppedEvent = makeShared<Event::CEventBus::CCustomEvent>(
        "window_interaction_hooks.dropped",
        std::vector{
            Event::CEventBus::CCustomEvent::TYPE_WINDOW,
            Event::CEventBus::CCustomEvent::TYPE_WORKSPACE,
            Event::CEventBus::CCustomEvent::TYPE_DOUBLE,
            Event::CEventBus::CCustomEvent::TYPE_DOUBLE,
        });

    CPluginInitializationGuard cleanup;
    if (!HyprlandAPI::addEvent(handle, g_finishedEvent) || !HyprlandAPI::addEvent(handle, g_updatedEvent) || !HyprlandAPI::addEvent(handle, g_droppedEvent))
        throw std::runtime_error("window-interaction-hooks: failed to register interaction events");

    if (!HyprlandAPI::addLuaFunction(handle, "window_interaction_hooks", "rebind", rebindEvents) ||
        !HyprlandAPI::addLuaFunction(handle, "window_interaction_hooks", "supports_updates", supportsUpdates) ||
        !HyprlandAPI::addLuaFunction(handle, "window_interaction_hooks", "supports_target_handles", supportsTargetHandles) ||
        !HyprlandAPI::addLuaFunction(handle, "window_interaction_hooks", "capture_at_cursor", captureAtCursor) ||
        !HyprlandAPI::addLuaFunction(handle, "window_interaction_hooks", "capture_window", captureWindow) ||
        !HyprlandAPI::addLuaFunction(handle, "window_interaction_hooks", "resolve_target", resolveTarget)) {
        throw std::runtime_error("window-interaction-hooks: failed to register Lua functions");
    }

    g_configPreReloadListener = Event::bus()->m_events.config.preReload.listen([] { g_targetEpoch = makeTargetEpoch(); });
    auto& events = g_layoutManager->dragController()->m_events;
    g_motionListener = events.motion.listen([] { captureActiveInteraction(); });
    g_endedListener = events.ended.listen(scheduleDragEnd);
    g_mouseButtonListener = Event::bus()->m_events.input.mouse.button.listen([](const auto& event, auto&) {
        if (event.state == WL_POINTER_BUTTON_STATE_RELEASED)
            captureRelease();
    });
    g_keyListener = Event::bus()->m_events.input.keyboard.key.listen([](const auto& event, auto&) {
        if (event.state == WL_KEYBOARD_KEY_STATE_RELEASED)
            captureRelease();
    });
    g_renderPreListener   = Event::bus()->m_events.render.pre.listen([](PHLMONITOR monitor) { captureFrameUpdate(monitor); });

    const auto description = PLUGIN_DESCRIPTION_INFO{
        "window-interaction-hooks",
        "Emit frame-coalesced and completed interactive window move and resize events",
        "local",
        "0.3.0",
    };
    cleanup.release();
    return description;
}

APICALL EXPORT void PLUGIN_EXIT() {
    cleanupPluginState();
}
