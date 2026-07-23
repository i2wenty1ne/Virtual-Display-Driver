#define NOMINMAX
#include <windows.h>
#include <setupapi.h>
#include <initguid.h>
#include <devpkey.h>

#include <DisplayMode.h>
#include <VddProtocol.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "setupapi.lib")

namespace
{
    constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\MTTVirtualDisplayPipe";
    constexpr GUID kMonitorInterfaceClass =
        { 0xe6f07b5f, 0xee97, 0x4a90, { 0xb0, 0x76, 0x33, 0xf5, 0x7b, 0xf4, 0xea, 0xa7 } };

    enum ExitCode
    {
        Success = 0,
        InvalidCommandLine = 1,
        PipeUnavailable = 2,
        InvalidResponse = 3,
        InvalidMode = 4,
        DriverRejectedRequest = 5,
        ModeDidNotAppear = 6,
        SetDisplayConfigFailed = 7,
        TimedOut = 8
    };

    struct UniqueHandle
    {
        HANDLE value = INVALID_HANDLE_VALUE;
        ~UniqueHandle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
        UniqueHandle() = default;
        explicit UniqueHandle(HANDLE handle) : value(handle) {}
        UniqueHandle(const UniqueHandle&) = delete;
        UniqueHandle& operator=(const UniqueHandle&) = delete;
    };

