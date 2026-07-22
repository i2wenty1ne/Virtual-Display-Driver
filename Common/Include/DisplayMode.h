#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <numeric>
#include <string>
#include <vector>

namespace vdd
{
    struct DisplayMode
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t refreshNumerator = 0;
        std::uint32_t refreshDenominator = 0;

        DisplayMode Normalized() const noexcept
        {
            DisplayMode result = *this;
            if (result.refreshNumerator != 0 && result.refreshDenominator != 0)
            {
                const auto divisor = std::gcd(result.refreshNumerator, result.refreshDenominator);
                result.refreshNumerator /= divisor;
                result.refreshDenominator /= divisor;
            }
            return result;
        }

        double EffectiveRefreshRate() const noexcept
        {
            return refreshDenominator == 0
                ? 0.0
                : static_cast<double>(refreshNumerator) / static_cast<double>(refreshDenominator);
        }

        std::string ToString() const
        {
            return std::to_string(width) + "x" + std::to_string(height) + "@" +
                std::to_string(refreshNumerator) + "/" + std::to_string(refreshDenominator);
        }
    };

    inline bool operator==(const DisplayMode& left, const DisplayMode& right) noexcept
    {
        const auto normalizedLeft = left.Normalized();
        const auto normalizedRight = right.Normalized();
        return normalizedLeft.width == normalizedRight.width &&
            normalizedLeft.height == normalizedRight.height &&
            normalizedLeft.refreshNumerator == normalizedRight.refreshNumerator &&
            normalizedLeft.refreshDenominator == normalizedRight.refreshDenominator;
    }

    inline bool operator!=(const DisplayMode& left, const DisplayMode& right) noexcept
    {
        return !(left == right);
    }

    struct DisplayModeHash
    {
        std::size_t operator()(const DisplayMode& mode) const noexcept
        {
            const auto normalized = mode.Normalized();
            std::size_t seed = normalized.width;
            seed ^= static_cast<std::size_t>(normalized.height) + 0x9e3779b9U + (seed << 6) + (seed >> 2);
            seed ^= static_cast<std::size_t>(normalized.refreshNumerator) + 0x9e3779b9U + (seed << 6) + (seed >> 2);
            seed ^= static_cast<std::size_t>(normalized.refreshDenominator) + 0x9e3779b9U + (seed << 6) + (seed >> 2);
            return seed;
        }
    };

    struct DisplayModeLimits
    {
        std::uint32_t minWidth = 640;
        std::uint32_t minHeight = 480;
        std::uint32_t maxWidth = 7680;
        std::uint32_t maxHeight = 4320;
        double minRefreshRate = 24.0;
        double maxRefreshRate = 240.0;
        std::uint64_t maxPixelRate = 16'000'000'000ULL;
    };

    enum class DisplayModeValidation
    {
        Ok,
        InvalidDimensions,
        InvalidRefreshRate,
        PixelRateOverflow,
        PixelRateTooHigh
    };

    inline bool CheckedMultiply(std::uint64_t left, std::uint64_t right, std::uint64_t& result) noexcept
    {
        if (right != 0 && left > std::numeric_limits<std::uint64_t>::max() / right)
        {
            return false;
        }
        result = left * right;
        return true;
    }

    inline DisplayModeValidation ValidateDisplayMode(
        const DisplayMode& mode,
        const DisplayModeLimits& limits = {}) noexcept
    {
        if (mode.width < limits.minWidth || mode.height < limits.minHeight ||
            mode.width > limits.maxWidth || mode.height > limits.maxHeight)
        {
            return DisplayModeValidation::InvalidDimensions;
        }
        if (mode.refreshNumerator == 0 || mode.refreshDenominator == 0)
        {
            return DisplayModeValidation::InvalidRefreshRate;
        }

        const auto normalized = mode.Normalized();
        const double refreshRate = normalized.EffectiveRefreshRate();
        if (refreshRate < limits.minRefreshRate || refreshRate > limits.maxRefreshRate)
        {
            return DisplayModeValidation::InvalidRefreshRate;
        }

        std::uint64_t activePixels = 0;
        std::uint64_t pixelRateNumerator = 0;
        std::uint64_t horizontalRateNumerator = 0;
        if (!CheckedMultiply(normalized.height, normalized.refreshNumerator, horizontalRateNumerator) ||
            horizontalRateNumerator > std::numeric_limits<std::uint32_t>::max())
        {
            return DisplayModeValidation::PixelRateOverflow;
        }
        if (!CheckedMultiply(normalized.width, normalized.height, activePixels) ||
            !CheckedMultiply(activePixels, normalized.refreshNumerator, pixelRateNumerator))
        {
            return DisplayModeValidation::PixelRateOverflow;
        }
        if (pixelRateNumerator / normalized.refreshDenominator > limits.maxPixelRate)
        {
            return DisplayModeValidation::PixelRateTooHigh;
        }
        return DisplayModeValidation::Ok;
    }

    inline const char* DisplayModeValidationMessage(DisplayModeValidation value) noexcept
    {
        switch (value)
        {
        case DisplayModeValidation::Ok: return "ok";
        case DisplayModeValidation::InvalidDimensions: return "resolution is outside the supported limits";
        case DisplayModeValidation::InvalidRefreshRate: return "refresh rate is outside the supported limits";
        case DisplayModeValidation::PixelRateOverflow: return "pixel rate calculation overflowed";
        case DisplayModeValidation::PixelRateTooHigh: return "pixel rate exceeds the safety limit";
        default: return "unknown mode validation error";
        }
    }

    inline bool ContainsMode(const std::vector<DisplayMode>& modes, const DisplayMode& mode)
    {
        return std::find(modes.begin(), modes.end(), mode) != modes.end();
    }

    inline void AppendUniqueMode(std::vector<DisplayMode>& modes, const DisplayMode& mode)
    {
        const auto normalized = mode.Normalized();
        if (!ContainsMode(modes, normalized))
        {
            modes.push_back(normalized);
        }
    }

    inline std::vector<DisplayMode> DeduplicateModes(const std::vector<DisplayMode>& modes)
    {
        std::vector<DisplayMode> result;
        result.reserve(modes.size());
        for (const auto& mode : modes)
        {
            AppendUniqueMode(result, mode);
        }
        return result;
    }
}
