# Hyprland plugins

This directory contains ten local Hyprland plugin packages used by this NixOS configuration.

| Plugin                                                  | Version | Purpose                                                          |
| ------------------------------------------------------- | ------- | ---------------------------------------------------------------- |
| [`adaptive-soft-shadow`](adaptive-soft-shadow/)         | 0.3.0   | Draw backdrop-adaptive window shadows.                           |
| [`anr-tag-ignore`](anr-tag-ignore/)                     | 0.1.0   | Reset ANR state for clients whose windows carry configured tags. |
| [`cursor-outline`](cursor-outline/)                     | 0.1.0   | Draw a configurable outline around the cursor silhouette.        |
| [`custom-layout-resize`](custom-layout-resize/)         | 0.5.0   | Drive custom tiled-layout resizing from native pointer motion.   |
| [`focus-animation`](focus-animation/)                   | 0.1.10  | Add a scale-based `windowsFocus` animation leaf.                 |
| [`inset-border`](inset-border/)                         | 0.3.0   | Draw focus-aware keylines inside window content.                 |
| [`persistent-position`](persistent-position/)           | 0.2.0   | Save opt-in floating positions and restore before initial layout. |
| [`pointer-edge-hooks`](pointer-edge-hooks/)             | 0.2.0   | Emit pointer zones relative to the bottom monitor edge.          |
| [`transient-placement`](transient-placement/)           | 0.4.1   | Fit and center floating children inside their parent.            |
| [`window-interaction-hooks`](window-interaction-hooks/) | 0.2.0   | Emit live and completed native window move and resize events.    |

All plugins are MIT-licensed and currently packaged for `x86_64-linux`.

## Compatibility

Hyprland does not provide a stable plugin ABI. Each plugin is built against the
Hyprland flake input and declares the public plugin API version expected by the
loader. Plugins that use private compositor APIs probe required runtime
capabilities where possible and fail or degrade when those capabilities are
unavailable. Rebuild these packages whenever the Hyprland input changes. Mixing
a plugin from one system generation with Hyprland from another is not
guaranteed to work.

The packages use Hyprland's Nixpkgs input and compiler environment, CMake,
and C++26. The shared builder lives in
[`mk-hyprland-plugin.nix`](mk-hyprland-plugin.nix). Each
package installs one shared library under `$out/lib`.

[`modules/desktop/hyprland.nix`](../../../modules/desktop/hyprland.nix) installs
the packages and publishes their library paths as session variables:

| Plugin                     | Session variable                       | Library                          |
| -------------------------- | -------------------------------------- | -------------------------------- |
| `adaptive-soft-shadow`     | `HYPR_ADAPTIVE_SOFT_SHADOW_PLUGIN`     | `libadaptive-soft-shadow.so`     |
| `anr-tag-ignore`           | `HYPR_ANR_TAG_IGNORE_PLUGIN`           | `libanr-tag-ignore.so`           |
| `cursor-outline`           | `HYPR_CURSOR_OUTLINE_PLUGIN`           | `libcursor-outline.so`           |
| `custom-layout-resize`     | `HYPR_CUSTOM_LAYOUT_RESIZE_PLUGIN`     | `libcustom-layout-resize.so`     |
| `focus-animation`          | `HYPR_FOCUS_ANIMATION_PLUGIN`          | `libfocus-animation.so`          |
| `inset-border`             | `HYPR_INSET_BORDER_PLUGIN`             | `libinset-border.so`             |
| `persistent-position`      | `HYPR_PERSISTENT_POSITION_PLUGIN`      | `libpersistent-position.so` |
| `transient-placement`      | `HYPR_TRANSIENT_PLACEMENT_PLUGIN` | `libtransient-placement.so` |
| `pointer-edge-hooks`       | `HYPR_POINTER_EDGE_HOOKS_PLUGIN`       | `libpointer-edge-hooks.so`       |
| `window-interaction-hooks` | `HYPR_WINDOW_INTERACTION_HOOKS_PLUGIN` | `libwindow-interaction-hooks.so` |

