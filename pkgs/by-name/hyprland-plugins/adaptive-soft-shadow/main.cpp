#include <hyprland/src/animation/AnimationManager.hpp>
#include <hyprland/src/config/shared/animation/AnimationTree.hpp>
#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/config/shared/complex/ComplexDataTypes.hpp>
#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/config/values/types/FloatValue.hpp>
#include <hyprland/src/config/values/types/GradientValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>
#include <hyprland/src/config/values/types/StringValue.hpp>
#include <hyprland/src/config/values/types/Vec2Value.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include "../common/plugin_api.hpp"
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/WindowRenderPresentation.hpp>
#include <hyprland/src/render/Shader.hpp>
#include <hyprland/src/render/decorations/IHyprWindowDecoration.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprutils/utils/ScopeGuard.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <expected>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "gradient_shader.hpp"

using namespace Render;
using namespace Render::GL;

namespace {

    constexpr int   DEFAULT_RANGE             = 20;
    constexpr int   DEFAULT_RENDER_POWER      = 3;
    constexpr float DEFAULT_STRENGTH          = 0.30F;
    constexpr float STATE_STRENGTH_FALLBACK   = -1.F;
    constexpr int   MAXIMUM_RANGE             = 80;
    constexpr float MAXIMUM_OFFSET            = 250.F;
    constexpr size_t MAXIMUM_GRADIENT_COLORS  = 10;

    struct SBlendMode {
        std::string_view name;
        GLenum          equation;
    };

    constexpr SBlendMode DEFAULT_BLEND_MODE{"soft-light", GL_SOFTLIGHT_KHR};
    constexpr std::array BLEND_MODES{
        SBlendMode{"multiply", GL_MULTIPLY_KHR},
        SBlendMode{"screen", GL_SCREEN_KHR},
        SBlendMode{"overlay", GL_OVERLAY_KHR},
        SBlendMode{"darken", GL_DARKEN_KHR},
        SBlendMode{"lighten", GL_LIGHTEN_KHR},
        SBlendMode{"color-dodge", GL_COLORDODGE_KHR},
        SBlendMode{"color-burn", GL_COLORBURN_KHR},
        SBlendMode{"hard-light", GL_HARDLIGHT_KHR},
        DEFAULT_BLEND_MODE,
        SBlendMode{"difference", GL_DIFFERENCE_KHR},
        SBlendMode{"exclusion", GL_EXCLUSION_KHR},
        SBlendMode{"hsl-hue", GL_HSL_HUE_KHR},
        SBlendMode{"hsl-saturation", GL_HSL_SATURATION_KHR},
        SBlendMode{"hsl-color", GL_HSL_COLOR_KHR},
        SBlendMode{"hsl-luminosity", GL_HSL_LUMINOSITY_KHR},
    };

    constexpr std::string_view VERTEX_SHADER = R"GLSL(#version 300 es

uniform mat3 proj;

in vec2 pos;
in vec2 texcoord;

out vec2 v_texcoord;

void main() {
    gl_Position = vec4(proj * vec3(pos, 1.0), 1.0);
    v_texcoord = texcoord;
}
)GLSL";

    constexpr std::string_view FRAGMENT_SHADER_HEADER = R"GLSL(#version 300 es
#extension GL_KHR_blend_equation_advanced : require

precision highp float;

)GLSL";

    constexpr std::string_view FRAGMENT_SHADER_BODY = R"GLSL(layout(blend_support_all_equations) out;

in vec2 v_texcoord;

uniform vec2 topLeft;
uniform vec2 bottomRight;
uniform vec2 windowTopLeft;
uniform vec2 windowBottomRight;
uniform vec2 fullSize;
uniform vec4 radius;
uniform float roundingPower;
uniform float range;
uniform float shadowPower;
uniform vec4 thick;
uniform float alpha;
uniform int gradientLength;
uniform vec4 gradient[10];
uniform float angle;

layout(location = 0) out vec4 fragColor;

vec4 okLabAToSrgb(vec4 lab) {
    float l_ = lab.x + lab.y * 0.3963377774 + lab.z * 0.2158037573;
    float m_ = lab.x - lab.y * 0.1055613458 - lab.z * 0.0638541728;
    float s_ = lab.x - lab.y * 0.0894841775 - lab.z * 1.2914855480;

    float l = l_ * l_ * l_;
    float m = m_ * m_ * m_;
    float s = s_ * s_ * s_;
    vec3 linear = vec3(
        l * 4.0767416621 - m * 3.3077115913 + s * 0.2309699292,
        -l * 1.2684380046 + m * 2.6097574011 - s * 0.3413193965,
        -l * 0.0041960863 - m * 0.7034186147 + s * 1.7076147010
    );
    return vec4(pow(max(linear, vec3(0.0)), vec3(1.0 / 2.2)), lab.a);
}

