# NitroAirPlayBridge

Standalone headless AirPlay 2 receiver bridge built on [`xenos1337/AirPlayServer`](https://github.com/xenos1337/AirPlayServer) (`v1.4.0`), streaming raw H.264 video access units, 16-bit PCM audio, and session state over Local TCP (`127.0.0.1`) to NitroStream.

## Attribution & Licensing

- **Upstream project:** `xenos1337/AirPlayServer` (fork of `fingergit/airplay2-win`), MIT License (`LICENSE`).
- **PlayFair interoperability (`AirPlayServerLib/lib/playfair`):** GNU GPL-3.0 (`PLAYFAIR-LICENSE-GPL-3.0.md`).
- **FFmpeg (`avcodec-62.dll`, `avutil-60.dll`, `swscale-9.dll`) & libplist:** LGPL-2.1-or-later (`THIRD_PARTY_NOTICES.md`).
- **Apple ALAC decoder (`AirPlayServerLib/lib/alac`):** Apache-2.0 (`ALAC-LICENSE.txt`).
- **NitroBridge additions (`NitroBridge/`):** MIT License, running as a **separate process** communicating over Local TCP so NitroStream remains cleanly isolated from GPL-3.0 components.

## Binary Protocol (`NitroBridge/nitro_bridge_protocol.h`)

- Transport: Local TCP (`127.0.0.1`, default port `19420`, `TCP_NODELAY`).
- Header: Fixed 24-byte packed `PacketHeader`:
  - `magic` (`uint32_t`): `0x4250414E` (`"NAPB"`)
  - `version` (`uint8_t`): `1`
  - `type` (`uint8_t`): `Hello(1)`, `SessionConnected(2)`, `SessionDisconnected(3)`, `VideoGeometry(4)`, `VideoH264(5)`, `AudioPcm(6)`, `AudioFlushed(7)`, `SenderPaused(8)`, `VolumeChanged(9)`, `Heartbeat(10)`
  - `flags` (`uint16_t`): keyframe flag (`1`) for `VideoH264`, paused flag (`1`) for `SenderPaused`, packed `(channels | (bits << 8))` for `AudioPcm`
  - `ptsUs` (`uint64_t`): presentation timestamp
  - `param1` (`uint32_t`): frame duration (`VideoH264`) or sample rate (`AudioPcm`)
  - `payloadSize` (`uint32_t`): payload length in bytes (`<= 8 MiB`)

## Usage

```powershell
# With Bonjour Service installed and running:
.\NitroAirPlayBridge.exe --name "Nitro AirPlay" --bridge-port 19420

# Without Bonjour Service (when an external mDNS advertiser is used):
.\NitroAirPlayBridge.exe --external-dnssd --name "Nitro AirPlay" --bridge-port 19420

# Test client (reads Hello / live stats):
.\NitroBridgeTestClient.exe --port 19420 --check-hello
```
