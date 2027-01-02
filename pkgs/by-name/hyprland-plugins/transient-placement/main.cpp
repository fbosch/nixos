#include "transient_placement_policy.hpp"

#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowMetadata.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/layout/space/Space.hpp>
#include <hyprland/src/layout/target/Target.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include "../common/plugin_api.hpp"

#include <algorithm>
#ifdef TP_BENCHMARK
#include <chrono>
#include <cstdio>
#endif
#include <format>
#include <limits>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern "C" {
#include <lua.h>
}

namespace {

using namespace TransientPlacement;

RuleSet g_rules;
CHyprSignalListener g_openEarlyListener;
HANDLE g_pluginHandle = nullptr;
bool g_luaFunctionRegistered = false;

int fail(lua_State* state, std::string_view message) {
    lua_pushnil(state);
    lua_pushlstring(state, message.data(), message.size());
    return 2;
}

std::optional<size_t> denseArrayLength(lua_State* state, int index) {
    index = lua_absindex(state, index);
    if (lua_type(state, index) != LUA_TTABLE)
        return std::nullopt;

    const size_t length = lua_rawlen(state, index);
    size_t keyCount = 0;
    lua_pushnil(state);
    while (lua_next(state, index) != 0) {
        const bool validKey = lua_isinteger(state, -2) && lua_tointeger(state, -2) >= 1 &&
            static_cast<size_t>(lua_tointeger(state, -2)) <= length;
        lua_pop(state, 1);
        if (!validKey) {
            lua_pop(state, 1);
            return std::nullopt;
        }
        ++keyCount;
    }
    if (keyCount != length)
        return std::nullopt;

    for (size_t i = 1; i <= length; ++i) {
        lua_rawgeti(state, index, static_cast<lua_Integer>(i));
        const bool present = !lua_isnil(state, -1);
        lua_pop(state, 1);
        if (!present)
            return std::nullopt;
    }
    return length;
}

bool knownFields(lua_State* state, int index, std::initializer_list<std::string_view> fields) {
    index = lua_absindex(state, index);
    lua_pushnil(state);
    while (lua_next(state, index) != 0) {
        size_t length = 0;
        const char* key = lua_type(state, -2) == LUA_TSTRING ? lua_tolstring(state, -2, &length) : nullptr;
        const bool known = key && std::ranges::find(fields, std::string_view(key, length)) != fields.end();
        lua_pop(state, 1);
        if (!known) {
            lua_pop(state, 1);
            return false;
        }
    }
    return true;
}

bool stringField(lua_State* state, int index, const char* name, bool required, std::string& output) {
    index = lua_absindex(state, index);
    lua_pushstring(state, name);
    lua_rawget(state, index);
    if (lua_isnil(state, -1)) {
        lua_pop(state, 1);
        return !required;
    }
    if (lua_type(state, -1) != LUA_TSTRING) {
        lua_pop(state, 1);
        return false;
    }
    size_t length = 0;
    const char* value = lua_tolstring(state, -1, &length);
    output.assign(value, length);
    lua_pop(state, 1);
    return !output.empty() && output.find('\0') == std::string::npos;
}

bool booleanField(lua_State* state, int index, const char* name, bool& output) {
    index = lua_absindex(state, index);
    lua_pushstring(state, name);
    lua_rawget(state, index);
    if (lua_isnil(state, -1)) {
        lua_pop(state, 1);
        return true;
    }
    if (lua_type(state, -1) != LUA_TBOOLEAN) {
        lua_pop(state, 1);
        return false;
    }
    output = lua_toboolean(state, -1);
    lua_pop(state, 1);
    return true;
}

bool titlePrefixesField(lua_State* state, int index, std::vector<std::string>& output) {
    index = lua_absindex(state, index);
    lua_pushliteral(state, "child_title_prefixes");
    lua_rawget(state, index);
    if (lua_isnil(state, -1)) {
        lua_pop(state, 1);
        return true;
    }
    const auto length = denseArrayLength(state, -1);
    if (!length) {
        lua_pop(state, 1);
        return false;
    }
    const int arrayIndex = lua_absindex(state, -1);
    output.reserve(*length);
    for (size_t i = 1; i <= *length; ++i) {
        lua_rawgeti(state, arrayIndex, static_cast<lua_Integer>(i));
        if (lua_type(state, -1) != LUA_TSTRING) {
            lua_pop(state, 2);
            return false;
        }
        size_t valueLength = 0;
        const char* value = lua_tolstring(state, -1, &valueLength);
        std::string prefix(value, valueLength);
        lua_pop(state, 1);
        if (prefix.empty() || prefix.find('\0') != std::string::npos) {
            lua_pop(state, 1);
            return false;
        }
        output.push_back(std::move(prefix));
    }
    lua_pop(state, 1);
    return true;
}

bool parseConfiguration(lua_State* state, int index, std::vector<Rule>& output) {
    const auto length = denseArrayLength(state, index);
    if (!length)
        return false;

    index = lua_absindex(state, index);
    output.reserve(*length);
    for (size_t i = 1; i <= *length; ++i) {
        lua_rawgeti(state, index, static_cast<lua_Integer>(i));
        if (lua_type(state, -1) != LUA_TTABLE) {
            lua_pop(state, 1);
            return false;
        }
        const int ruleIndex = lua_absindex(state, -1);
        if (!knownFields(state, ruleIndex, {"parent_class", "child_class", "child_title_prefixes", "child_title_suffix",
                                            "infer_focused_parent", "no_anim"})) {
            lua_pop(state, 1);
            return false;
        }

        Rule rule;
        if (!stringField(state, ruleIndex, "parent_class", true, rule.parentClass) ||
            !stringField(state, ruleIndex, "child_class", true, rule.childClass) ||
            !titlePrefixesField(state, ruleIndex, rule.childTitlePrefixes) ||
            !stringField(state, ruleIndex, "child_title_suffix", false, rule.childTitleSuffix) ||
            !booleanField(state, ruleIndex, "infer_focused_parent", rule.inferFocusedParent) ||
            !booleanField(state, ruleIndex, "no_anim", rule.noAnim)) {
            lua_pop(state, 1);
            return false;
        }
        lua_pop(state, 1);
        output.push_back(std::move(rule));
    }
    return validRules(output);
}

bool hasExplicitPlacementPolicy(PHLWINDOW window) {
    const auto& staticRules = window->m_ruleApplicator->static_;
    const auto& traits = window->backend().traits();
    return staticRules.position.has_value() || staticRules.center.value_or(false) || staticRules.fullscreen.value_or(false) ||
        staticRules.maximize.value_or(false) || staticRules.fullscreenStateClient.value_or(0) != 0 ||
        staticRules.fullscreenStateInternal.value_or(0) != 0 || traits.fullscreen;
}

struct SizeProbe {
    std::string appID;
    std::string title;
    PHLWINDOWREF target;
    std::string report = "idle";
};

SizeProbe g_probe;
CHyprSignalListener g_openListener, g_openLateListener;

int probeSize(lua_State* state) {
    const int count = lua_gettop(state);
    if (count == 1 && lua_isnil(state, 1))
        g_probe = {};
    else if (count == 2 && lua_type(state, 1) == LUA_TSTRING && lua_type(state, 2) == LUA_TSTRING) {
        size_t appLength = 0, titleLength = 0;
        const auto app = lua_tolstring(state, 1, &appLength);
        const auto title = lua_tolstring(state, 2, &titleLength);
        if (!appLength || !titleLength || std::string_view(app, appLength).contains('\0') || std::string_view(title, titleLength).contains('\0'))
            return fail(state, "expected nonempty class and title without NUL");
        g_probe = {.appID = {app, appLength}, .title = {title, titleLength}, .target = {}, .report = "armed"};
    } else if (count != 0)
        return fail(state, "expected (), (nil), or (initial_class, initial_title)");

    lua_pushlstring(state, g_probe.report.data(), g_probe.report.size());
    return 1;
}

std::string dimensions(const std::optional<Vector2D>& size) {
    if (!size)
        return "unknown";
    const auto axis = [](double value) {
        return value == std::numeric_limits<double>::max() ? std::string("unbounded") : std::format("{}", value);
    };
    return axis(size->x) + "x" + axis(size->y);
}

void beginProbe(const PHLWINDOW& child) {
    if (g_probe.appID.empty() || child->metadata().initialAppID() != g_probe.appID || child->metadata().initialTitle() != g_probe.title)
        return;

    g_probe = {};
    if (child->m_ruleApplicator->noScreenShare().valueOrDefault())
        return;

    const auto& backend = child->backend();
    const auto hints = backend.geometryHints(Desktop::View::eBackendState::BACKEND_STATE_CURRENT);
    const auto parent = backend.parent();
    const bool visibleParent = parent && Desktop::View::validMapped(parent) && !parent->m_ruleApplicator->noScreenShare().valueOrDefault();
    // Wayland reportedSize is the acknowledged configure, not the client's committed geometry.
    g_probe.target = child;
    g_probe.report = std::format("acked={} client={} min={} max={} parent={} parent_size={} floating={} size_rule={}",
        backend.isX11() ? "n/a" : dimensions(backend.reportedSize()), dimensions(backend.geometry().box.size()),
        dimensions(hints.minSize), dimensions(hints.maxSize),
        parent ? "declared" : (backend.traits().transient ? "unresolved" : "none"),
        visibleParent ? dimensions(parent->layoutBox().size()) : "unknown", child->isFloating(),
        child->m_ruleApplicator->static_.size.has_value());
}

#ifdef TP_BENCHMARK
// Only the private benchmark build records timings. Emit after layout, outside the measured interval.
using Clock = std::chrono::steady_clock;
struct MapTiming {
    Clock::time_point start, selected, geometry, end;
    PHLWINDOWREF window;
};
MapTiming timing;
#endif

void sampleLayout(PHLWINDOW child) {
#ifdef TP_BENCHMARK
    const auto opened = Clock::now();
    if (child && timing.window.lock() == child) {
        const auto ns = [](auto a, auto b) { return std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count(); };
        std::fprintf(stderr, "TP_NS %lld %lld %lld %lld\n",
                     static_cast<long long>(ns(timing.start, timing.end)),
                     static_cast<long long>(ns(timing.start, timing.selected)),
                     static_cast<long long>(ns(timing.geometry, timing.end)),
                     static_cast<long long>(ns(timing.end, opened)));
    }
#endif
    if (child && g_probe.target.lock() == child)
        g_probe.report += " layout=" + dimensions(child->layoutBox().size());
}

void finishProbe(PHLWINDOW child) {
    if (!child || g_probe.target.lock() != child)
        return;
    if (child->m_ruleApplicator->noScreenShare().valueOrDefault()) {
        g_probe = {};
        return;
    }
    // window.open precedes fullscreen processing; openLate sees the resulting mode.
    const auto modes = Fullscreen::controller()->getFullscreenModes(child);
    g_probe.report += std::format(" opened={} fullscreen={} fullscreen_client={}", dimensions(child->layoutBox().size()),
                                  static_cast<int>(modes.internal), static_cast<int>(modes.client));
    g_probe.target.reset();
}

std::optional<Layout::SGeometryRequested> fittingGeometry(const PHLWINDOW& child, const Rect& visible,
                                                          const Vector2D& minimum, const Vector2D& maximum) {
    if (child->m_ruleApplicator->static_.size || child->backend().isX11() || child->m_ruleApplicator->persistentSize().valueOrDefault())
        return std::nullopt;

    const auto client = child->backend().geometry().box.size();
    if (client.x > paddedExtent(visible.width) || client.y > paddedExtent(visible.height))
        return std::nullopt;

    const auto desired = child->layoutTarget()->desiredGeometry();
    if (!desired)
        return std::nullopt;
    const auto fits = [](double size, double extent, double lower, double upper) {
        return size >= std::max(1.0, lower) && size <= std::min(upper, paddedExtent(extent));
    };
    if (!fits(desired->size.x, visible.width, minimum.x, maximum.x) || !fits(desired->size.y, visible.height, minimum.y, maximum.y))
        return std::nullopt;
    return *desired;
}

void onOpenEarly(PHLWINDOW child) {
    if (child && child->m_ruleApplicator)
        beginProbe(child);
    if (!child || !child->m_ruleApplicator || !child->layoutTarget() || !child->layoutTarget()->floating() ||
        !(child->m_state & Desktop::View::WINDOW_STATE_FIRST_MAP))
        return;

    const auto& rules = g_rules.rules();
    if (rules.empty())
        return;
    const std::string_view childClass = child->metadata().initialAppID();
    const std::string_view initialTitle = child->metadata().initialTitle();
    if (child->backend().traits().overrideRedirect)
        return;

    const auto declaredParentWindow = child->backend().parent();
    const bool hasDeclaredParent = declaredParentWindow || child->backend().traits().transient;
    ParentCandidate declaredParent{
        .declared = hasDeclaredParent,
        .className = declaredParentWindow ? std::optional<std::string_view>(declaredParentWindow->metadata().initialAppID()) : std::nullopt,
        .mapped = declaredParentWindow && Desktop::View::validMapped(declaredParentWindow),
        .hidden = declaredParentWindow && declaredParentWindow->isHidden(),
        .isChild = declaredParentWindow == child,
    };

    PHLWINDOW focusedWindow;
    ParentCandidate focusedParent{};
    // An unavailable declared parent also prevents focus inference.
    if (!hasDeclaredParent) {
        focusedWindow = Desktop::focusState()->window();
        const bool focusedMapped = focusedWindow && focusedWindow != child && Desktop::View::validMapped(focusedWindow) && !focusedWindow->isHidden();
        focusedParent = ParentCandidate{
            .className = focusedWindow ? std::optional<std::string_view>(focusedWindow->metadata().initialAppID()) : std::nullopt,
            .mapped = focusedMapped,
            .hidden = focusedWindow && focusedWindow->isHidden(),
            .isChild = focusedWindow == child,
        };
    }

    const auto selected = selectRule(rules, childClass, initialTitle, declaredParent, focusedParent);
#ifdef TP_BENCHMARK
    timing.selected = Clock::now();
#endif
    if (!selected)
        return;
    if (selected->rule && selected->rule->noAnim)
        child->m_ruleApplicator->noAnim().set(true, Desktop::Types::PRIORITY_SET_PROP);
    if (hasExplicitPlacementPolicy(child))
        return;

    const auto parentWindow = selected->source == ParentSource::DECLARED ? declaredParentWindow : focusedWindow;
    if (!parentWindow || !Desktop::View::validMapped(parentWindow))
        return;
    const auto monitor = child->m_monitor.lock();
    if (!monitor)
        return;

    // The target has not joined a space yet. Use the destination workspace's floating area.
    if (!child->m_workspace || !child->m_workspace->space())
        return;
    const auto box = parentWindow->layoutBox();
    const auto area = child->m_workspace->space()->workArea(true);
    const Rect work{area.x, area.y, area.w, area.h};
    const auto visible = intersection(Rect{box.x, box.y, box.w, box.h}, work);
    if (!visible)
        return;
#ifdef TP_BENCHMARK
    timing.geometry = Clock::now();
#endif
    auto& placement = child->m_ruleApplicator->static_;
    const auto target = child->layoutTarget();
    const auto minimum = target->minSize().value_or(Vector2D{1, 1});
    const auto maximum = target->maxSize().value_or(box.size());

    // Each expression creates a parser during layout. Only omit work Hyprland already resolves identically.
    const auto native = fittingGeometry(child, *visible, minimum, maximum);
    if (native && native->pos && native->pos->x == visible->x + (visible->width - native->size.x) / 2 &&
        native->pos->y == visible->y + (visible->height - native->size.y) / 2)
        return;

    auto expression = makePositionExpression(*visible, work, Point{monitor->m_position.x, monitor->m_position.y});
    if (!expression)
        return;

    if (!native) {
        const auto requested = placement.size.value_or(Math::SExpressionVec2{"window_w", "window_h"});
        placement.size = Math::SExpressionVec2{
            boundedExtent(requested.x, visible->width, minimum.x, maximum.x),
            boundedExtent(requested.y, visible->height, minimum.y, maximum.y),
        };
    }
    placement.position = Math::SExpressionVec2{std::move(expression->x), std::move(expression->y)};
}

int configure(lua_State* state) {
    if (lua_gettop(state) != 1 || lua_type(state, 1) != LUA_TTABLE)
        return fail(state, "expected one dense array of placement rules");

    std::vector<Rule> parsed;
    if (!parseConfiguration(state, 1, parsed))
        return fail(state, "invalid placement rules; expected dense exact-class rules with known fields only");
    if (!g_rules.replace(std::move(parsed)))
        return fail(state, "invalid placement rules");

    lua_pushboolean(state, true);
    return 1;
}

void cleanup() {
    g_openEarlyListener.reset();
    g_openListener.reset();
    g_openLateListener.reset();
    g_probe = {};
    g_rules.replace({});
    if (g_luaFunctionRegistered && g_pluginHandle) {
        HyprlandAPI::removeLuaFunction(g_pluginHandle, "transient_placement", "probe_size");
        HyprlandAPI::removeLuaFunction(g_pluginHandle, "transient_placement", "configure");
    }
    g_luaFunctionRegistered = false;
    g_pluginHandle = nullptr;
}

} // namespace