vec4 gradientColor(vec2 normalizedCoord) {
    if (gradientLength <= 0)
        return vec4(0.0);
    if (gradientLength == 1)
        return okLabAToSrgb(gradient[0]);

    float progress = gradientProgress(normalizedCoord.x, normalizedCoord.y, angle, gradientLength);
    int lower = int(floor(progress));
    int upper = min(lower + 1, gradientLength - 1);
    vec4 color = mix(gradient[lower], gradient[upper], progress - float(lower));
    return okLabAToSrgb(color);
}

float distanceWithPower(vec2 delta, float power) {
    return pow(pow(abs(delta.x), power) + pow(abs(delta.y), power), 1.0 / power);
}

float cornerAlpha(float distanceToCorner, float cornerRadius) {
    float outerRadius = range + cornerRadius;
    if (distanceToCorner > outerRadius)
        return 0.0;
    if (distanceToCorner <= outerRadius - range)
        return 1.0;
    return pow((outerRadius - distanceToCorner) / range, shadowPower);
}

float cornerRadiusAt(vec4 radii, vec2 position) {
    vec2 row = mix(radii.xy, radii.wz, step(0.0, position.y));
    return mix(row.x, row.y, step(0.0, position.x));
}

bool pointInRoundedRect(vec2 point, vec2 rectTopLeft, vec2 rectBottomRight, vec4 radii) {
    if (point.x < rectTopLeft.x || point.x > rectBottomRight.x || point.y < rectTopLeft.y || point.y > rectBottomRight.y)
        return false;
    float cornerRadius = cornerRadiusAt(radii, point - (rectTopLeft + rectBottomRight) * 0.5);
    if (cornerRadius <= 0.0)
        return true;

    cornerRadius = min(cornerRadius, min((rectBottomRight.x - rectTopLeft.x) * 0.5, (rectBottomRight.y - rectTopLeft.y) * 0.5));
    vec2 innerTopLeft = rectTopLeft + vec2(cornerRadius);
    vec2 innerBottomRight = rectBottomRight - vec2(cornerRadius);
    if (point.x >= innerTopLeft.x && point.x <= innerBottomRight.x)
        return true;
    if (point.y >= innerTopLeft.y && point.y <= innerBottomRight.y)
        return true;

    vec2 delta;
    delta.x = point.x < innerTopLeft.x ? innerTopLeft.x - point.x : point.x - innerBottomRight.x;
    delta.y = point.y < innerTopLeft.y ? innerTopLeft.y - point.y : point.y - innerBottomRight.y;
    return distanceWithPower(delta, roundingPower) <= cornerRadius;
}

