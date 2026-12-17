# Nitro AirPlay Bridge

Standalone, open-source headless AirPlay 2 receiver bridge for **Nitro Stream**, built on [xenos1337/AirPlayServer](https://github.com/xenos1337/AirPlayServer) (`v1.4.0`, a fork of [fingergit/airplay2-win](https://github.com/fingergit/airplay2-win)).

## Repository Contents
- `NitroBridge/` — Headless bridge executable (`NitroAirPlayBridge.exe`), binary Local TCP protocol (`nitro_bridge_protocol.h`), and built-in Windows DNS-SD advertiser (`WinDnssdAdvertiser.h` via `DnsServiceRegister`).
- `airplay2dll/` — AirPlay 2 DLL wrapper with `fgServerStartHeadlessWithDisplay`.
- `AirPlayServerLib/` — AirPlay 2 / RAOP / pairing / PlayFair / ALAC / libplist core library.
- `dnssd/` — Bonjour discovery DLL (optional fallback when Bonjour Service is installed).
- `external/ffmpeg/` — LGPL-2.1 FFmpeg headers and x64 import/runtime libraries + license notices.

## Build from Source (Windows x64, Visual Studio 2022)
```powershell
msbuild AirPlayServerLib\AirPlayLib.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143 /m
msbuild airplay2dll\airplay2dll.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143 /m
msbuild dnssd\dnssd.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143 /m
msbuild NitroBridge\NitroAirPlayBridge.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143 /m
```

## License & Attribution
- **NitroBridge & AirPlayServer core:** MIT License ([LICENSE](LICENSE))
- **PlayFair interoperability (`AirPlayServerLib/lib/playfair`):** GNU GPL-3.0 ([AirPlayServerLib/lib/playfair/LICENSE.md](AirPlayServerLib/lib/playfair/LICENSE.md))
- **FFmpeg & libplist:** LGPL-2.1-or-later ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md))
- **Apple ALAC decoder (`AirPlayServerLib/lib/alac`):** Apache-2.0 ([AirPlayServerLib/lib/alac/LICENSE](AirPlayServerLib/lib/alac/LICENSE))

Thanks to [xenos1337](https://github.com/xenos1337/AirPlayServer) and [fingergit](https://github.com/fingergit/airplay2-win).
This is an unofficial implementation. Apple, AirPlay, iPhone, and iPad are trademarks of Apple Inc.
