#pragma once

#include <cstddef>
#include <cstdint>

namespace vdd::protocol
{
    constexpr std::uint32_t kMagic = 0x31444456U; // "VDD1" on little-endian Windows.
    constexpr std::uint32_t kVersion = 1;
    constexpr std::uint32_t kMaximumPayloadSize = 64U * 1024U;

    enum class Command : std::uint32_t
    {
        SetClientMode = 1,
        RestoreDefaultMode = 2,
        GetCurrentMode = 3,
        GetSupportedModes = 4,
        Ping = 5
    };

    enum class Status : std::uint32_t
    {
        Ok = 0,
        InvalidRequest,
        UnsupportedVersion,
        MonitorNotFound,
        InvalidMode,
        ModeUpdateFailed,
        MonitorRecreationFailed,
        WindowsModeApplyFailed,
        Timeout,
        InternalError,
        NotSupported
    };

    enum class ApplyMethod : std::uint32_t
    {
        None = 0,
        AlreadyActive,
        TargetModesUpdated,
        MonitorRecreated
    };

    struct MessageHeader
    {
        std::uint32_t magic;
        std::uint32_t version;
        std::uint32_t command;
        std::uint32_t payloadSize;
        std::uint64_t requestId;
    };

    struct WireDisplayMode
    {
        std::uint32_t width;
        std::uint32_t height;
        std::uint32_t refreshNumerator;
        std::uint32_t refreshDenominator;
    };

    struct MonitorRequest
    {
        std::uint32_t monitorIndex;
    };

    struct SetClientModeRequest
    {
        std::uint32_t monitorIndex;
        WireDisplayMode mode;
    };

    struct Response
    {
        Status status;
        ApplyMethod applyMethod;
        std::int32_t nativeStatus;
        std::uint32_t monitorIndex;
        WireDisplayMode mode;
        std::uint8_t containerId[16];
    };

    struct SupportedModesPayload
    {
        Response response;
        std::uint32_t modeCount;
    };

    enum class HeaderValidation
    {
        Ok,
        InvalidMagic,
        UnsupportedVersion,
        PayloadTooLarge,
        TruncatedMessage
    };

    enum class PayloadValidation
    {
        Ok,
        IncorrectSize,
        UnknownCommand
    };

    inline PayloadValidation ValidatePayloadShape(Command command, std::uint32_t payloadSize) noexcept
    {
        std::uint32_t expected = 0;
        switch (command)
        {
        case Command::SetClientMode: expected = sizeof(SetClientModeRequest); break;
        case Command::RestoreDefaultMode:
        case Command::GetCurrentMode:
        case Command::GetSupportedModes: expected = sizeof(MonitorRequest); break;
        case Command::Ping: expected = 0; break;
        default: return PayloadValidation::UnknownCommand;
        }
        return payloadSize == expected ? PayloadValidation::Ok : PayloadValidation::IncorrectSize;
    }

    inline HeaderValidation ValidateHeader(const MessageHeader& header, std::size_t bytesAvailable) noexcept
    {
        if (header.magic != kMagic) return HeaderValidation::InvalidMagic;
        if (header.version != kVersion) return HeaderValidation::UnsupportedVersion;
        if (header.payloadSize > kMaximumPayloadSize) return HeaderValidation::PayloadTooLarge;
        if (bytesAvailable < sizeof(MessageHeader) + header.payloadSize) return HeaderValidation::TruncatedMessage;
        return HeaderValidation::Ok;
    }
}

static_assert(sizeof(vdd::protocol::MessageHeader) == 24, "Unexpected protocol header layout");
static_assert(sizeof(vdd::protocol::WireDisplayMode) == 16, "Unexpected mode layout");
static_assert(sizeof(vdd::protocol::MonitorRequest) == 4, "Unexpected monitor request layout");
static_assert(sizeof(vdd::protocol::SetClientModeRequest) == 20, "Unexpected set-mode request layout");
static_assert(sizeof(vdd::protocol::Response) == 48, "Unexpected response layout");
static_assert(sizeof(vdd::protocol::SupportedModesPayload) == 52, "Unexpected supported-modes layout");