void main() {
    vec2 pixel = fullSize * v_texcoord;
    vec2 fromCenter = pixel - (topLeft + bottomRight) * 0.5;
    float cornerRadius = cornerRadiusAt(radius, fromCenter);
    vec2 cornerDelta = abs(fromCenter) - ((bottomRight - topLeft) * 0.5 - cornerRadius);
    float mask = 1.0;

    if (min(cornerDelta.x, cornerDelta.y) > 0.0) {
        mask = cornerAlpha(distanceWithPower(cornerDelta, roundingPower), cornerRadius);
    } else {
        float edgeDistance = min(min(pixel.y, fullSize.y - pixel.y), min(pixel.x, fullSize.x - pixel.x));
        if (edgeDistance < range)
            mask = pow(edgeDistance / range, shadowPower);
    }

    if (pointInRoundedRect(pixel, windowTopLeft, windowBottomRight, thick))
        discard;

    float coverage = alpha * mask;
    if (coverage <= 0.0)
        discard;

    vec4 color = gradientColor(v_texcoord);
    color.a *= coverage;
    color.rgb *= color.a;
    fragColor = color;
}
)GLSL";

    HANDLE                          g_handle = nullptr;
    SP<Config::Values::CBoolValue>     g_enabled;
    SP<Config::Values::CIntValue>      g_range;
    SP<Config::Values::CIntValue>      g_renderPower;
    SP<Config::Values::CVec2Value>     g_offset;
    SP<Config::Values::CFloatValue>    g_strength;
    SP<Config::Values::CFloatValue>    g_activeStrength;
    SP<Config::Values::CFloatValue>    g_inactiveStrength;
    SP<Config::Values::CGradientValue> g_color;
    SP<Config::Values::CStringValue>   g_blendMode;
    SP<CShader>                        g_advancedBlendShader;
    CHyprSignalListener                g_windowOpenListener;
    bool                               g_capabilitiesChecked  = false;
    bool                               g_advancedBlendSupported = false;
    bool                               g_gradientLimitWarned    = false;

    std::optional<GLenum> blendEquationFor(std::string_view name) {
        const auto mode = std::ranges::find(BLEND_MODES, name, &SBlendMode::name);
        if (mode == BLEND_MODES.end())
            return std::nullopt;
        return mode->equation;
    }

    std::expected<void, std::string> validateBlendMode(const Config::STRING& value) {
        if (blendEquationFor(value).has_value())
            return {};
        return std::unexpected(
            "expected one of: multiply, screen, overlay, darken, lighten, color-dodge, color-burn, hard-light, soft-light, difference, exclusion, hsl-hue, "
            "hsl-saturation, hsl-color, hsl-luminosity");
    }

    std::expected<void, std::string> validateOffset(const Config::VEC2& value) {
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || std::abs(value.x) > MAXIMUM_OFFSET || std::abs(value.y) > MAXIMUM_OFFSET)
            return std::unexpected("components must be finite and between -250 and 250");
        return {};
    }

    GLenum blendEquation() {
        return blendEquationFor(g_blendMode->value()).value_or(DEFAULT_BLEND_MODE.equation);
    }

    constexpr bool sourceOverEquivalentForSolidBlack(GLenum equation) {
        return equation == GL_MULTIPLY_KHR || equation == GL_DARKEN_KHR || equation == GL_HARDLIGHT_KHR;
    }

    bool isSolidBlack(const Config::CGradientValueData& color) {
        if (color.m_colors.size() != 1)
            return false;

        const auto& solid = color.m_colors.front();
        return solid.r == 0.0 && solid.g == 0.0 && solid.b == 0.0;
    }

    float normalizedGradientAngle(float angle) {
        if (!std::isfinite(angle))
            return 0.F;

        constexpr auto FULL_ROTATION = 2.F * std::numbers::pi_v<float>;
        angle = std::fmod(angle, FULL_ROTATION);
        return angle < 0.F ? angle + FULL_ROTATION : angle;
    }

    size_t gradientColorCount(const Config::CGradientValueData& color) {
        return std::min(color.m_colorsOkLabA.size() / 4, MAXIMUM_GRADIENT_COLORS);
    }

    void warnAboutTruncatedGradient(const Config::CGradientValueData& color) {
        if (g_gradientLimitWarned || color.m_colors.size() <= MAXIMUM_GRADIENT_COLORS)
            return;

        g_gradientLimitWarned = true;
        HyprlandAPI::addNotification(g_handle, "adaptive-soft-shadow: gradients are limited to 10 colors", CHyprColor{1.F, 0.7F, 0.2F, 1.F}, 5000.F);
    }

    int shadowRange() {
        return std::clamp(static_cast<int>(g_range->value()), 1, MAXIMUM_RANGE);
    }

    int renderPower() {
        return std::clamp(static_cast<int>(g_renderPower->value()), 1, 4);
    }

    float configuredStrength(PHLWINDOW window) {
        const auto stateStrength = window == Desktop::focusState()->window() ? g_activeStrength->value() : g_inactiveStrength->value();
        const auto configuredStrength = stateStrength == STATE_STRENGTH_FALLBACK ? g_strength->value() : stateStrength;
        return std::clamp(static_cast<float>(configuredStrength), 0.F, 1.F);
    }

    Vector2D shadowOffset() {
        const auto offset = g_offset->value();
        return {offset.x, offset.y};
    }

    bool hasExtension(std::string_view requested) {
        GLint count = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &count);
        for (GLint index = 0; index < count; ++index) {
            const auto* extension = rc<const char*>(glGetStringi(GL_EXTENSIONS, index));
            if (extension && requested == extension)
                return true;
        }
        return false;
    }

    bool ensureAdvancedBlendShader() {
        if (g_capabilitiesChecked)
            return g_advancedBlendSupported;

        g_capabilitiesChecked = true;
        if (!Render::GL::g_pHyprOpenGL || !hasExtension("GL_KHR_blend_equation_advanced") || !hasExtension("GL_KHR_blend_equation_advanced_coherent") ||
            glIsEnabled(GL_BLEND_ADVANCED_COHERENT_KHR) != GL_TRUE) {
            HyprlandAPI::addNotification(g_handle, "adaptive-soft-shadow: advanced blending unavailable; using neutral shadows", CHyprColor{1.F, 0.7F, 0.2F, 1.F}, 5000.F);
            return false;
        }

        g_advancedBlendShader = makeShared<CShader>();
        const auto fragmentShader = std::string(FRAGMENT_SHADER_HEADER) + std::string(gradient_shader::source) + std::string(FRAGMENT_SHADER_BODY);
        g_advancedBlendSupported = g_advancedBlendShader->createProgram(std::string(VERTEX_SHADER), fragmentShader, true, true);
        if (!g_advancedBlendSupported) {
            g_advancedBlendShader.reset();
            HyprlandAPI::addNotification(g_handle, "adaptive-soft-shadow: shader failed; using neutral shadows", CHyprColor{1.F, 0.3F, 0.3F, 1.F}, 5000.F);
        }

        return g_advancedBlendSupported;
    }

    struct SAdaptiveShadowRenderData {
        bool               valid = false;
        CBox               fullBox;
        float              rounding;
        float              roundingPower = 2.F;
        int                range         = 0;
    };

    class CAdaptiveSoftShadowDecoration;

    class CAdaptiveSoftShadowPassElement final : public IPassElement {
      public:
        struct SData {
            WP<CAdaptiveSoftShadowDecoration> decoration;
            float                             alpha = 1.F;
            Render::SWindowRenderPresentation presentation;
        };

        explicit CAdaptiveSoftShadowPassElement(const SData& data) : m_data(data) {}

        std::vector<UP<IPassElement>> draw(Render::CRenderContext& ctx) override;

        bool needsLiveBlur(Render::CRenderContext&) override {
            return false;
        }

        bool needsPrecomputeBlur(Render::CRenderContext&) override {
            return false;
        }

        const char* passName() override {
            return "CAdaptiveSoftShadowPassElement";
        }

        ePassElementType type() override {
            return EK_CUSTOM;
        }

      private:
        SData m_data;
    };

    class CAdaptiveSoftShadowDecoration final : public IHyprWindowDecoration {
      public:
        explicit CAdaptiveSoftShadowDecoration(PHLWINDOW window) : IHyprWindowDecoration(window), m_window(window) {
            updateWindow(window);
        }

        // Hyprland assigns self() after construction, before initializing animations.
        void initializeAnimations() override {
            updateStrength(m_window.lock());
        }

        ~CAdaptiveSoftShadowDecoration() override {
            damageEntire();
        }

        SDecorationPositioningInfo getPositioningInfo() override {
            SDecorationPositioningInfo info;
            info.policy         = DECORATION_POSITION_ABSOLUTE;
            info.desiredExtents = m_extents;
            info.edges          = DECORATION_EDGE_BOTTOM | DECORATION_EDGE_LEFT | DECORATION_EDGE_RIGHT | DECORATION_EDGE_TOP;
            m_reportedExtents   = m_extents;
            return info;
        }

        void onPositioningReply(const SDecorationPositioningReply&) override {
            updateWindow(m_window.lock());
        }

        void draw(Render::CRenderContext& ctx, PHLMONITOR, const float& alpha, const Render::SWindowRenderPresentation& presentation) override {
            const auto self = dynamicPointerCast<CAdaptiveSoftShadowDecoration>(IHyprWindowDecoration::self());
            if (!self)
                return;

            IHyprRenderer::addPassElement(ctx, makeUnique<CAdaptiveSoftShadowPassElement>(CAdaptiveSoftShadowPassElement::SData{.decoration = self, .alpha = alpha, .presentation = presentation}));
        }

        eDecorationType getDecorationType() override {
            return DECORATION_CUSTOM;
        }

        void updateWindow(PHLWINDOW window) override {
            if (!window)
                return;

            m_lastWindowPos          = window->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            m_lastWindowSize         = window->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            m_lastWindowBoxWithDecos = g_pDecorationPositioner->getBoxWithIncludedDecos(window);

            const auto range  = shadowRange();
            const auto offset = shadowOffset();
            m_extents = {
                .topLeft     = {range + std::max(0.0, -offset.x) + 2, range + std::max(0.0, -offset.y) + 2},
                .bottomRight = {range + std::max(0.0, offset.x) + 2, range + std::max(0.0, offset.y) + 2},
            };
        }

        static CRegion shadowDamage(const CBox& shadowBox, PHLWINDOW window, const Vector2D& offset) {
            CRegion damage(shadowBox);
            // Both the native and soft-light shaders cut out the main surface.
            // Retain rounded corners and a margin for conversion to output pixels.
            if (auto surface = window->surfaceLogicalBox()) {
                const auto padding = std::ceil(window->presentation().rounding()) + 2;
                if (surface->width > 2 * padding && surface->height > 2 * padding)
                    damage.subtract(surface->translate(offset).expand(-padding));
            }
            return damage;
        }

        void damageEntire() override {
            if (!g_pHyprRenderer)
                return;

            const auto window = m_window.lock();
            if (!validMapped(window) || !g_enabled || !g_enabled->value()) {
                if (!m_lastShadowRegion.empty()) {
                    g_pHyprRenderer->damageRegion(m_lastShadowRegion);
                    m_lastShadowRegion.clear();
                }
                return;
            }

            const auto workspace = window->m_workspace;
            const auto workspaceOffset = workspace && !(window->m_state & Desktop::View::WINDOW_STATE_PINNED) ? workspace->m_renderOffset->value() : Vector2D{};
            CBox shadowBox = {
                m_lastWindowPos.x - m_extents.topLeft.x,
                m_lastWindowPos.y - m_extents.topLeft.y,
                m_lastWindowSize.x + m_extents.topLeft.x + m_extents.bottomRight.x,
                m_lastWindowSize.y + m_extents.topLeft.y + m_extents.bottomRight.y,
            };
            const auto offset = workspaceOffset + window->presentation().floatingOffset();
            shadowBox.translate(offset);

            auto shadowRegion = shadowDamage(shadowBox, window, offset);
            for (const auto& monitor : State::monitorState()->monitors()) {
                if (!g_pHyprRenderer->shouldRenderWindow(window, monitor))
                    shadowRegion.subtract(CRegion({monitor->m_position, monitor->m_size}));
            }
            // Damage old and new footprints once, including when the window moved.
            auto damage = m_lastShadowRegion.copy();
            damage.add(shadowRegion);
            m_lastShadowRegion = shadowRegion;
            g_pHyprRenderer->damageRegion(damage);
        }

        eDecorationLayer getDecorationLayer() override {
            return DECORATION_LAYER_BOTTOM;
        }

        uint64_t getDecorationFlags() override {
            return DECORATION_NON_SOLID;
        }

        std::string getDisplayName() override {
            return "Adaptive Soft Shadow";
        }

        void updateState() override {
            updateWindow(m_window.lock());
            updateStrength(m_window.lock());
            damageEntire();
        }

        void onWindowMap() override {
            updateState();
        }

        void onWindowFocus() override {
            const auto window = m_window.lock();
            updateStrength(window);
            damageEntire();
        }

        void render(Render::CRenderContext& ctx, PHLMONITOR monitor, float alpha, const Render::SWindowRenderPresentation& presentation) {
            const auto data = getRenderData(monitor, presentation);
            if (!data.valid)
                return;

            const auto window = m_window.lock();
            const auto shadowStrength = strength();
            const auto previousWindow = ctx.m_data.currentWindow;
            const Hyprutils::Utils::CScopeGuard restoreWindow{[&ctx, previousWindow] { ctx.m_data.currentWindow = previousWindow; }};
            ctx.m_data.currentWindow = m_window;
            g_pHyprRenderer->disableScissor();

            if (canUseAdvancedBlend(ctx))
                renderAdvancedBlend(ctx, data, window, shadowStrength, alpha, presentation);
            else
                renderFallback(ctx, data, shadowStrength, alpha, presentation);

            if (m_extents != m_reportedExtents)
                g_pDecorationPositioner->repositionDeco(this);
        }

      private:
        void updateStrength(PHLWINDOW window) {
            if (!window)
                return;

            const auto target = configuredStrength(window);
            if (!m_strengthAnimation) {
                auto& animationTree = Config::animationTree();
                if (!animationTree || !Animation::mgr())
                    return;
                const auto config = animationTree->getAnimationPropertyConfig("fadeShadow");
                if (!config)
                    return;
                Animation::mgr()->createAnimation(target, m_strengthAnimation, config, window, self(), AVARDAMAGE_DECORATION);
                return;
            }
            *m_strengthAnimation = target;
        }

        float strength() const {
            if (m_strengthAnimation)
                return std::clamp(m_strengthAnimation->value(), 0.F, 1.F);

            const auto window = m_window.lock();
            return window ? configuredStrength(window) : 0.F;
        }

        bool canRender() const {
            if (!g_enabled || !g_enabled->value())
                return false;

            const auto window = m_window.lock();
            if (!validMapped(window))
                return false;
            if (strength() <= 0.F)
                return false;

            const auto traits = window->backend().traits();
            if (traits.overrideRedirect || traits.suggestsNoBorder)
                return false;
            if (!window->m_ruleApplicator->decorate().valueOrDefault())
                return false;
            return !window->m_ruleApplicator->noShadow().valueOrDefault();
        }

        bool canUseAdvancedBlend(const Render::CRenderContext& ctx) {
            if (!ensureAdvancedBlendShader())
                return false;

            const auto& renderData = ctx.m_data;
            if (!renderData.currentFB || !renderData.pMonitor || renderData.renderingTransformedSource)
                return false;

            const auto imageDescription = renderData.currentFB->imageDescription();
            if (!imageDescription)
                return false;

            const auto& description = imageDescription->value();
            if ((description.transferFunction != NColorManagement::CM_TRANSFER_FUNCTION_GAMMA22 &&
                 description.transferFunction != NColorManagement::CM_TRANSFER_FUNCTION_SRGB) ||
                description.getPrimaries() != NColorManagement::getPrimaries(NColorManagement::CM_PRIMARIES_SRGB))
                return false;

            return !(renderData.pMonitor->needsUnmodifiedCopy() && renderData.currentFB->getMirrorTexture());
        }

        SAdaptiveShadowRenderData getRenderData(PHLMONITOR monitor, const Render::SWindowRenderPresentation& presentation) {
            if (!monitor || !canRender())
                return {};

            const auto window = m_window.lock();
            const auto borderSize = window->presentation().borderSize();
            const auto roundingBase = window->presentation().rounding();
            const auto roundingPower = window->presentation().roundingPower();
            const auto correctionOffset = borderSize * (std::sqrt(2.0) - 1.0) * std::max(2.0 - roundingPower, 0.0);
            const auto rounding = roundingBase > 0.F ? std::max(0.F, roundingBase + static_cast<float>(borderSize - correctionOffset)) : 0.F;
            const auto& workspaceOffset = presentation.workspaceOffset;
            const auto range = shadowRange();

            CBox fullBox = m_lastWindowBoxWithDecos;
            fullBox.translate(-monitor->m_position + workspaceOffset);
            fullBox.expand(range);
            fullBox.translate(shadowOffset());

            updateWindow(window);
            const auto position = m_lastWindowPos + workspaceOffset;
            m_extents = {
                .topLeft = {
                    position.x - fullBox.x - monitor->m_position.x + 2,
                    position.y - fullBox.y - monitor->m_position.y + 2,
                },
                .bottomRight = {
                    fullBox.x + fullBox.width + monitor->m_position.x - position.x - m_lastWindowSize.x + 2,
                    fullBox.y + fullBox.height + monitor->m_position.y - position.y - m_lastWindowSize.y + 2,
                },
            };

            fullBox.translate(presentation.floatingOffset);
            if (fullBox.width < 1 || fullBox.height < 1)
                return {};
            CBox shadowBox = fullBox;
            shadowBox.translate(monitor->m_position);
            shadowBox.expand(2);
            m_lastShadowRegion = shadowDamage(shadowBox, window, workspaceOffset + presentation.floatingOffset);

            fullBox.scale(monitor->m_scale).round();
            return {
                .valid         = true,
                .fullBox       = fullBox,
                .rounding      = rounding * monitor->m_scale,
                .roundingPower = static_cast<float>(roundingPower),
                .range         = static_cast<int>(range * monitor->m_scale),
            };
        }

        void renderFallback(Render::CRenderContext& ctx, const SAdaptiveShadowRenderData& data, float shadowStrength, float alpha, const Render::SWindowRenderPresentation& presentation) {
            const auto& color = g_color->value();
            warnAboutTruncatedGradient(color);
            const auto colorCount = std::min(color.m_colors.size(), MAXIMUM_GRADIENT_COLORS);
            std::vector<CHyprColor> colors{color.m_colors.begin(), color.m_colors.begin() + colorCount};
            const Config::CGradientValueData boundedColor{std::move(colors), normalizedGradientAngle(color.m_angle)};
            g_pHyprRenderer->drawShadow(ctx, data.fullBox, static_cast<int>(data.rounding), data.roundingPower, data.range, boundedColor, shadowStrength * alpha, presentation);
        }

        void renderAdvancedBlend(Render::CRenderContext& ctx, const SAdaptiveShadowRenderData& data, PHLWINDOW window, float shadowStrength, float alpha, const Render::SWindowRenderPresentation& presentation) {
            CBox box = data.fullBox;
            auto& renderData = ctx.m_data;
            renderData.renderModif.applyToBox(box);

            auto drawRegion = renderData.damage.copy();
            drawRegion.intersect(box.copy().expand(1));
            if (renderData.clipBox.width != 0 && renderData.clipBox.height != 0)
                drawRegion.intersect(renderData.clipBox);
            if (drawRegion.empty())
                return;

            Vector2D cutoutTopLeft{-1, -1}, cutoutBottomRight{-1, -1};
            double   cutoutRadius = 0;
            if (auto surface = window->surfaceLogicalBox()) {
                surface->translate(presentation.workspaceOffset + presentation.floatingOffset - renderData.pMonitor->m_position);
                surface->scale(renderData.pMonitor->m_scale).round();
                renderData.renderModif.applyToBox(*surface);

                cutoutTopLeft     = surface->pos() - box.pos();
                cutoutBottomRight = cutoutTopLeft + surface->size();
                const auto scaledRadius = window->presentation().rounding() * renderData.pMonitor->m_scale * renderData.renderModif.combinedScale();
                cutoutRadius = std::clamp<double>(std::round(scaledRadius), 0, std::max(0.0, std::min(surface->width, surface->height) / 2));
                drawRegion.subtract(surface->expand(-std::ceil(cutoutRadius)));
                if (drawRegion.empty())
                    return;
            }

            const auto matrix = g_pHyprRenderer->projectBoxToTarget(ctx, box);
            Render::GL::g_pHyprOpenGL->blend(true);
            const auto shader = Render::GL::g_pHyprOpenGL->useShader(g_advancedBlendShader);
            shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, matrix.getMatrix());
            const Vector2D shadowTopLeft{data.range, data.range};
            const Vector2D shadowBottomRight{box.width - data.range, box.height - data.range};
            const auto rounding = std::clamp<double>(data.rounding, 0, std::max(0.0, std::min(shadowBottomRight.x - shadowTopLeft.x, shadowBottomRight.y - shadowTopLeft.y) / 2));
            shader->setUniformFloat2(SHADER_TOP_LEFT, shadowTopLeft.x, shadowTopLeft.y);
            shader->setUniformFloat2(SHADER_BOTTOM_RIGHT, shadowBottomRight.x, shadowBottomRight.y);
            shader->setUniformFloat2(SHADER_FULL_SIZE, box.width, box.height);
            shader->setUniformFloat4(SHADER_RADIUS, rounding, rounding, rounding, rounding);
            shader->setUniformFloat(SHADER_ROUNDING_POWER, data.roundingPower);
            shader->setUniformFloat(SHADER_RANGE, data.range);
            shader->setUniformFloat(SHADER_SHADOW_POWER, renderPower());
            shader->setUniformFloat(SHADER_ALPHA, shadowStrength * alpha);
            const auto& color = g_color->value();
            warnAboutTruncatedGradient(color);
            const auto colorCount = gradientColorCount(color);
            shader->setUniform4fv(SHADER_GRADIENT, static_cast<int>(colorCount), color.m_colorsOkLabA);
            shader->setUniformInt(SHADER_GRADIENT_LENGTH, static_cast<int>(colorCount));
            shader->setUniformFloat(SHADER_ANGLE, normalizedGradientAngle(color.m_angle));
            shader->setUniformFloat2(SHADER_WINDOW_TOP_LEFT, cutoutTopLeft.x, cutoutTopLeft.y);
            shader->setUniformFloat2(SHADER_WINDOW_BOTTOM_RIGHT, cutoutBottomRight.x, cutoutBottomRight.y);
            shader->setUniformFloat4(SHADER_THICK, cutoutRadius, cutoutRadius, cutoutRadius, cutoutRadius);

            const Hyprutils::Utils::CScopeGuard restoreGlState{[] {
                glBlendEquation(GL_FUNC_ADD);
                glBindVertexArray(0);
            }};
            glBindVertexArray(shader->getUniformLocation(SHADER_SHADER_VAO));
            const auto equation = blendEquation();
            glBlendEquation(isSolidBlack(color) && sourceOverEquivalentForSolidBlack(equation) ? GL_FUNC_ADD : equation);
            drawRegion.forEachRect([&ctx](const auto& rect) {
                Render::GL::g_pHyprOpenGL->scissor(ctx, &rect, ctx.m_data.transformDamage);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            });
        }

        PHLWINDOWREF      m_window;
        PHLANIMVAR<float> m_strengthAnimation;
        SBoxExtents       m_extents;
        SBoxExtents       m_reportedExtents;
        Vector2D          m_lastWindowPos;
        Vector2D          m_lastWindowSize;
        CBox              m_lastWindowBoxWithDecos;
        CRegion           m_lastShadowRegion;
    };

    std::vector<UP<IPassElement>> CAdaptiveSoftShadowPassElement::draw(Render::CRenderContext& ctx) {
        const auto decoration = m_data.decoration.lock();
        if (decoration)
            decoration->render(ctx, ctx.m_data.pMonitor.lock(), m_data.alpha, m_data.presentation);
        return {};
    }

    void attachDecoration(PHLWINDOW window) {
        if (!g_handle || !validMapped(window))
            return;
        if (std::ranges::any_of(window->presentation().decorations(), [](const auto& decoration) {
                return decoration && decoration->getDisplayName() == "Adaptive Soft Shadow";
            }))
            return;

        HyprlandAPI::addWindowDecoration(g_handle, window, makeShared<CAdaptiveSoftShadowDecoration>(window));
    }

} // namespace

