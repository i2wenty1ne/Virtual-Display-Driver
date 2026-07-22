#pragma once

#include "DisplayMode.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace vdd
{
    constexpr std::size_t kMaximumMonitorModes = 128;
    constexpr std::size_t kMaximumRuntimeModes = 32;

    enum class ModeDecision
    {
        MonitorNotFound,
        InvalidMode,
        AlreadyActive,
        UpdateTargetModes,
        RecreateMonitor
    };

    inline ModeDecision DecideModeChange(
        bool monitorExists,
        const std::vector<DisplayMode>& monitorModes,
        const std::optional<DisplayMode>& currentMode,
        const DisplayMode& requestedMode,
        const DisplayModeLimits& limits = {})
    {
        if (!monitorExists)
        {
            return ModeDecision::MonitorNotFound;
        }
        if (ValidateDisplayMode(requestedMode, limits) != DisplayModeValidation::Ok)
        {
            return ModeDecision::InvalidMode;
        }
        if (currentMode.has_value() && currentMode.value() == requestedMode)
        {
            return ModeDecision::AlreadyActive;
        }
        return ContainsMode(monitorModes, requestedMode)
            ? ModeDecision::UpdateTargetModes
            : ModeDecision::RecreateMonitor;
    }

    inline void AddRuntimeMode(
        std::vector<DisplayMode>& monitorModes,
        std::size_t configuredModeCount,
        const DisplayMode& fallbackMode,
        const DisplayMode& requestedMode)
    {
        AppendUniqueMode(monitorModes, fallbackMode);
        if (ContainsMode(monitorModes, requestedMode))
        {
            return;
        }

        const std::size_t firstRuntimeIndex = std::min(configuredModeCount, monitorModes.size());
        const std::size_t runtimeCount = monitorModes.size() - firstRuntimeIndex;
        if ((runtimeCount >= kMaximumRuntimeModes || monitorModes.size() >= kMaximumMonitorModes) &&
            firstRuntimeIndex < monitorModes.size())
        {
            auto eraseIt = monitorModes.begin() + firstRuntimeIndex;
            if (*eraseIt == fallbackMode && eraseIt + 1 != monitorModes.end())
            {
                ++eraseIt;
            }
            if (eraseIt != monitorModes.end())
            {
                monitorModes.erase(eraseIt);
            }
        }
        AppendUniqueMode(monitorModes, requestedMode);
        AppendUniqueMode(monitorModes, fallbackMode);
    }

    inline std::size_t PreferredModeIndex(
        const std::vector<DisplayMode>& modes,
        const std::optional<DisplayMode>& requestedMode,
        const DisplayMode& defaultMode,
        const DisplayMode& fallbackMode) noexcept
    {
        const auto findIndex = [&modes](const DisplayMode& candidate) -> std::optional<std::size_t>
        {
            const auto iterator = std::find(modes.begin(), modes.end(), candidate);
            if (iterator == modes.end())
            {
                return std::nullopt;
            }
            return static_cast<std::size_t>(std::distance(modes.begin(), iterator));
        };

        if (requestedMode.has_value())
        {
            if (const auto index = findIndex(requestedMode.value())) return index.value();
        }
        if (const auto index = findIndex(defaultMode)) return index.value();
        if (const auto index = findIndex(fallbackMode)) return index.value();
        return 0;
    }
}