The production plugins have matching Lua integrations in the
[`dotfiles` repository](https://github.com/fbosch/dotfiles/tree/master/.config/hypr/plugins).
They load libraries with `hl.plugin.load()` and configure or subscribe to the
interfaces described below. `persistent-position` uses an explicit enable flag and loads its native v2 state before taking ownership.

## Building and testing

Run these from the repository root:

1. Run `just check-hyprland-plugins` to build all packaged libraries and run the
   focus-geometry, gradient, and position-state regression tests. This also runs as
   `checks.x86_64-linux.hyprland-plugins` during `nix flake check`.
2. Run `just configure-hyprland-plugins` before editing C++, and again after
   updating the Hyprland input. It configures all plugins in the matching Nix
   development shell and generates `build/compile_commands.json` for `.clangd`.
   The build directory is ignored by Git.

The tests use CTest and the C++ standard library, with no separate test
framework. They exercise production geometry-restoration logic and the shared
GLSL gradient arithmetic compiled as C++. They do not validate GPU output,
compositor callback timing, or Lua event ordering across reloads. Those still
need a separate Hyprland session for runtime testing. Neither recipe loads a
plugin or changes the running compositor.

## Renderer plugins

### `adaptive-soft-shadow`

[`adaptive-soft-shadow/main.cpp`](adaptive-soft-shadow/main.cpp) attaches a
soft-shadow decoration to mapped, decorated windows. It skips windows that
disable borders, decoration, or shadows.

Configuration uses the `plugin:adaptive_soft_shadow` namespace:

| Key            | Type     | Default      | Constraint                                                  |
| -------------- | -------- | ------------ | ----------------------------------------------------------- |
| `enabled`      | boolean  | `true`       | Enables the decoration.                                     |
| `range`        | integer  | `20`         | Shadow extent in logical pixels, from 1 to 80.              |
| `render_power` | integer  | `3`          | Falloff exponent, from 1 to 4.                              |
| `offset`       | vector   | `1 1`        | Finite logical-pixel offsets from -250 to 250 on each axis. |
| `strength`     | float    | `0.30`       | Shadow strength, from 0 to 1.                               |
| `active_strength`   | float    | `-1`         | Focused-window strength from 0 to 1; `-1` uses `strength`. |
| `inactive_strength` | float    | `-1`         | Unfocused-window strength from 0 to 1; `-1` uses `strength`. |
| `color`        | gradient | opaque black | Solid color or gradient with at most 10 colors.             |
| `blend_mode`   | string   | `soft-light` | Advanced blend equation.                                    |


`active_strength` and `inactive_strength` are selected from the focused window state. For example, `active_strength = 1` and `inactive_strength = 0.3` makes unfocused-window shadows less pronounced.
Strength changes follow Hyprland's `windows` animation settings. When
animations are disabled, the strength switches immediately.
`blend_mode` accepts `multiply`, `screen`, `overlay`, `darken`, `lighten`,
`color-dodge`, `color-burn`, `hard-light`, `soft-light`, `difference`,
`exclusion`, `hsl-hue`, `hsl-saturation`, `hsl-color`, or `hsl-luminosity`.
Invalid values are rejected.

Advanced blending requires the necessary OpenGL blend extensions. Unsupported
framebuffer formats, output transforms, mirror-copy paths, or missing blend
support use Hyprland's normal shadow renderer instead. The plugin reports the
capability fallback through a Hyprland notification. Gradients longer than 10
colors are truncated and reported once.

This plugin does not expose Lua functions or custom events.

### `cursor-outline`

[`cursor-outline/main.cpp`](cursor-outline/main.cpp) renders an alpha-dilated
outline around RGBA software cursor textures. It locks software cursor rendering
for eligible monitors while enabled.

Configuration uses the `plugin:cursor_outline` namespace:

| Key         | Type    | Default      | Constraint                                                                       |
| ----------- | ------- | ------------ | -------------------------------------------------------------------------------- |
| `thickness` | integer | `3`          | Logical pixels, from 1 to 4. The rendered radius is capped at 8 physical pixels. |
| `color`     | color   | `0xF56099C0` | Hyprland color value.                                                            |

Lua API under `hl.plugin.cursor_outline`:

| Function   | Result                                                 |
| ---------- | ------------------------------------------------------ |
| `toggle()` | Toggle the outline.                                    |
| `on()`     | Enable the outline and lock software cursors.          |
| `off()`    | Disable the outline and release software cursor locks. |

These functions return no values. The plugin requires Hyprland's OpenGL
renderer and only handles RGBA cursor textures. It skips mirrored, disabled,
and DPMS-off monitors. A shader initialization failure disables outline
rendering until the plugin is reloaded.

### `focus-animation`

[`focus-animation/main.cpp`](focus-animation/main.cpp) adds a `windowsFocus`
animation leaf beneath Hyprland's `windows` animation. Supported keyboard and
dispatcher focus changes scale the focused window from the configured `popin`
percentage to its full size while keeping it centered.

Lua API under `hl.plugin.focus_animation`:

| Function    | Result                                                         |
| ----------- | -------------------------------------------------------------- |
| `prepare()` | Recreate the `windowsFocus` leaf after a configuration reload. |

`prepare()` returns no values. It raises an error when the required animation
tree APIs or parent `windows` animation are unavailable.

The leaf starts with style `popin 96%`, speed `1`, and disabled state. A
configured `popin N%` start scale is clamped to 50 through 100 percent;
unsupported or malformed styles use 96 percent. No focus animation runs when
the window's position or size is already animated, or when the start scale is
100 percent. If a native position or size animation interrupts the effect,
the plugin stops scaling and restores geometry components that are not being
animated by Hyprland.

The implementation modifies Hyprland's internal animation tree because the
plugin API cannot add animation leaves. It initializes only when the animation
tree, its `windows` parent, and the animation manager are available; Hyprland's
plugin loader still validates the public plugin API version.

### `inset-border`

[`inset-border/main.cpp`](inset-border/main.cpp) draws a focus-aware keyline
inside the client area rather than adding another outer border.

Configuration uses the `plugin:inset_border` namespace:

| Key              | Type     | Default      | Constraint                                                 |
| ---------------- | -------- | ------------ | ---------------------------------------------------------- |
| `enabled`        | boolean  | `true`       | Enables the decoration.                                    |
| `thickness`      | integer  | `1`          | Logical pixels, from 1 to 4.                               |
| `inset`          | integer  | `0`          | Distance from the client edge, from 0 to 8 logical pixels. |
| `active_color`   | gradient | `0x73FFFFFF` | Color for the focused window.                              |
| `inactive_color` | gradient | `0x1AFFFFFF` | Color for unfocused windows.                               |
| `blend_mode`     | string   | `normal`     | Keyline blend equation.                                    |

`blend_mode` accepts `normal` and every advanced mode listed for
`adaptive-soft-shadow`. Invalid values are rejected. Advanced gradients are
limited to 10 colors.

Normal blending uses Hyprland's standard border pass. Advanced blending needs
framebuffer-fetch or texture-barrier support and an internal Hyprland transform
hook. Missing capabilities, unsupported framebuffer formats, opaque targets,
or mirror-copy rendering fall back to normal blending. Hook and capability
failures are reported through Hyprland notifications.

This plugin does not expose Lua functions or custom events.

## Policy plugins

### `anr-tag-ignore`

[`anr-tag-ignore/main.cpp`](anr-tag-ignore/main.cpp) hooks Hyprland's internal
ANR timer. Before and after each normal ANR pass, it resets missed pings, closes
an existing ANR dialog, and clears the unresponsive tint for matching clients.
A client matches only when every mapped window belonging to it carries at least
one configured ignored tag.

Configuration uses the `plugin:anr_tag_ignore` namespace:

| Key            | Type   | Default | Constraint                                                            |
| -------------- | ------ | ------- | --------------------------------------------------------------------- |
| `ignored_tags` | string | empty   | Comma-separated window tag names. Whitespace around names is ignored. |

The dotfiles config sets `ignored_tags` to `intentionally-frozen`. The gaming
watchdog adds that tag before `wl-freeze` stops a process, then resumes the
process before removing the tag.

This plugin hooks the private `CANRManager::onTick()` method because Hyprland
does not expose an ANR interception API. The plugin locates the function at
runtime and only installs the hook when the expected signature is present.

### `transient-placement`

[`transient-placement/main.cpp`](transient-placement/main.cpp) fits floating children inside their declared or inferred parent at first layout. It leaves floating state, fullscreen and monitor routing to Hyprland. Explicit position, center and fullscreen rules take precedence. XWayland override-redirect windows keep their own placement.

Lua API under `hl.plugin.transient_placement`:

| Function           | Result                                                   |
| ------------------ | -------------------------------------------------------- |
| `configure(rules)` | Replace the ordered rule set and return `true`.          |
| `probe_size(class, title)` | Arm a one-shot size probe for an exact initial class and title. |
| `probe_size()` | Return `idle`, `armed`, or the latest size report. |
| `probe_size(nil)` | Cancel the probe and clear the report. |

Each rule requires nonempty `parent_class` and `child_class` values. The plugin compares them exactly against the initial window classes. `child_title_prefixes` matches any prefix in a dense array. `child_title_suffix` matches a nonempty literal suffix, such as ` Properties`. If both filters are present, the initial title must satisfy both. `infer_focused_parent` and `no_anim` default to `false`.

With a nonempty configuration, floating children with a mapped, visible declared parent need no matching rule. The immediate parent takes precedence, including for nested dialogs. An unavailable declared parent blocks inference. Only a matching rule with `infer_focused_parent` can select the focused window when no parent is declared. Automatic placement alone does not suppress animation.

During `window.openEarly`, the plugin intersects the parent layout box with the destination workspace's floating work area. This accounts for monitor origin, reserved areas, and floating gaps. With no overlap, the plugin leaves geometry alone. Otherwise it limits the native or configured size to leave 24 logical pixels on each side of the intersection. Minimum sizes take priority, and axes of 48 pixels or less get no padding. Hyprland centers the resulting size in the intersection and keeps it within the work area when possible. The plugin does not restrict subsequent resizing.

On Wayland, a native size that fits needs no size expression. If Hyprland already proposes the exact centered position, the plugin skips both expressions. Explicit and persisted sizes, XWayland clients, and oversized children keep the full calculation. The CMake option `TP_BENCHMARK` enables per-map timings for private test builds only. Leave it off for deployment.

Invalid parent or monitor geometry leaves placement unchanged. `no_anim = true` sets Hyprland's no-animation property at set-property priority for the matched window. That policy remains in effect after placement and plugin unload.

`configure({})` disables placement. Malformed input or unknown fields return `nil, error` without replacing the active rule set. Call `configure(rules)` during each config execution after confirming that the plugin is loaded. Hyprland re-registers plugin Lua functions after config reloads, so this plugin needs no custom-event rebind.

## Interaction plugins

### `custom-layout-resize`

[`custom-layout-resize/main.cpp`](custom-layout-resize/main.cpp) sends native
pointer updates directly to the captured window's workspace layout. The target
stays fixed until release, even if focus changes or the pointer crosses another
window. Lua still owns ratio adjustment, minimum sizes, and persistence.

Lua API under `hl.plugin.custom_layout_resize`:

| Function                                                              | Result                                                                    |
| --------------------------------------------------------------------- | ------------------------------------------------------------------------- |
| `start(ultrawideLayout, portraitLayout, portraitMonitor, blockedTag)` | Returns `started, handled`.                                               |
| `stop()`                                                              | Returns whether a resize session was active.                              |
| `supports_direct_updates()`                                           | Returns `true` for native workspace-scoped update delivery.              |

All four `start()` arguments are strings. The plugin resizes vertically for the
named portrait layout. For the named ultrawide layout, it resizes vertically on
`portraitMonitor` and horizontally elsewhere. Floating windows, unsupported
layouts, and windows carrying `blockedTag` are ineligible.

`start()` distinguishes three outcomes:

| Return values  | Meaning                                                |
| -------------- | ------------------------------------------------------ |
| `false, false` | Required compositor state is unavailable.              |
| `false, true`  | The compositor is ready, but the target is ineligible. |
| `true, true`   | The resize session started.                            |

The plugin calls the captured workspace's layout message handler with one of
these addressed commands. No Lua event subscription or dispatcher relay is needed:

```text
resize-x-at address:0x<window> <left|right> <coordinate>
resize-y-at address:0x<window> <up|down> <coordinate>
```

Pointer motion queues the latest position; delivery runs on the captured target
monitor's next eligible frame. Updates retain the rounded refresh-derived rate
limit, clamped between 6 and 17 milliseconds, and coordinate deduplication. An
armed one-shot deadline delivers pending motion after at most two rate-limit
intervals, including when the output stops rendering. Further motion does not
postpone that deadline. These are scheduling deadlines, not hard real-time bounds
when the compositor's event loop is blocked.

Frame coalescing can deliver fewer intermediate updates than pointer-driven
routing, including skipped frames when the rounded rate limit has not elapsed.
`stop()` sends the final position before `save-resize`. Closing, floating, moving
workspace, or changing the captured layout cancels delivery. Configuration reload
and plugin unload cancel without saving and disarm the deadline.

The Lua adapter requires `supports_direct_updates()` before starting a session.
Update the native plugin and Lua adapter together. Hyprland restores the plugin's
Lua functions after config reload, so this version needs no event rebind.

### `pointer-edge-hooks`

[`pointer-edge-hooks/main.cpp`](pointer-edge-hooks/main.cpp) classifies the
pointer by its vertical distance from the bottom of the current monitor.

Lua API under `hl.plugin.pointer_edge_hooks`:

| Function                              | Result                                                                      |
| ------------------------------------- | --------------------------------------------------------------------------- |
| `start(showThreshold, hideThreshold)` | Start tracking and return whether the initial zone was posted.              |
| `stop()`                              | Stop tracking and return whether tracking was active.                       |
| `sync()`                              | Force the current zone to be posted and return whether a monitor was found. |

Thresholds are integers measured in logical pixels. `showThreshold` must be
non-negative and `hideThreshold` must be greater than `showThreshold`. The
internal defaults are 20 and 60.

The plugin posts one Socket2 event, `pointeredgezone>>zone,monitor-id`, where
`zone` is `show`, `neutral`, or `hide` and `monitor-id` is Hyprland's numeric
monitor ID. For example, `pointeredgezone>>show,1`. `show` covers distances
through `showThreshold`, `neutral` covers distances through `hideThreshold`,
and larger distances produce `hide`. Mouse movement emits only when the zone
or monitor ID changes; `start()` and `sync()` force a sample. Stopping or
unloading posts `neutral` for the last tracked monitor. When that monitor is
removed or the pointer leaves all monitor rectangles, the plugin clears its
cached zone and posts `neutral`; monitor addition, removal, and layout changes
also resample.

The Waybar daemon subscribes to Socket2 before calling `sync()`, and requests
another snapshot after reconnecting. Socket2 does not replay events; in the
matching Hyprland 5a78b5e source it disconnects a subscriber after 64 queued
events. The daemon resets its pointer zone on disconnect or monitor removal;
repeated snapshots of the same zone do not restart visibility deadlines. The
daemon buffers fragmented Socket2 lines and drains bursts from the stream.

### `window-interaction-hooks`

[`window-interaction-hooks/main.cpp`](window-interaction-hooks/main.cpp) observes
Hyprland's native interactive move and resize controller. After the drag
threshold is reached, it streams deduplicated geometry updates and emits a final
completion event when the controller releases its target.

Lua API under `hl.plugin.window_interaction_hooks`:

| Function             | Result                                                                      |
| -------------------- | --------------------------------------------------------------------------- |
| `rebind()`           | Re-registers all three custom events and returns whether registration succeeded. |
| `supports_updates()` | Returns `true` when live update delivery is available.                      |
| `supports_target_handles()` | Returns `true` when native target capture and resolution are available. |
| `capture_at_cursor()` | Returns a core weak-window userdata and opaque epoch string, or `nil` when no mapped window is hit. |
| `capture_window(window)` | Captures a supplied core window userdata with the current epoch, or returns `nil` for an absent/unmapped window. |
| `resolve_target(window, epoch)` | Returns the same mapped core window, or `nil` after closure or generation invalidation. |

Cursor capture uses Hyprland's native hit-tester, including stacking, floating
windows, pinned windows, and the current workspace. It never falls back to the
active window; Lua chooses that fallback explicitly. Handles retain core weak
window references rather than plugin-owned userdata or numeric-address lookups.
Config reload and plugin teardown invalidate the epoch. Lua still chooses the
action and owns PiP behavior, restrictions, geometry, and layout policy.

The plugin emits `window_interaction_hooks.updated` and
`window_interaction_hooks.finished` with the same fields in order:

| Position | Field    | Type   | Value                                     |
| -------- | -------- | ------ | ----------------------------------------- |
| 1        | `window` | window | The affected Hyprland window.             |
| 2        | `kind`   | string | `move` or `resize`.                       |
| 3        | `x`      | double | Current or final layout-box x coordinate. |
| 4        | `y`      | double | Current or final layout-box y coordinate. |
| 5        | `width`  | double | Current or final layout-box width.        |
| 6        | `height` | double | Current or final layout-box height.       |

Live updates are captured from `render.pre` for the interacted window's current
monitor after Hyprland applies pointer-driven geometry. At most one changed
layout box is retained per render cycle, and unchanged geometry is discarded.
Lua callbacks and Socket2 writes are queued for the next event-loop turn rather
than running inside the render callback. This follows the monitor's actual frame
scheduling instead of applying a hardcoded or calculated millisecond interval.

When an interaction ends, any pending or newer final geometry is delivered
before `window_interaction_hooks.finished`, preserving update-before-finish
ordering even when the release occurs before an idle delivery.

After a native move ends, `window_interaction_hooks.dropped` emits only for a
mapped window that began as tiled and crossed the native drag threshold. Resizes,
originally floating windows, and interactions that end before the threshold do not
emit this event. The callback receives `(window, destination_workspace, x, y)`;
`x` and `y` are the captured release coordinates, and the workspace comes from
the affected window after the native interaction settles. Lua consumers own
layout policy and target the supplied window/workspace rather than current focus;
the native hook recalculates that workspace after listeners record their request.

`rebind()` re-registers the updated, finished, and dropped events after config
reload. The existing Socket2 update event and its payload are unchanged.

The same update is mirrored to Socket2 for long-lived external consumers:

```text
windowinteractionupdated>>0x<window>,<move|resize>,<monitor-id>,<x>,<y>,<width>,<height>
```

The plugin recognizes normal moves and normal, forced-ratio, and
blocked-ratio resizes. It ignores other mouse-bind modes and does not emit if
the captured window is unmapped before delivery or completion.

Call `rebind()` after a config reload so the new Lua state receives both custom
events.

### `persistent-position`

[`persistent-position/README.md`](persistent-position/README.md) documents the native geometry/PiP API, durable state, capture rules, and runtime-checked hooks.

## Reload behavior

Loading a plugin can cause Hyprland to reload its configuration. The dotfiles
integrations account for that reload before applying plugin configuration or
calling Lua functions.

Custom events belong to the Lua state in which they were registered. After a
configuration reload, call `rebind()` on:

- `hl.plugin.custom_layout_resize`
- `hl.plugin.window_interaction_hooks`

Call `hl.plugin.focus_animation.prepare()` after reload to restore its animation
leaf. Renderer plugin configuration is read from the current Hyprland config
state and does not need a separate rebind call.
