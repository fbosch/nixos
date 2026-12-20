#pragma once

#include <hyprland/src/plugins/PluginAPI.hpp>

#include <stdexcept>
#include <string>
#include <string_view>

namespace plugin_api {
    inline void requireMatchingBuild(std::string_view plugin) {
        const auto* runtime = __hyprland_api_get_hash();
        const auto* build   = __hyprland_api_get_client_hash();
        if (!runtime || !build || std::string_view{runtime} != build)
            throw std::runtime_error(std::string{plugin} + ": Hyprland build/runtime mismatch; rebuild the plugin");
    }

    inline void* uniqueFunction(HANDLE handle, const std::string& name, std::string_view signature) {
        void* address = nullptr;
        for (const auto& function : HyprlandAPI::findFunctionsByName(handle, name)) {
            if (function.demangled != signature)
                continue;
            if (address || !function.address)
                return nullptr;
            address = function.address;
        }
        return address;
    }
}
