# Dynamic Moonlight/Sunshine display modes

This implementation lets a Sunshine prep command request a client resolution without rewriting `vdd_settings.xml`. The XML remains the base mode list. Modes first seen at runtime are kept in memory until the driver restarts.

## Requirements

- Visual Studio 2022 with the Desktop C++ and Windows Driver development workloads.
- Windows 11 SDK/WDK containing IddCx 1.10 headers.
- Windows 11 22H2 September Update or newer for `IddCxMonitorUpdateModes2`.
- A test-signed or production-signed VDD package, as required by the target system.

Microsoft documents that [`IddCxMonitorUpdateModes2`](https://learn.microsoft.com/windows-hardware/drivers/ddi/iddcx/nf-iddcx-iddcxmonitorupdatemodes2) updates the target mode list and requires IddCx 1.10. The modes Windows exposes are still constrained by the monitor description. For that reason the driver uses two paths:

1. A mode already present in the monitor mode list is selected with `IddCxMonitorUpdateModes2`; the monitor is not unplugged.
2. A new mode is added to that connector's runtime monitor list; only that monitor object is departed and recreated with the same connector index and container ID.

[`IddCxMonitorDeparture`](https://learn.microsoft.com/windows-hardware/drivers/ddi/iddcx/nf-iddcx-iddcxmonitordeparture) destroys the old monitor object. The replacement is therefore made with a new `IddCxMonitorCreate`/`IddCxMonitorArrival` sequence, not by reusing the departed handle.

## Data flow

```text
Moonlight client selection
  -> Sunshine environment variables
  -> vddctl.exe
  -> versioned MTTVirtualDisplayPipe request
  -> per-connector MonitorState
  -> UpdateModes2 or monitor recreation
  -> Windows display re-enumeration
  -> SetDisplayConfig validation and apply
```

Each `MonitorState` owns its connector index, stable deterministic `MonitorContainerId`, current monitor handle, monitor modes, target modes, default/requested/committed modes, and synchronization. Callbacks copy a mode snapshot under a shared lock and build IddCx structures after releasing the lock. Mode-changing commands are serialized per connector.

The EDID serial is made deterministic and connector-specific. This is needed because `EvtIddCxParseMonitorDescription2` receives a monitor description but no `IDDCX_MONITOR` handle; the description is used to resolve the correct per-monitor state.

## Build

Open a Developer Command Prompt for Visual Studio as Administrator:

```cmd
msbuild "Virtual Display Driver (HDR)\MttVDD.sln" /m /p:Configuration=Release /p:Platform=x64
```

For ARM64:

```cmd
msbuild "Virtual Display Driver (HDR)\MttVDD.sln" /m /p:Configuration=Release /p:Platform=ARM64
```

Run the native core tests:

```cmd
"Virtual Display Driver (HDR)\x64\Release\DynamicModesTests.exe"
```

The `vddctl` post-build step copies the utility to the `MttVDD` output directory beside the driver package. Sign/install the driver by the same process used for the existing package.

## Commands

```cmd
vddctl.exe ping
vddctl.exe get-current-mode --monitor 0
vddctl.exe get-supported-modes --monitor 0
vddctl.exe set-client-mode --monitor 0 --width 2880 --height 1800 --refresh 120
vddctl.exe set-client-mode --monitor 0 --width 2880 --height 1800 --refresh-num 120000 --refresh-den 1001
vddctl.exe restore-default-mode --monitor 0
```

`--refresh` accepts integer and decimal values. Common NTSC decimals such as `59.94` and `119.88` are converted to `60000/1001` and `120000/1001`. The explicit numerator/denominator form is preferred when exact timing is known.

## Sunshine integration

Sunshine must expose these variables to its prep command:

```text
SUNSHINE_CLIENT_WIDTH
SUNSHINE_CLIENT_HEIGHT
SUNSHINE_CLIENT_FPS
```

Prep command:

```cmd
"C:\Program Files\VirtualDisplayDriver\vddctl.exe" set-client-mode --from-sunshine-env --monitor 0
```

Undo command:

```cmd
"C:\Program Files\VirtualDisplayDriver\vddctl.exe" restore-default-mode --monitor 0
```

Manual example:

```cmd
set SUNSHINE_CLIENT_WIDTH=2560
set SUNSHINE_CLIENT_HEIGHT=1600
set SUNSHINE_CLIENT_FPS=120
vddctl.exe set-client-mode --from-sunshine-env --monitor 0
```

An already-known mode is updated without hotplug. The first use of a new mode recreates only the selected virtual monitor; a brief black screen is expected. A repeated request uses the in-memory runtime cache and does not require another hotplug.

## Protocol and pipe security

The binary protocol contains a magic value, version, command, payload size and request ID. The server reads complete headers/payloads, rejects oversized or malformed messages and returns a response for every binary command. Legacy UTF-16 commands remain available.

Pipe access is limited to LocalSystem and Administrators with full access, plus interactive users with read/write access. `Everyone` no longer has full control over display topology.

Exit codes:

| Code | Meaning |
| ---: | --- |
| 0 | success |
| 1 | invalid command line/environment |
| 2 | named pipe unavailable |
| 3 | malformed response |
| 4 | invalid mode |
| 5 | driver rejected request |
| 6 | mode/monitor did not appear before timeout |
| 7 | `SetDisplayConfig` failed |
| 8 | timeout |

## Manual integration checklist

1. Configure `1920x1080@60` and `2560x1440@60` in XML. Request `2560x1440@60`. Expect `TargetModesUpdated` or `AlreadyActive`, no monitor departure and no window relocation.
2. Request `2880x1800@120`, absent from XML. Expect one monitor recreation, the same container ID/connector, successful Windows enumeration and `SetDisplayConfig` application.
3. Request `2880x1800@120` again. Expect no second recreation.
4. Request `100x100@1000`. Expect rejection before state changes and a nonzero exit code.
5. Restore `1920x1080@60`. Expect the default mode and an available virtual monitor.
6. With two virtual monitors, change monitor 1 and verify monitor 0's mode list and handle do not change.
7. Run several commands concurrently. Requests for the same connector must serialize without vector corruption or a driver crash.

## Current limitations

- Real IddCx arrival/departure, Windows re-enumeration and `SetDisplayConfig` require an installed, signed driver and cannot be unit-tested without a Windows test machine.
- `vddctl` intentionally refuses to apply a mode unless the DisplayConfig target can be mapped to the container GUID returned by the driver through SetupAPI. It does not fall back to `DISPLAY1`, friendly-name-only matching or the first display.
- Applying a mode currently requires the virtual target to be active in the queried topology. An inactive target returns exit code 6 rather than risking a topology change on the wrong monitor.
- Adapter-level settings such as a render-GPU change can still require a PnP device restart. The old pipe `RELOAD_DRIVER` compatibility command now reloads/recreates monitor configuration and no longer calls `IddCxAdapterInitAsync` a second time.
- Runtime modes are deliberately not persisted to XML and disappear after a driver restart.
