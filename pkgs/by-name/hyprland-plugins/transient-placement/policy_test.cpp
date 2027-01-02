#include "transient_placement_policy.hpp"

#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

using namespace TransientPlacement;

namespace {

void check(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

Rule rule(std::string parentClass, std::string childClass, bool infer = false) {
    return Rule{
        .parentClass = std::move(parentClass),
        .childClass = std::move(childClass),
        .inferFocusedParent = infer,
    };
}

void matchingUsesExactClassesAndInitialTitlePrefixes() {
    auto rules = std::vector{
        rule("owner", "child"),
        Rule{
            .parentClass = "owner",
            .childClass = "child",
            .childTitlePrefixes = {"General: ", "Advanced: "},
        },
    };
    const ParentCandidate owner{.declared = true, .className = "owner", .mapped = true};
    const ParentCandidate noFocus{};

    const auto match = selectRule(rules, "child", "General: preferences", owner, noFocus);
    check(match && match->rule == &rules[0], "first matching rule should retain array order");
    const auto otherTitle = selectRule(std::span{rules}.subspan(1), "child", "Other title", owner, noFocus);
    const auto otherClass = selectRule(rules, "Child", "General: preferences", owner, noFocus);
    check(otherTitle && !otherTitle->rule, "unmatched title must not inherit rule effects");
    check(otherClass && !otherClass->rule, "class matching must be exact and case-sensitive");
}

void propertiesSuffixRestrictsInference() {
    auto properties = rule("nemo", "nemo", true);
    properties.childTitleSuffix = " Properties";
    const auto rules = std::array{properties};
    const ParentCandidate focused{.className = "nemo", .mapped = true};
    const auto match = selectRule(rules, "nemo", "A folder Properties", {}, focused);
    check(match && match->source == ParentSource::FOCUSED, "Properties should follow the focused Nemo window");
    check(!selectRule(rules, "nemo", "A folder Properties - /tmp", {}, focused), "ordinary Nemo windows are not dialogs");
    check(!selectRule(rules, "nemo", "File Operations", {}, focused), "file operations are not Properties");
}

void declaredParentIsAuthoritative() {
    const auto inferredRule = rule("expected", "child", true);
    const auto rules = std::array{inferredRule};
    const ParentCandidate declared{.declared = true, .className = "different", .mapped = true};
    const ParentCandidate focused{.className = "expected", .mapped = true};
    const auto automatic = selectRule(rules, "child", "title", declared, focused);
    check(automatic && !automatic->rule && automatic->source == ParentSource::DECLARED, "use the actual parent even when focus matches a rule");
    check(!selectRule({}, "child", "title", declared, focused), "empty configuration disables automatic placement");
    check(!selectRule(rules, "child", "title", {.declared = true, .mapped = true, .hidden = true}, focused), "hidden parents are not eligible");
    check(!selectRule(rules, "child", "title", {.declared = true, .mapped = true, .isChild = true}, focused), "reject self-parenting");

    const auto secondRule = rule("different", "child", true);
    const auto orderedRules = std::array{inferredRule, secondRule};
    const auto match = selectRule(orderedRules, "child", "title", declared, focused);
    check(match && match->rule == &orderedRules[1] && match->source == ParentSource::DECLARED,
        "a later rule for the actual declared parent may match");
}

void focusedInferenceIsOptInAndRequiresVisibleMappedParent() {
    const auto optIn = rule("owner", "child", true);
    const auto noOptIn = rule("owner", "child");
    const auto rules = std::array{noOptIn, optIn};
    const ParentCandidate noDeclaredParent{};
    const ParentCandidate focused{.className = "owner", .mapped = true};

    const auto match = selectRule(rules, "child", "title", noDeclaredParent, focused);
    check(match && match->rule == &rules[1] && match->source == ParentSource::FOCUSED, "inference should select the first opted-in rule");
    check(!selectRule(std::span{rules}.first(1), "child", "title", noDeclaredParent, focused), "focus inference must be opt-in");

    const ParentCandidate hidden{.className = "owner", .mapped = true, .hidden = true};
    const ParentCandidate unmapped{.className = "owner", .mapped = false};
    const ParentCandidate self{.className = "owner", .mapped = true, .isChild = true};
    check(!selectRule(std::span{rules}.subspan(1), "child", "title", noDeclaredParent, hidden), "hidden focused windows cannot be inferred");
    check(!selectRule(std::span{rules}.subspan(1), "child", "title", noDeclaredParent, unmapped), "unmapped focused windows cannot be inferred");
    check(!selectRule(std::span{rules}.subspan(1), "child", "title", noDeclaredParent, self), "the child cannot infer itself as its parent");
}

void unusableDeclaredParentDoesNotInfer() {
    const auto configured = rule("owner", "child", true);
    const auto rules = std::array{configured};
    const ParentCandidate unavailable{.declared = true};
    const ParentCandidate focused{.className = "owner", .mapped = true};
    check(!selectRule(rules, "child", "title", unavailable, focused), "an unavailable declared parent must not trigger inference");
}

void invalidGeometryIsRejectedAndExpressionUsesFinalChildSize() {
    const Rect parent{100, 80, 500, 300};
    const Point monitor{50, 30};
    check(validGeometry(parent), "valid parent box rejected");
    check(!validGeometry(Rect{0, 0, 0, 1}), "zero-width parent accepted");
    check(!validGeometry(Rect{0, 0, std::numeric_limits<double>::infinity(), 1}), "infinite parent accepted");
    check(!validGeometry(Rect{std::numeric_limits<double>::quiet_NaN(), 0, 10, 10}), "NaN parent accepted");
    const Rect work{50, 40, 900, 600};
    check(!makePositionExpression(parent, work, Point{std::numeric_limits<double>::infinity(), 0}), "invalid monitor geometry accepted");
    const auto visible = intersection(Rect{-100, -200, 600, 500}, work);
    check(visible && visible->x == 50 && visible->y == 40 && visible->width == 450 && visible->height == 260, "clip to usable area");
    check(!intersection(Rect{950, 40, 100, 100}, work), "touching boxes have no visible overlap");
    check(!intersection(Rect{0, 0, NAN, 300}, work), "invalid parent geometry must not be used");

    check(boundedExtent("window_w", 500.5, 1, 900) == "max(1,min((window_w),452))", "padding must fit on both sides");
    check(boundedExtent("730", 500, 485, 900) == "max(485,min((730),485))", "client minimum takes priority over padding");
    check(boundedExtent("window_h", 40, 1, 900) == "max(1,min((window_h),40))", "tiny parent must not produce a negative size");
    check(boundedExtent("monitor_w/2", 500, 1, 300) == "max(1,min((monitor_w/2),300))", "retain size expressions and client maximum");

    const auto expression = makePositionExpression(parent, work, monitor);
    check(expression.has_value(), "valid center expression was not generated");
    check(expression->x == "max(0,min(300-window_w/2,900-window_w))", "center and constrain the final width");
    check(expression->y == "max(10,min(200-window_h/2,610-window_h))", "honor the reserved top edge");

    const auto x = centeredCoordinate(parent.x, parent.width, monitor.x, 200);
    const auto y = centeredCoordinate(parent.y, parent.height, monitor.y, 100);
    check(x && std::abs(*x - 200) < 1e-9, "final child width was not centered against parent");
    check(y && std::abs(*y - 150) < 1e-9, "final child height was not centered against parent");
    const auto resizedX = centeredCoordinate(parent.x, parent.width, monitor.x, 300);
    check(resizedX && std::abs(*resizedX - 150) < 1e-9 && *resizedX != *x, "center position did not adapt to final child size");
    check(!centeredCoordinate(0, 10, 0, 0), "nonpositive child size accepted");
}

void replacementAndEmptyConfigurationAreAtomic() {
    RuleSet config;
    check(config.replace({rule("first", "child")}), "initial configuration rejected");
    check(config.replace({rule("second", "other")}), "replacement configuration rejected");
    check(config.rules().size() == 1 && config.rules()[0].parentClass == "second", "replacement retained stale rules");
    check(!config.replace({rule("", "invalid")}), "invalid replacement accepted");
    check(config.rules().size() == 1 && config.rules()[0].parentClass == "second", "invalid replacement changed active rules");
    check(config.replace({}), "empty configuration should disable placement");
    check(config.rules().empty(), "empty configuration did not clear active rules");
}

} // namespace

int main() {
    try {
        matchingUsesExactClassesAndInitialTitlePrefixes();
        propertiesSuffixRestrictsInference();
        declaredParentIsAuthoritative();
        focusedInferenceIsOptInAndRequiresVisibleMappedParent();
        unusableDeclaredParentDoesNotInfer();
        invalidGeometryIsRejectedAndExpressionUsesFinalChildSize();
        replacementAndEmptyConfigurationAreAtomic();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
