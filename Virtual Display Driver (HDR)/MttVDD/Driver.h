#pragma once

#define NOMINMAX
#include <windows.h>
#include <bugcodes.h>
#include <wudfwdm.h>
#include <wdf.h>
#include <IddCx.h>

#include <dxgi1_5.h>
#include <d3d11_2.h>
#include <avrt.h>
#include <wrl.h>

#include <memory>
#include <vector>
#include <map>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <sstream>
#include <unordered_map>

#include "Trace.h"
#include <DisplayMode.h>
#include <DynamicModeCore.h>
#include <VddProtocol.h>

// Utility function declarations
std::vector<std::string> split(std::string& input, char delimiter);
std::string WStringToString(const std::wstring& wstr);

// Phase 5: Final Integration function declarations
NTSTATUS ValidateEdidIntegration();
NTSTATUS PerformanceMonitor();
NTSTATUS CreateFallbackConfiguration();
NTSTATUS ValidateAndSanitizeConfiguration();
NTSTATUS RunComprehensiveDiagnostics();
NTSTATUS InitializePhase5Integration();

namespace Microsoft
{
    namespace WRL
    {
        namespace Wrappers
        {
            // Adds a wrapper for thread handles to the existing set of WRL handle wrapper classes
            typedef HandleT<HandleTraits::HANDLENullTraits> Thread;
        }
    }
}

namespace Microsoft
{
    namespace IndirectDisp
    {
        struct MonitorState
        {
            std::uint32_t connectorIndex = 0;
            IDDCX_MONITOR monitorHandle = nullptr;
            GUID containerId = {};
            std::vector<std::uint8_t> monitorDescription;
            std::vector<vdd::DisplayMode> monitorModes;
            std::vector<vdd::DisplayMode> targetModes;
            std::size_t configuredModeCount = 0;
            vdd::DisplayMode defaultMode = {};
            std::optional<vdd::DisplayMode> currentRequestedMode;
            std::optional<vdd::DisplayMode> currentCommittedMode;
            bool connected = false;

            mutable std::shared_mutex modesMutex;
            std::mutex operationMutex;
        };

        /// <summary>
        /// Manages the creation and lifetime of a Direct3D render device.
        /// </summary>
        struct Direct3DDevice
        {
            Direct3DDevice(LUID AdapterLuid);
            Direct3DDevice();
            HRESULT Init();

            LUID AdapterLuid;
            Microsoft::WRL::ComPtr<IDXGIFactory5> DxgiFactory;
            Microsoft::WRL::ComPtr<IDXGIAdapter1> Adapter;
            Microsoft::WRL::ComPtr<ID3D11Device> Device;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> DeviceContext;
        };

        /// <summary>
        /// Manages a thread that consumes buffers from an indirect display swap-chain object.
        /// </summary>
        class SwapChainProcessor
        {
        public:
            SwapChainProcessor(IDDCX_SWAPCHAIN hSwapChain, std::shared_ptr<Direct3DDevice> Device, HANDLE NewFrameEvent);
            ~SwapChainProcessor();

        private:
            static DWORD CALLBACK RunThread(LPVOID Argument);

            void Run();
            void RunCore();

        public:
            IDDCX_SWAPCHAIN m_hSwapChain;
            std::shared_ptr<Direct3DDevice> m_Device;
            HANDLE m_hAvailableBufferEvent;
            Microsoft::WRL::Wrappers::Thread m_hThread;
            Microsoft::WRL::Wrappers::Event m_hTerminateEvent;
        };

        /// <summary>
        /// Custom comparator for LUID to be used in std::map
        /// </summary>
        struct LuidComparator
        {
            bool operator()(const LUID& a, const LUID& b) const
            {
                if (a.HighPart != b.HighPart)
                    return a.HighPart < b.HighPart;
                return a.LowPart < b.LowPart;
            }
        };

        /// <summary>
        /// Provides a sample implementation of an indirect display driver.
        /// </summary>
        class IndirectDeviceContext
        {
        public:
            IndirectDeviceContext(_In_ WDFDEVICE WdfDevice);
            virtual ~IndirectDeviceContext();

            void InitAdapter();
            void FinishInit();

            void CreateMonitor(unsigned int index);

            NTSTATUS SetClientMode(
                std::uint32_t monitorIndex,
                const vdd::DisplayMode& requestedMode,
                vdd::protocol::Response& response);
            NTSTATUS RestoreDefaultMode(
                std::uint32_t monitorIndex,
                vdd::protocol::Response& response);
            NTSTATUS ReloadConfiguration();
            bool GetCurrentMode(
                std::uint32_t monitorIndex,
                vdd::protocol::Response& response) const;
            bool GetSupportedModes(
                std::uint32_t monitorIndex,
                vdd::protocol::Response& response,
                std::vector<vdd::DisplayMode>& modes) const;

            MonitorState* FindMonitorState(IDDCX_MONITOR monitor) const;
            MonitorState* FindMonitorStateByDescription(const IDDCX_MONITOR_DESCRIPTION& description) const;
            void CommitMonitorMode(IDDCX_MONITOR monitor, const DISPLAYCONFIG_VIDEO_SIGNAL_INFO& signalInfo);

            void AssignSwapChain(IDDCX_MONITOR Monitor, IDDCX_SWAPCHAIN SwapChain, LUID RenderAdapter, HANDLE NewFrameEvent);
            void UnassignSwapChain(IDDCX_MONITOR Monitor);

        protected:

            WDFDEVICE m_WdfDevice;
            IDDCX_ADAPTER m_Adapter;

            std::unordered_map<std::uint32_t, std::unique_ptr<MonitorState>> m_Monitors;
            mutable std::shared_mutex m_MonitorsMutex;

            std::map<IDDCX_MONITOR, std::unique_ptr<SwapChainProcessor>> m_ProcessingThreads;
            std::mutex m_ProcessingThreadsMutex;

        public:
            static const DISPLAYCONFIG_VIDEO_SIGNAL_INFO s_KnownMonitorModes[];
            static std::vector<BYTE> s_KnownMonitorEdid;

        private:
            static std::map<LUID, std::shared_ptr<Direct3DDevice>, LuidComparator> s_DeviceCache;
            static std::mutex s_DeviceCacheMutex;
            static std::shared_ptr<Direct3DDevice> GetOrCreateDevice(LUID RenderAdapter);
            static void CleanupExpiredDevices();

            NTSTATUS CreateMonitorObject(MonitorState& state);
            NTSTATUS UpdateTargetModesInPlace(
                MonitorState& state,
                const std::vector<vdd::DisplayMode>& targetModes);
            NTSTATUS RecreateMonitorWithAdditionalMode(
                MonitorState& state,
                const vdd::DisplayMode& requestedMode);
            void StopProcessingForMonitor(IDDCX_MONITOR monitor);
        };
    }
}
