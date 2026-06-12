# AudioOS

AudioOS is a native, lightweight, and silent background utility for Windows 11. It monitors the real-time hardware connection and battery state of a **SteelSeries Arctis Nova 7/7X** wireless headset and automatically orchestrates Windows default playback audio routing.

---

## Features

- **Win32 System Tray Interface**: Run silently in the background without spawning any console or GUI windows.
- **Real-Time Battery Monitoring**: Dynamic hover tooltips update every 5000ms to show current battery state (e.g. `Headset: 85%` or `Headset: 85% (Charging)` when plugged in, and `Headset: Off (Speakers Active)` when powered down).
- **Automated Default Audio Routing**:
  - **State A (Headset On)**: Routes default system audio (Console, Multimedia, and Communications roles) to the device containing the name `Headphones`.
  - **State B (Headset Off)**: Drops default system audio back to your speakers (specifically looking for a device containing the name `PreSonus Eris Sub 8BT`).
- **Cached Routing Checks**: Compares desired target name with the current active Windows default playback device friendly name to ensure **zero redundant COM commands** are executed if the correct route is already active.
- **Tray Menu**: Right-click the system tray icon to view live status or exit the application cleanly (releasing all COM interfaces and tray icons).

---

## Technical Architecture

The project is compiled into a standalone `.exe` using **CMake** and **MSVC** C++20.

```
AudioOS/
├── assets/           # Icons and resource compiler scripts
├── cmake_modules/    # CMake find modules (for hidapi)
├── lib/              # HeadsetControl library code (header-only driver registry)
├── src/
│   └── audio_os_tray.cpp  # Main application (Win32 window message loop, COM router, polling)
├── CMakeLists.txt    # Project configuration file
└── vcpkg.json        # vcpkg dependencies (hidapi)
```

1. **Win32 Message Window**: Registers a hidden Window class to receive system tray callback messages (`WM_TRAY_ICON`) and timer events (`WM_TIMER`), avoiding complex multithreading.
2. **Hardware Polling**: Executes `headsetcontrol::discover()` every 5 seconds to scan the USB HID bus. If the headset is found and `getBattery()` returns a valid state, the headset is considered turned ON.
3. **Core Audio COM Integration**: Uses the undocumented COM interface `IPolicyConfig::SetDefaultEndpoint` alongside standard `IMMDeviceEnumerator` and `IPropertyStore` (using `PKEY_Device_FriendlyName` properties) to swap active default playback endpoints programmatically.

---

## Compilation Instructions

The project uses Visual Studio's built-in **vcpkg** in manifest mode to download and compile dependencies (`hidapi`).

### Prerequisites
Install **Visual Studio Build Tools 2022** (or Visual Studio Community 2022) with the **Desktop development with C++** workload checked. This installs:
- MSVC compiler
- Windows 11 SDK
- CMake
- Bundled vcpkg package manager

### Build Steps
Open **PowerShell** and run the following commands:

```powershell
# 1. Navigate to the project root
cd d:\Projects\AudioOS

# 2. Configure the CMake build system, pointing to Visual Studio's vcpkg toolchain
& "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" -B build -DCMAKE_TOOLCHAIN_FILE="C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\vcpkg\scripts\buildsystems\vcpkg.cmake" -DVCPKG_TARGET_TRIPLET=x64-windows

# 3. Build the Release binary
& "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build --target audio_os --config Release
```

The self-contained binary will be generated at:
`d:\Projects\AudioOS\build\Release\audio_os.exe`

---

## Launching at Boot via Task Scheduler

To configure the utility to run silently in the background at logon:

1. Open **Task Scheduler** from the Windows Start Menu.
2. Click **Create Basic Task...** in the right-hand panel.
3. Set the following details:
   - **Name**: `AudioOS Headset Router`
   - **Trigger**: Select **When I log on**
   - **Action**: Select **Start a program**
   - **Program/script**: `d:\Projects\AudioOS\build\Release\audio_os.exe`
   - **Start in (optional)**: `d:\Projects\AudioOS\build\Release\`
4. Finish the wizard, checking the box to **Open the Properties dialog for this task when I click Finish**.
5. In the Properties Dialog:
   - **General Tab**: Ensure **Run only when user is logged on** is selected (this is required to let the tray icon draw in the user session).
   - **Conditions Tab**: Uncheck **Start the task only if the computer is on AC power**.
   - **Settings Tab**: Uncheck **Stop the task if it runs longer than: 3 days**.
6. Save and click **OK**.
