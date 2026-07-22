#include <DisplayMode.h>
#include <DynamicModeCore.h>
#include <VddProtocol.h>

#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <vector>

namespace
{
    const vdd::DisplayMode kFallback{ 1920, 1080, 60, 1 };

    void DisplayModeTests()
    {
        assert((vdd::DisplayMode{ 1920, 1080, 120, 1 } == vdd::DisplayMode{ 1920, 1080, 240, 2 }));
        assert((vdd::DisplayMode{ 1920, 1080, 120000, 1001 } != vdd::DisplayMode{ 1920, 1080, 120, 1 }));
        assert(vdd::ValidateDisplayMode({ 1920, 1080, 60, 0 }) == vdd::DisplayModeValidation::InvalidRefreshRate);
        assert(vdd::ValidateDisplayMode({ 0, 1080, 60, 1 }) == vdd::DisplayModeValidation::InvalidDimensions);
        assert(vdd::ValidateDisplayMode({ 640, 480, 24, 1 }) == vdd::DisplayModeValidation::Ok);
        assert(vdd::ValidateDisplayMode({ 7680, 4320, 240, 1 }) == vdd::DisplayModeValidation::Ok);

        vdd::DisplayModeLimits wideLimits;
        wideLimits.maxWidth = std::numeric_limits<std::uint32_t>::max();
        wideLimits.maxHeight = std::numeric_limits<std::uint32_t>::max();
        wideLimits.maxRefreshRate = 5'000'000'000.0;
        wideLimits.maxPixelRate = std::numeric_limits<std::uint64_t>::max();
        assert(vdd::ValidateDisplayMode({ UINT32_MAX, UINT32_MAX, UINT32_MAX, 1 }, wideLimits) ==
            vdd::DisplayModeValidation::PixelRateOverflow);

        const std::vector<vdd::DisplayMode> duplicates{
            { 1920, 1080, 60, 1 }, { 1920, 1080, 120, 2 }, { 2560, 1440, 60, 1 } };
        assert(vdd::DeduplicateModes(duplicates).size() == 2);
    }

    void ModeListTests()
    {
        std::vector<vdd::DisplayMode> modes{ kFallback, { 2560, 1440, 60, 1 } };
        const std::size_t configuredCount = modes.size();
        vdd::AddRuntimeMode(modes, configuredCount, kFallback, { 2880, 1800, 120, 1 });
        assert(vdd::ContainsMode(modes, { 2880, 1800, 120, 1 }));
        const auto sizeAfterFirstAdd = modes.size();
        vdd::AddRuntimeMode(modes, configuredCount, kFallback, { 2880, 1800, 240, 2 });
        assert(modes.size() == sizeAfterFirstAdd);
        assert(vdd::ContainsMode(modes, kFallback));

        for (std::uint32_t index = 0; index < 80; ++index)
        {
            vdd::AddRuntimeMode(modes, configuredCount, kFallback, { 1000 + index, 800, 60, 1 });
        }
        assert(modes.size() <= configuredCount + vdd::kMaximumRuntimeModes);
        assert(vdd::ContainsMode(modes, kFallback));

        assert(vdd::PreferredModeIndex(modes, vdd::DisplayMode{ 1079, 800, 60, 1 },
            kFallback, kFallback) != 0);
    }

    void DecisionTests()
    {
        const std::vector<vdd::DisplayMode> known{ kFallback, { 2560, 1440, 60, 1 } };
        assert(vdd::DecideModeChange(false, known, std::nullopt, kFallback) == vdd::ModeDecision::MonitorNotFound);
        assert(vdd::DecideModeChange(true, known, std::nullopt, { 100, 100, 1000, 1 }) == vdd::ModeDecision::InvalidMode);
        assert(vdd::DecideModeChange(true, known, kFallback, kFallback) == vdd::ModeDecision::AlreadyActive);
        assert(vdd::DecideModeChange(true, known, std::nullopt, { 2560, 1440, 60, 1 }) == vdd::ModeDecision::UpdateTargetModes);
        assert(vdd::DecideModeChange(true, known, std::nullopt, { 2880, 1800, 120, 1 }) == vdd::ModeDecision::RecreateMonitor);
    }

    void ProtocolTests()
    {
        using namespace vdd::protocol;
        MessageHeader valid{ kMagic, kVersion, static_cast<std::uint32_t>(Command::SetClientMode),
            sizeof(SetClientModeRequest), 42 };
        assert(ValidateHeader(valid, sizeof(valid) + valid.payloadSize) == HeaderValidation::Ok);
        auto invalidMagic = valid;
        invalidMagic.magic = 0;
        assert(ValidateHeader(invalidMagic, sizeof(invalidMagic) + invalidMagic.payloadSize) == HeaderValidation::InvalidMagic);
        auto invalidVersion = valid;
        invalidVersion.version = kVersion + 1;
        assert(ValidateHeader(invalidVersion, sizeof(invalidVersion) + invalidVersion.payloadSize) == HeaderValidation::UnsupportedVersion);
        auto huge = valid;
        huge.payloadSize = kMaximumPayloadSize + 1;
        assert(ValidateHeader(huge, sizeof(huge) + huge.payloadSize) == HeaderValidation::PayloadTooLarge);
        assert(ValidateHeader(valid, sizeof(valid)) == HeaderValidation::TruncatedMessage);
        assert(ValidatePayloadShape(Command::SetClientMode, 1) == PayloadValidation::IncorrectSize);
        assert(ValidatePayloadShape(static_cast<Command>(999), 0) == PayloadValidation::UnknownCommand);

        const SetClientModeRequest request{ 1, { 2880, 1800, 120000, 1001 } };
        std::uint8_t bytes[sizeof(request)] = {};
        std::memcpy(bytes, &request, sizeof(request));
        SetClientModeRequest roundTrip = {};
        std::memcpy(&roundTrip, bytes, sizeof(roundTrip));
        assert(roundTrip.monitorIndex == request.monitorIndex);
        assert(roundTrip.mode.refreshNumerator == request.mode.refreshNumerator);
    }
}

int main()
{
    DisplayModeTests();
    ModeListTests();
    DecisionTests();
    ProtocolTests();
    std::cout << "Dynamic mode core tests passed\n";
    return 0;
}
