#pragma once

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace TransientPlacement {

struct Rule {
    std::string parentClass;
    std::string childClass;
    std::vector<std::string> childTitlePrefixes;
    std::string childTitleSuffix;
    bool inferFocusedParent = false;
    bool noAnim = false;
};

struct ParentCandidate {
    bool declared = false;
    std::optional<std::string_view> className;
    bool mapped = false;
    bool hidden = false;
    bool isChild = false;
};

enum class ParentSource { DECLARED, FOCUSED };

struct Selection {
    const Rule* rule; // Null for automatic placement without app-specific effects.
    ParentSource source;
};

struct Rect {
    double x;
    double y;
    double width;
    double height;
};

struct Point {
    double x;
    double y;
};

struct PositionExpression {
    std::string x;
    std::string y;
};

inline bool validRule(const Rule& rule) {
    const auto validText = [](std::string_view value) {
        return !value.empty() && value.find('\0') == std::string_view::npos;
    };
    return validText(rule.parentClass) && validText(rule.childClass) &&
        (rule.childTitleSuffix.empty() || validText(rule.childTitleSuffix)) &&
        std::ranges::all_of(rule.childTitlePrefixes, validText);
}

inline bool validRules(std::span<const Rule> rules) {
    return std::ranges::all_of(rules, validRule);
}

class RuleSet {
  public:
    bool replace(std::vector<Rule> next) {
        if (!validRules(next))
            return false;
        rules_ = std::move(next);
        return true;
    }

    const std::vector<Rule>& rules() const { return rules_; }

  private:
    std::vector<Rule> rules_;
};

inline std::optional<Selection> selectRule(
    std::span<const Rule> rules,
    std::string_view childClass,
    std::string_view initialTitle,
    const ParentCandidate& declaredParent,
    const ParentCandidate& focusedWindow) {
    if (rules.empty() || (declaredParent.declared && (!declaredParent.mapped || declaredParent.hidden || declaredParent.isChild)))
        return std::nullopt;
    for (const auto& rule : rules) {
        if (rule.childClass != childClass)
            continue;
        if (!initialTitle.ends_with(rule.childTitleSuffix))
            continue;
        if (!rule.childTitlePrefixes.empty() &&
            std::ranges::none_of(rule.childTitlePrefixes, [initialTitle](const auto& prefix) { return initialTitle.starts_with(prefix); }))
            continue;

        if (declaredParent.declared) {
            if (declaredParent.className && *declaredParent.className == rule.parentClass)
                return Selection{&rule, ParentSource::DECLARED};
            continue;
        }

        if (rule.inferFocusedParent && focusedWindow.mapped && !focusedWindow.hidden && !focusedWindow.isChild &&
            focusedWindow.className && *focusedWindow.className == rule.parentClass)
            return Selection{&rule, ParentSource::FOCUSED};
    }
    // Unlisted children may use a real parent, never a guess based on focus.
    if (declaredParent.declared)
        return Selection{nullptr, ParentSource::DECLARED};
    return std::nullopt;
}

inline bool validGeometry(const Rect& rect) {
    return std::isfinite(rect.x) && std::isfinite(rect.y) && std::isfinite(rect.width) && std::isfinite(rect.height) &&
        rect.width > 0 && rect.height > 0 && std::isfinite(rect.x + rect.width) && std::isfinite(rect.y + rect.height);
}

inline std::optional<Rect> intersection(const Rect& a, const Rect& b) {
    if (!validGeometry(a) || !validGeometry(b))
        return std::nullopt;
    const double x = std::max(a.x, b.x);
    const double y = std::max(a.y, b.y);
    const Rect overlap{x, y, std::min(a.x + a.width, b.x + b.width) - x, std::min(a.y + a.height, b.y + b.height) - y};
    if (!validGeometry(overlap))
        return std::nullopt;
    return overlap;
}

inline std::optional<double> centeredCoordinate(double parentOrigin, double parentExtent, double monitorOrigin, double childExtent) {
    if (!std::isfinite(parentOrigin) || !std::isfinite(parentExtent) || parentExtent <= 0 || !std::isfinite(monitorOrigin) ||
        !std::isfinite(childExtent) || childExtent <= 0)
        return std::nullopt;
    const double result = parentOrigin + (parentExtent - childExtent) / 2 - monitorOrigin;
    if (!std::isfinite(result))
        return std::nullopt;
    return result;
}

inline constexpr double PARENT_PADDING = 24;

inline double paddedExtent(double parentExtent) {
    // Drop padding on an axis too small to contain both margins.
    const double extent = std::floor(parentExtent);
    return extent > 2 * PARENT_PADDING ? extent - 2 * PARENT_PADDING : extent;
}

inline std::string boundedExtent(std::string_view requested, double parentExtent, double minimum, double maximum) {
    const double available = paddedExtent(parentExtent);
    const double lower = std::max(1.0, minimum);
    const double upper = std::max(lower, std::min(available, maximum));
    return std::format("max({},min(({}),{}))", lower, requested, upper);
}

inline std::optional<PositionExpression> makePositionExpression(const Rect& visible, const Rect& work, const Point& monitorOrigin) {
    if (!validGeometry(visible) || !validGeometry(work) || !std::isfinite(monitorOrigin.x) || !std::isfinite(monitorOrigin.y))
        return std::nullopt;

    // A client minimum can exceed the visible parent. Keep the child on the usable output when possible.
    const auto axis = [](double center, double start, double end, std::string_view extent) {
        return std::format("max({},min({}-{}/2,{}-{}))", start, center, extent, end, extent);
    };
    return PositionExpression{
        axis(visible.x - monitorOrigin.x + visible.width / 2, work.x - monitorOrigin.x, work.x - monitorOrigin.x + work.width, "window_w"),
        axis(visible.y - monitorOrigin.y + visible.height / 2, work.y - monitorOrigin.y, work.y - monitorOrigin.y + work.height, "window_h"),
    };
}

} // namespace TransientPlacement