extern "C" __attribute__((visibility("default"))) std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

extern "C" __attribute__((visibility("default"))) PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    plugin_api::requireMatchingBuild("adaptive-soft-shadow");
    g_handle = handle;
    g_enabled = makeShared<Config::Values::CBoolValue>("plugin:adaptive_soft_shadow:enabled", "Draw backdrop-adaptive window shadows", true,
                                                       Config::Values::SBoolValueOptions{.refresh = Config::Supplementary::REFRESH_WINDOW_STATES});
    g_range = makeShared<Config::Values::CIntValue>("plugin:adaptive_soft_shadow:range", "Shadow extent in logical pixels", DEFAULT_RANGE,
                                                     Config::Values::SIntValueOptions{.min = 1,
                                                                                     .max = MAXIMUM_RANGE,
                                                                                     .refresh = Config::Supplementary::REFRESH_WINDOW_STATES});
    g_renderPower = makeShared<Config::Values::CIntValue>("plugin:adaptive_soft_shadow:render_power", "Shadow falloff exponent", DEFAULT_RENDER_POWER,
                                                           Config::Values::SIntValueOptions{.min = 1,
                                                                                           .max = 4,
                                                                                           .refresh = Config::Supplementary::REFRESH_WINDOW_STATES});
    g_offset = makeShared<Config::Values::CVec2Value>("plugin:adaptive_soft_shadow:offset", "Shadow offset in logical pixels", Config::VEC2{1.F, 1.F},
                                                       Config::Values::SVec2ValueOptions{.validator = validateOffset,
                                                                                       .refresh = Config::Supplementary::REFRESH_WINDOW_STATES});
    g_strength = makeShared<Config::Values::CFloatValue>("plugin:adaptive_soft_shadow:strength", "Advanced blend shadow strength", DEFAULT_STRENGTH,
                                                          Config::Values::SFloatValueOptions{.min = 0.F,
                                                                                            .max = 1.F,
                                                                                            .refresh = Config::Supplementary::REFRESH_WINDOW_STATES});
    g_activeStrength = makeShared<Config::Values::CFloatValue>(
        "plugin:adaptive_soft_shadow:active_strength", "Shadow strength for the focused window, or -1 to use strength", STATE_STRENGTH_FALLBACK,
        Config::Values::SFloatValueOptions{.min = STATE_STRENGTH_FALLBACK,
                                            .max = 1.F,
                                            .refresh = Config::Supplementary::REFRESH_WINDOW_STATES});
    g_inactiveStrength = makeShared<Config::Values::CFloatValue>(
        "plugin:adaptive_soft_shadow:inactive_strength", "Shadow strength for unfocused windows, or -1 to use strength", STATE_STRENGTH_FALLBACK,
        Config::Values::SFloatValueOptions{.min = STATE_STRENGTH_FALLBACK,
                                            .max = 1.F,
                                            .refresh = Config::Supplementary::REFRESH_WINDOW_STATES});
    g_color = makeShared<Config::Values::CGradientValue>("plugin:adaptive_soft_shadow:color", "Shadow color or gradient", CHyprColor{0.F, 0.F, 0.F, 1.F},
                                                          Config::Values::SGradientValueOptions{.refresh = Config::Supplementary::REFRESH_WINDOW_STATES});
    g_blendMode = makeShared<Config::Values::CStringValue>("plugin:adaptive_soft_shadow:blend_mode", "Advanced shadow blend equation",
                                                            Config::STRING{DEFAULT_BLEND_MODE.name},
                                                            Config::Values::SStringValueOptions{.validator = validateBlendMode,
                                                                                               .refresh = Config::Supplementary::REFRESH_WINDOW_STATES});

    if (!HyprlandAPI::addConfigValueV2(handle, g_enabled) || !HyprlandAPI::addConfigValueV2(handle, g_range) || !HyprlandAPI::addConfigValueV2(handle, g_renderPower) ||
        !HyprlandAPI::addConfigValueV2(handle, g_offset) || !HyprlandAPI::addConfigValueV2(handle, g_strength) ||
        !HyprlandAPI::addConfigValueV2(handle, g_activeStrength) || !HyprlandAPI::addConfigValueV2(handle, g_inactiveStrength) ||
        !HyprlandAPI::addConfigValueV2(handle, g_color) ||
        !HyprlandAPI::addConfigValueV2(handle, g_blendMode))
        throw std::runtime_error("adaptive-soft-shadow: failed to register configuration");

    g_windowOpenListener = Event::bus()->m_events.window.open.listen([](PHLWINDOW window) { attachDecoration(window); });
    for (const auto& window : Desktop::windowState()->windows())
        attachDecoration(window);

    return {
        "adaptive-soft-shadow",
        "Draw backdrop-adaptive soft-light window shadows",
        "local",
        "0.3.0",
    };
}

extern "C" __attribute__((visibility("default"))) void PLUGIN_EXIT() {
    g_windowOpenListener.reset();
    // Transformed windows can retain plugin elements in nested passes that removeAllOfType cannot reach.
    if (g_pHyprRenderer)
        IHyprRenderer::currentPass(g_pHyprRenderer->context()).clear();
    if (g_advancedBlendShader && Render::GL::g_pHyprOpenGL)
        Render::GL::g_pHyprOpenGL->makeEGLCurrent();
    g_advancedBlendShader.reset();
    g_handle = nullptr;
}
