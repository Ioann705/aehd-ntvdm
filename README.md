# AEHD-NTVDM

**English** | [Русский](README.ru.md)

An unofficial fork of [Google Android Emulator Hypervisor Driver (AEHD)](https://github.com/google/android-emulator-hypervisor-driver) adapted for hardware acceleration of [NTVDMx64](https://github.com) on 64-bit Windows (**AMD** and **Intel** processors).

## Key Changes Compared to Upstream AEHD
* Added an Intel HAXM IOCTL compatibility layer (`\\.\HAX`, `\\.\AEHD_NTVDM`, `haxm_compat.c` / `haxm_compat.h`). The legacy `\\.\gvm` device name is disabled to avoid conflicts with the Android Emulator.
* Enabled NTVDMx64 support on both **AMD (SVM)** and **Intel (VMX)** CPUs within a single `aehd_ntvdm.sys` binary.
* Implemented dynamic physical memory slot routing (a contiguous 640 KB base block with automatic fallback to page-level mapping for EMS/loaders, splitting of overlapping XMS/DPMI regions, and `HAX_CAP_RAM_FAULTISMMIO` support for planar EGA/VGA).
* Fixed segment descriptor handling, Real/V86 mode execution, and `BOP` (`#UD`) instruction returns to properly run 16-bit and 32-bit DOS applications (including Phar Lap, DOS/4GW extenders, and GDI drivers).

## Requirements
* 64-bit Windows 7 / 8.1 / 10 / 11.
* CPU with hardware virtualization (**AMD-V / SVM** or **Intel VT-x**) enabled in BIOS/UEFI.
* Hyper-V, Windows Sandbox, and Core Isolation / Memory Integrity disabled (as the driver uses VT-x/SVM directly).
* Driver test signing mode enabled (`bcdedit /set testsigning on` with Secure Boot disabled) or signed with your own certificate.
* [NTVDMx64](https://github.com/leecher1337/ntvdmx64) installed (a build with HAXM support).

## Installation

### Automatic (Recommended)
Run `install.bat` from the folder containing the driver files (`aehd_ntvdm.sys` and `aehd_ntvdm.cer`). The script will automatically request Administrator privileges and perform all steps:
1. Install the `aehd_ntvdm.cer` test certificate into the **Trusted Root Certification Authorities** and **Trusted Publishers** stores.
2. Terminate running `ntvdm.exe` processes and stop conflicting HAXM services (`IntelHaxmNtvdm`, `intelhaxm`), switching standard `intelhaxm` to manual start.
3. Copy `aehd_ntvdm.sys` to `%SystemRoot%\System32\drivers\` and register the `IntelHaxmNtvdm` kernel service (`start= system`).
4. Start the driver and display its status.

### Manual (via Administrator Command Prompt)
1. Import the test certificate:
   ```cmd
   certutil -addstore -f "Root" aehd_ntvdm.cer
   certutil -addstore -f "TrustedPublisher" aehd_ntvdm.cer
   ```
2. Copy the driver binary:
   ```cmd
   copy /Y aehd_ntvdm.sys "%SystemRoot%\System32\drivers\aehd_ntvdm.sys"
   ```
3. Create and start the kernel service:
   ```cmd
   sc create IntelHaxmNtvdm binPath= "System32\drivers\aehd_ntvdm.sys" type= kernel start= system error= normal
   sc start IntelHaxmNtvdm
   ```

## Uninstallation

### Automatic
Run `uninstall.bat` from the distribution folder. The script terminates `ntvdm.exe`, stops and deletes the `IntelHaxmNtvdm` service, removes the driver file from `System32\drivers\`, and deletes the test certificate by its serial number.

### Manual
```cmd
sc stop IntelHaxmNtvdm
sc delete IntelHaxmNtvdm
del /F /Q "%SystemRoot%\System32\drivers\aehd_ntvdm.sys"
```
*(If the driver file is locked in memory, it will be freed/removed after rebooting Windows).*

## Building from Source
1. Install **Visual Studio** (with Desktop development with C++) and the matching **Windows Driver Kit (WDK)**.
2. Open the driver solution in Visual Studio, select the `Release` configuration and `x64` platform.
3. Build the project to produce the test-signed `aehd_ntvdm.sys` binary.

## License & Attribution
* Based on [Android Emulator Hypervisor Driver](https://github.com/google/android-emulator-hypervisor-driver) (Copyright (c) 2019 Google LLC, licensed under GPLv2).
* HAXM interface structure definitions (`vcpu_state.h`, `haxm_compat.h`) are based on [Intel HAXM](https://github.com/intel/haxm) (Copyright (c) Intel Corporation, licensed under BSD 3-Clause).