APICALL EXPORT std::string PLUGIN_API_VERSION() { return HYPRLAND_API_VERSION; }

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    plugin_api::requireMatchingBuild("transient-placement");
    g_pluginHandle = handle;
    if (!HyprlandAPI::addLuaFunction(handle, "transient_placement", "configure", configure)) {
        g_pluginHandle = nullptr;
        throw std::runtime_error("transient-placement: Lua API registration failed");
    }
    if (!HyprlandAPI::addLuaFunction(handle, "transient_placement", "probe_size", probeSize)) {
        HyprlandAPI::removeLuaFunction(handle, "transient_placement", "configure");
        g_pluginHandle = nullptr;
        throw std::runtime_error("transient-placement: size probe registration failed");
    }
    g_luaFunctionRegistered = true;
#ifdef TP_BENCHMARK
    g_openEarlyListener = Event::bus()->m_events.window.openEarly.listen([](PHLWINDOW child) {
        timing = {.window = child};
        timing.start = Clock::now();
        onOpenEarly(child);
        timing.end = Clock::now();
        if (timing.selected == Clock::time_point{})
            timing.selected = timing.end;
        if (timing.geometry == Clock::time_point{})
            timing.geometry = timing.end;
    });
#else
    g_openEarlyListener = Event::bus()->m_events.window.openEarly.listen(onOpenEarly);
#endif
    g_openListener = Event::bus()->m_events.window.open.listen(sampleLayout);
    g_openLateListener = Event::bus()->m_events.window.openLate.listen(finishProbe);
    return {"transient-placement", "Fit and center floating children inside their parent", "local", "0.4.1"};
}

APICALL EXPORT void PLUGIN_EXIT() { cleanup(); }