    std::wstring LastErrorText(DWORD error)
    {
        wchar_t* buffer = nullptr;
        const DWORD length = FormatMessageW(
            FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
            nullptr, error, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
        std::wstring result = length && buffer ? std::wstring(buffer, length) : L"unknown error";
        if (buffer) LocalFree(buffer);
        while (!result.empty() && (result.back() == L'\r' || result.back() == L'\n')) result.pop_back();
        return result;
    }

    bool TransferWithTimeout(
        HANDLE pipe,
        bool write,
        void* buffer,
        DWORD byteCount,
        DWORD& transferred,
        DWORD timeoutMilliseconds)
    {
        UniqueHandle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (event.value == INVALID_HANDLE_VALUE || event.value == nullptr) return false;
        OVERLAPPED overlapped = {};
        overlapped.hEvent = event.value;
        transferred = 0;
        const BOOL started = write
            ? WriteFile(pipe, buffer, byteCount, &transferred, &overlapped)
            : ReadFile(pipe, buffer, byteCount, &transferred, &overlapped);
        if (started) return true;

        const DWORD startError = GetLastError();
        if (startError != ERROR_IO_PENDING) return false;
        const DWORD waitResult = WaitForSingleObject(event.value, timeoutMilliseconds);
        if (waitResult != WAIT_OBJECT_0)
        {
            CancelIoEx(pipe, &overlapped);
            WaitForSingleObject(event.value, INFINITE);
            return false;
        }
        return GetOverlappedResult(pipe, &overlapped, &transferred, FALSE) != FALSE;
    }

    bool ReadExact(HANDLE pipe, void* destination, DWORD byteCount, DWORD timeoutMilliseconds)
    {
        auto* output = static_cast<std::uint8_t*>(destination);
        DWORD totalRead = 0;
        while (totalRead < byteCount)
        {
            DWORD bytesRead = 0;
            if (!TransferWithTimeout(pipe, false, output + totalRead, byteCount - totalRead,
                bytesRead, timeoutMilliseconds) || bytesRead == 0) return false;
            totalRead += bytesRead;
        }
        return true;
    }

    bool WriteExact(HANDLE pipe, const void* source, DWORD byteCount, DWORD timeoutMilliseconds)
    {
        // WriteFile takes a non-const pointer only through the shared helper; it
        // never modifies the supplied bytes for a write operation.
        auto* input = const_cast<std::uint8_t*>(static_cast<const std::uint8_t*>(source));
        DWORD totalWritten = 0;
        while (totalWritten < byteCount)
        {
            DWORD bytesWritten = 0;
            if (!TransferWithTimeout(pipe, true, input + totalWritten, byteCount - totalWritten,
                bytesWritten, timeoutMilliseconds) || bytesWritten == 0) return false;
            totalWritten += bytesWritten;
        }
        return true;
    }

    std::optional<std::uint32_t> ParseUnsigned(const std::wstring& text)
    {
        if (text.empty() || text[0] == L'-') return std::nullopt;
        wchar_t* end = nullptr;
        errno = 0;
        const unsigned long value = std::wcstoul(text.c_str(), &end, 10);
        if (errno != 0 || end == text.c_str() || *end != L'\0' || value > UINT32_MAX) return std::nullopt;
        return static_cast<std::uint32_t>(value);
    }

    std::optional<std::pair<std::uint32_t, std::uint32_t>> ParseRefresh(const std::wstring& text)
    {
        if (text.empty() || text[0] == L'-') return std::nullopt;
        wchar_t* end = nullptr;
        const double value = std::wcstod(text.c_str(), &end);
        if (end == text.c_str() || *end != L'\0' || !std::isfinite(value) || value <= 0.0) return std::nullopt;

        struct FractionalRate { double decimal; std::uint32_t numerator; };
        constexpr FractionalRate rates[] = {
            { 23.976, 24000 }, { 29.970, 30000 }, { 47.952, 48000 },
            { 59.940, 60000 }, { 95.904, 96000 }, { 119.880, 120000 }
        };
        for (const auto& rate : rates)
        {
            if (std::abs(value - rate.decimal) < 0.0006) return std::make_pair(rate.numerator, 1001U);
        }

        const auto point = text.find(L'.');
        std::uint64_t denominator = 1;
        std::wstring digits = text;
        if (point != std::wstring::npos)
        {
            const std::size_t decimals = text.size() - point - 1;
            if (decimals > 6) return std::nullopt;
            digits.erase(point, 1);
            for (std::size_t index = 0; index < decimals; ++index) denominator *= 10;
        }
        const auto numeratorValue = ParseUnsigned(digits);
        if (!numeratorValue || denominator > UINT32_MAX) return std::nullopt;
        const auto divisor = std::gcd(numeratorValue.value(), static_cast<std::uint32_t>(denominator));
        return std::make_pair(numeratorValue.value() / divisor,
            static_cast<std::uint32_t>(denominator) / divisor);
    }

    std::optional<std::wstring> EnvironmentValue(const wchar_t* name)
    {
        const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
        if (required == 0) return std::nullopt;
        std::wstring value(required, L'\0');
        const DWORD written = GetEnvironmentVariableW(name, value.data(), required);
        if (written == 0 || written >= required) return std::nullopt;
        value.resize(written);
        return value;
    }

    struct DriverReply
    {
        vdd::protocol::Response response = {};
        std::vector<vdd::protocol::WireDisplayMode> modes;
    };

    std::optional<DriverReply> SendRequest(
        vdd::protocol::Command command,
        const void* payload,
        std::uint32_t payloadSize,
        DWORD timeoutMilliseconds)
    {
        if (!WaitNamedPipeW(kPipeName, timeoutMilliseconds)) return std::nullopt;
        UniqueHandle pipe(CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
            OPEN_EXISTING, FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OVERLAPPED, nullptr));
        if (pipe.value == INVALID_HANDLE_VALUE) return std::nullopt;

        DWORD mode = PIPE_READMODE_MESSAGE;
        SetNamedPipeHandleState(pipe.value, &mode, nullptr, nullptr);
        const auto requestId = static_cast<std::uint64_t>(GetTickCount64());
        const vdd::protocol::MessageHeader header{
            vdd::protocol::kMagic, vdd::protocol::kVersion,
            static_cast<std::uint32_t>(command), payloadSize, requestId };
        if (!WriteExact(pipe.value, &header, sizeof(header), timeoutMilliseconds) ||
            (payloadSize != 0 && !WriteExact(pipe.value, payload, payloadSize, timeoutMilliseconds))) return std::nullopt;

        vdd::protocol::MessageHeader responseHeader = {};
        if (!ReadExact(pipe.value, &responseHeader, sizeof(responseHeader), timeoutMilliseconds)) return std::nullopt;
        if (responseHeader.magic != vdd::protocol::kMagic ||
            responseHeader.version != vdd::protocol::kVersion ||
            responseHeader.command != header.command ||
            responseHeader.requestId != requestId ||
            responseHeader.payloadSize > vdd::protocol::kMaximumPayloadSize) return std::nullopt;

        std::vector<std::uint8_t> bytes(responseHeader.payloadSize);
        if (!bytes.empty() && !ReadExact(pipe.value, bytes.data(), static_cast<DWORD>(bytes.size()),
            timeoutMilliseconds)) return std::nullopt;
        DriverReply reply;
        if (command == vdd::protocol::Command::GetSupportedModes)
        {
            if (bytes.size() < sizeof(vdd::protocol::SupportedModesPayload)) return std::nullopt;
            vdd::protocol::SupportedModesPayload modesPayload = {};
            std::memcpy(&modesPayload, bytes.data(), sizeof(modesPayload));
            const std::size_t expected = sizeof(modesPayload) +
                static_cast<std::size_t>(modesPayload.modeCount) * sizeof(vdd::protocol::WireDisplayMode);
            if (expected != bytes.size()) return std::nullopt;
            reply.response = modesPayload.response;
            reply.modes.resize(modesPayload.modeCount);
            if (!reply.modes.empty())
            {
                std::memcpy(reply.modes.data(), bytes.data() + sizeof(modesPayload),
                    reply.modes.size() * sizeof(reply.modes.front()));
            }
        }
        else
        {
            if (bytes.size() != sizeof(vdd::protocol::Response)) return std::nullopt;
            std::memcpy(&reply.response, bytes.data(), sizeof(reply.response));
        }
        return reply;
    }

    bool GuidEqual(const GUID& left, const GUID& right) noexcept
    {
        return std::memcmp(&left, &right, sizeof(GUID)) == 0;
    }

    std::optional<GUID> ContainerIdForDevicePath(const wchar_t* monitorDevicePath)
    {
        HDEVINFO deviceInfo = SetupDiGetClassDevsW(&kMonitorInterfaceClass, nullptr, nullptr,
            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (deviceInfo == INVALID_HANDLE_VALUE) return std::nullopt;

        std::optional<GUID> result;
        for (DWORD index = 0; !result.has_value(); ++index)
        {
            SP_DEVICE_INTERFACE_DATA interfaceData{ sizeof(interfaceData) };
            if (!SetupDiEnumDeviceInterfaces(deviceInfo, nullptr, &kMonitorInterfaceClass, index, &interfaceData))
            {
                if (GetLastError() == ERROR_NO_MORE_ITEMS) break;
                continue;
            }
            DWORD required = 0;
            SetupDiGetDeviceInterfaceDetailW(deviceInfo, &interfaceData, nullptr, 0, &required, nullptr);
            if (required == 0) continue;
            std::vector<std::uint8_t> detailBytes(required);
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detailBytes.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            SP_DEVINFO_DATA devInfo{ sizeof(devInfo) };
            if (!SetupDiGetDeviceInterfaceDetailW(deviceInfo, &interfaceData, detail, required, nullptr, &devInfo)) continue;
            if (_wcsicmp(detail->DevicePath, monitorDevicePath) != 0) continue;

            DEVPROPTYPE propertyType = 0;
            GUID containerId = {};
            DWORD propertySize = sizeof(containerId);
            if (SetupDiGetDevicePropertyW(deviceInfo, &devInfo, &DEVPKEY_Device_ContainerId,
                &propertyType, reinterpret_cast<PBYTE>(&containerId), propertySize, nullptr, 0) &&
                propertyType == DEVPROP_TYPE_GUID)
            {
                result = containerId;
            }
        }
        SetupDiDestroyDeviceInfoList(deviceInfo);
        return result;
    }

    bool QueryDisplayState(
        UINT32 flags,
        std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
        std::vector<DISPLAYCONFIG_MODE_INFO>& modes)
    {
        for (int attempt = 0; attempt < 5; ++attempt)
        {
            UINT32 pathCount = 0, modeCount = 0;
            LONG error = GetDisplayConfigBufferSizes(flags, &pathCount, &modeCount);
            if (error != ERROR_SUCCESS) return false;
            paths.resize(pathCount);
            modes.resize(modeCount);
            error = QueryDisplayConfig(flags, &pathCount, paths.data(), &modeCount, modes.data(), nullptr);
            if (error == ERROR_INSUFFICIENT_BUFFER) continue;
            if (error != ERROR_SUCCESS) return false;
            paths.resize(pathCount);
            modes.resize(modeCount);
            return true;
        }
        return false;
    }

    std::optional<std::size_t> FindTargetPath(
        const std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
        const GUID& expectedContainerId)
    {
        for (std::size_t index = 0; index < paths.size(); ++index)
        {
            DISPLAYCONFIG_TARGET_DEVICE_NAME targetName = {};
            targetName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
            targetName.header.size = sizeof(targetName);
            targetName.header.adapterId = paths[index].targetInfo.adapterId;
            targetName.header.id = paths[index].targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&targetName.header) != ERROR_SUCCESS ||
                targetName.monitorDevicePath[0] == L'\0') continue;
            const auto containerId = ContainerIdForDevicePath(targetName.monitorDevicePath);
            if (containerId.has_value() && GuidEqual(containerId.value(), expectedContainerId)) return index;
        }
        return std::nullopt;
    }

    DISPLAYCONFIG_VIDEO_SIGNAL_INFO SignalForMode(const vdd::DisplayMode& inputMode)
    {
        const auto mode = inputMode.Normalized();
        DISPLAYCONFIG_VIDEO_SIGNAL_INFO signal = {};
        signal.activeSize.cx = signal.totalSize.cx = mode.width;
        signal.activeSize.cy = signal.totalSize.cy = mode.height;
        signal.vSyncFreq.Numerator = mode.refreshNumerator;
        signal.vSyncFreq.Denominator = mode.refreshDenominator;
        signal.hSyncFreq.Numerator = mode.refreshNumerator * mode.height;
        signal.hSyncFreq.Denominator = mode.refreshDenominator;
        signal.pixelRate = static_cast<UINT64>(mode.width) * mode.height *
            mode.refreshNumerator / mode.refreshDenominator;
        signal.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
        signal.AdditionalSignalInfo.videoStandard = 255;
        signal.AdditionalSignalInfo.vSyncFreqDivider = 1;
        return signal;
    }

    enum class ApplyResult { Success, NotFound, ValidationFailed, ApplyFailed };

    bool CurrentModeMatches(const GUID& containerId, const vdd::DisplayMode& requestedMode)
    {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths;
        std::vector<DISPLAYCONFIG_MODE_INFO> modes;
        if (!QueryDisplayState(QDC_ONLY_ACTIVE_PATHS, paths, modes)) return false;
        const auto pathIndex = FindTargetPath(paths, containerId);
        if (!pathIndex.has_value()) return false;
        const auto& path = paths[pathIndex.value()];
        if (path.sourceInfo.modeInfoIdx == DISPLAYCONFIG_PATH_MODE_IDX_INVALID ||
            path.targetInfo.modeInfoIdx == DISPLAYCONFIG_PATH_MODE_IDX_INVALID ||
            path.sourceInfo.modeInfoIdx >= modes.size() || path.targetInfo.modeInfoIdx >= modes.size()) return false;
        const auto& sourceMode = modes[path.sourceInfo.modeInfoIdx];
        const auto& targetMode = modes[path.targetInfo.modeInfoIdx];
        if (sourceMode.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE ||
            targetMode.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) return false;
        const auto& signal = targetMode.targetMode.targetVideoSignalInfo;
        const vdd::DisplayMode activeMode{ sourceMode.sourceMode.width, sourceMode.sourceMode.height,
            signal.vSyncFreq.Numerator, signal.vSyncFreq.Denominator };
        return activeMode == requestedMode;
    }

    ApplyResult TryApplyMode(
        const GUID& containerId,
        const vdd::DisplayMode& requestedMode,
        bool apply,
        LONG& error)
    {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths;
        std::vector<DISPLAYCONFIG_MODE_INFO> modes;
        if (!QueryDisplayState(QDC_ONLY_ACTIVE_PATHS, paths, modes))
        {
            error = GetLastError();
            return ApplyResult::NotFound;
        }
        const auto pathIndex = FindTargetPath(paths, containerId);
        if (!pathIndex.has_value()) return ApplyResult::NotFound;
        auto& path = paths[pathIndex.value()];
        if (path.sourceInfo.modeInfoIdx == DISPLAYCONFIG_PATH_MODE_IDX_INVALID ||
            path.targetInfo.modeInfoIdx == DISPLAYCONFIG_PATH_MODE_IDX_INVALID ||
            path.sourceInfo.modeInfoIdx >= modes.size() || path.targetInfo.modeInfoIdx >= modes.size())
        {
            return ApplyResult::NotFound;
        }

        auto& sourceMode = modes[path.sourceInfo.modeInfoIdx];
        auto& targetMode = modes[path.targetInfo.modeInfoIdx];
        if (sourceMode.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE ||
            targetMode.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) return ApplyResult::NotFound;

        sourceMode.sourceMode.width = requestedMode.width;
        sourceMode.sourceMode.height = requestedMode.height;
        targetMode.targetMode.targetVideoSignalInfo = SignalForMode(requestedMode);
        path.targetInfo.refreshRate.Numerator = requestedMode.refreshNumerator;
        path.targetInfo.refreshRate.Denominator = requestedMode.refreshDenominator;
        path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;

        UINT32 flags = SDC_USE_SUPPLIED_DISPLAY_CONFIG;
        flags |= apply ? (SDC_APPLY | SDC_SAVE_TO_DATABASE) : SDC_VALIDATE;
        error = SetDisplayConfig(static_cast<UINT32>(paths.size()), paths.data(),
            static_cast<UINT32>(modes.size()), modes.data(), flags);
        if (error == ERROR_SUCCESS) return ApplyResult::Success;
        return apply ? ApplyResult::ApplyFailed : ApplyResult::ValidationFailed;
    }

    int WaitForAndApplyMode(
        const vdd::protocol::Response& response,
        std::chrono::milliseconds timeout)
    {
        GUID containerId = {};
        std::memcpy(&containerId, response.containerId, sizeof(containerId));
        const vdd::DisplayMode mode{ response.mode.width, response.mode.height,
            response.mode.refreshNumerator, response.mode.refreshDenominator };
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        LONG lastError = ERROR_NOT_FOUND;
        while (std::chrono::steady_clock::now() < deadline)
        {
            const auto validation = TryApplyMode(containerId, mode, false, lastError);
            if (validation == ApplyResult::Success)
            {
                const auto applied = TryApplyMode(containerId, mode, true, lastError);
                if (applied == ApplyResult::Success)
                {
                    while (std::chrono::steady_clock::now() < deadline)
                    {
                        if (CurrentModeMatches(containerId, mode))
                        {
                            std::wcout << L"Режим применён: " << mode.width << L"x" << mode.height
                                << L" @ " << mode.refreshNumerator << L"/" << mode.refreshDenominator << L" Гц\n";
                            return Success;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    }
                    std::wcerr << L"SetDisplayConfig вернул success, но активный режим не подтвердился\n";
                    return TimedOut;
                }
                std::wcerr << L"SetDisplayConfig завершился ошибкой " << lastError
                    << L": " << LastErrorText(lastError) << L"\n";
                return SetDisplayConfigFailed;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
        std::wcerr << L"Запрошенный режим не появился в Display Configuration за отведённое время"
            << L" (последняя ошибка " << lastError << L")\n";
        return ModeDidNotAppear;
    }

    const wchar_t* StatusText(vdd::protocol::Status status)
    {
        using Status = vdd::protocol::Status;
        switch (status)
        {
        case Status::Ok: return L"ok";
        case Status::InvalidRequest: return L"invalid request";
        case Status::UnsupportedVersion: return L"unsupported protocol version";
        case Status::MonitorNotFound: return L"monitor not found";
        case Status::InvalidMode: return L"invalid mode";
        case Status::ModeUpdateFailed: return L"target mode update failed";
        case Status::MonitorRecreationFailed: return L"monitor recreation failed";
        case Status::Timeout: return L"timeout";
        case Status::NotSupported: return L"IddCxMonitorUpdateModes2 is unavailable";
        default: return L"internal error";
        }
    }

    void Usage()
    {
        std::wcout <<
            L"vddctl commands:\n"
            L"  ping\n"
            L"  get-current-mode --monitor N\n"
            L"  get-supported-modes --monitor N\n"
            L"  restore-default-mode --monitor N\n"
            L"  set-client-mode --monitor N --width W --height H --refresh FPS\n"
            L"  set-client-mode --monitor N --width W --height H --refresh-num N --refresh-den D\n"
            L"  set-client-mode --from-sunshine-env --monitor N\n";
    }
}

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2)
    {
        Usage();
        return InvalidCommandLine;
    }
    const std::wstring command = argv[1];
    std::optional<std::uint32_t> monitorIndex;
    std::optional<std::uint32_t> width;
    std::optional<std::uint32_t> height;
    std::optional<std::uint32_t> refreshNumerator;
    std::optional<std::uint32_t> refreshDenominator;
    std::optional<std::wstring> refreshText;
    bool fromSunshine = false;

    for (int index = 2; index < argc; ++index)
    {
        const std::wstring argument = argv[index];
        if (argument == L"--from-sunshine-env") { fromSunshine = true; continue; }
        if (index + 1 >= argc)
        {
            std::wcerr << L"Нет значения для " << argument << L"\n";
            return InvalidCommandLine;
        }
        const std::wstring value = argv[++index];
        if (argument == L"--monitor") monitorIndex = ParseUnsigned(value);
        else if (argument == L"--width") width = ParseUnsigned(value);
        else if (argument == L"--height") height = ParseUnsigned(value);
        else if (argument == L"--refresh") refreshText = value;
        else if (argument == L"--refresh-num") refreshNumerator = ParseUnsigned(value);
        else if (argument == L"--refresh-den") refreshDenominator = ParseUnsigned(value);
        else
        {
            std::wcerr << L"Неизвестный аргумент: " << argument << L"\n";
            return InvalidCommandLine;
        }
    }

    if (command == L"ping")
    {
        const auto reply = SendRequest(vdd::protocol::Command::Ping, nullptr, 0, 5000);
        if (!reply) { std::wcerr << L"Named pipe недоступен\n"; return PipeUnavailable; }
        if (reply->response.status != vdd::protocol::Status::Ok) return DriverRejectedRequest;
        std::wcout << L"pong\n";
        return Success;
    }

    if (!monitorIndex.has_value())
    {
        std::wcerr << L"Требуется --monitor N\n";
        return InvalidCommandLine;
    }

    vdd::protocol::Command protocolCommand;
    std::vector<std::uint8_t> payload;
    if (command == L"set-client-mode")
    {
        if (fromSunshine)
        {
            const auto environmentWidth = EnvironmentValue(L"SUNSHINE_CLIENT_WIDTH");
            const auto environmentHeight = EnvironmentValue(L"SUNSHINE_CLIENT_HEIGHT");
            const auto environmentFps = EnvironmentValue(L"SUNSHINE_CLIENT_FPS");
            if (!environmentWidth || !environmentHeight || !environmentFps)
            {
                std::wcerr << L"Sunshine не передал SUNSHINE_CLIENT_WIDTH, SUNSHINE_CLIENT_HEIGHT или SUNSHINE_CLIENT_FPS\n";
                return InvalidCommandLine;
            }
            width = ParseUnsigned(*environmentWidth);
            height = ParseUnsigned(*environmentHeight);
            refreshText = *environmentFps;
        }
        if (refreshText.has_value())
        {
            const auto refresh = ParseRefresh(refreshText.value());
            if (!refresh) { std::wcerr << L"Некорректная частота\n"; return InvalidCommandLine; }
            refreshNumerator = refresh->first;
            refreshDenominator = refresh->second;
        }
        if (!width || !height || !refreshNumerator || !refreshDenominator)
        {
            std::wcerr << L"Для set-client-mode нужны width, height и refresh\n";
            return InvalidCommandLine;
        }
        const vdd::DisplayMode mode{ *width, *height, *refreshNumerator, *refreshDenominator };
        if (vdd::ValidateDisplayMode(mode) != vdd::DisplayModeValidation::Ok)
        {
            std::wcerr << L"Режим не прошёл локальную проверку\n";
            return InvalidMode;
        }
        const vdd::protocol::SetClientModeRequest request{
            *monitorIndex, { mode.width, mode.height, mode.refreshNumerator, mode.refreshDenominator } };
        payload.resize(sizeof(request));
        std::memcpy(payload.data(), &request, sizeof(request));
        protocolCommand = vdd::protocol::Command::SetClientMode;
    }
    else
    {
        const vdd::protocol::MonitorRequest request{ *monitorIndex };
        payload.resize(sizeof(request));
        std::memcpy(payload.data(), &request, sizeof(request));
        if (command == L"restore-default-mode") protocolCommand = vdd::protocol::Command::RestoreDefaultMode;
        else if (command == L"get-current-mode") protocolCommand = vdd::protocol::Command::GetCurrentMode;
        else if (command == L"get-supported-modes") protocolCommand = vdd::protocol::Command::GetSupportedModes;
        else { Usage(); return InvalidCommandLine; }
    }

    const auto reply = SendRequest(protocolCommand, payload.data(), static_cast<std::uint32_t>(payload.size()), 5000);
    if (!reply)
    {
        std::wcerr << L"Не удалось получить корректный ответ от драйвера\n";
        return PipeUnavailable;
    }
    if (reply->response.status != vdd::protocol::Status::Ok)
    {
        std::wcerr << L"Драйвер отклонил запрос: " << StatusText(reply->response.status)
            << L", NTSTATUS=" << reply->response.nativeStatus << L"\n";
        return reply->response.status == vdd::protocol::Status::InvalidMode
            ? InvalidMode : DriverRejectedRequest;
    }

    if (protocolCommand == vdd::protocol::Command::GetSupportedModes)
    {
        for (const auto& mode : reply->modes)
        {
            std::wcout << mode.width << L"x" << mode.height << L" @ "
                << mode.refreshNumerator << L"/" << mode.refreshDenominator << L" Hz\n";
        }
        return Success;
    }
    if (protocolCommand == vdd::protocol::Command::GetCurrentMode)
    {
        const auto& mode = reply->response.mode;
        std::wcout << mode.width << L"x" << mode.height << L" @ "
            << mode.refreshNumerator << L"/" << mode.refreshDenominator << L" Hz\n";
        return Success;
    }

    return WaitForAndApplyMode(reply->response, std::chrono::seconds(10));
}
