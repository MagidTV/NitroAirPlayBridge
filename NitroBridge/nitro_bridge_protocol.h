#pragma once

// MIT License
// Copyright (c) 2026 NitroStream Contributors
//
// Standalone C++17 binary protocol header for streaming AirPlay video, audio,
// and session state from NitroAirPlayBridge to NitroStream over Local TCP.

#include <cstddef>
#include <cstdint>

namespace NitroBridge {

// "NAPB" in little-endian
constexpr uint32_t kMagic = 0x4250414Eu;
constexpr uint8_t kVersion = 1;
constexpr uint16_t kDefaultBridgePort = 19420;
constexpr uint32_t kMaxPayloadBytes = 8u * 1024u * 1024u;

enum class PacketType : uint8_t {
    Hello = 1,               // UTF-8 JSON payload
    SessionConnected = 2,    // UTF-8 "<remoteName>\n<remoteDeviceId>"
    SessionDisconnected = 3, // UTF-8 "<remoteName>\n<remoteDeviceId>"
    VideoGeometry = 4,       // 16-byte VideoGeometryPayload
    VideoH264 = 5,           // Raw H.264 access unit (flags & 1 = isKey, param1 = duration)
    AudioPcm = 6,            // Raw S16LE interleaved PCM (param1 = sampleRate, flags = channels | (bits << 8))
    AudioFlushed = 7,        // Empty payload
    SenderPaused = 8,        // Empty payload (flags & 1 = paused)
    VolumeChanged = 9,       // 4-byte IEEE-754 float volumeDb
    Heartbeat = 10           // Empty payload, sent every 1s
};

constexpr uint16_t kFlagVideoKeyFrame = 0x0001u;
constexpr uint16_t kFlagSenderPaused = 0x0001u;

inline constexpr uint16_t PackAudioFlags(uint16_t channels, uint16_t bitsPerSample)
{
    return static_cast<uint16_t>((channels & 0x00FFu) | ((bitsPerSample & 0x00FFu) << 8));
}

inline constexpr uint8_t UnpackAudioChannels(uint16_t flags)
{
    return static_cast<uint8_t>(flags & 0x00FFu);
}

inline constexpr uint8_t UnpackAudioBitsPerSample(uint16_t flags)
{
    return static_cast<uint8_t>((flags >> 8) & 0x00FFu);
}

#pragma pack(push, 1)
struct PacketHeader {
    uint32_t magic;
    uint8_t version;
    uint8_t type;
    uint16_t flags;
    uint64_t ptsUs;
    uint32_t param1;
    uint32_t payloadSize;
};

struct VideoGeometryPayload {
    float sourceWidth;
    float sourceHeight;
    float outputWidth;
    float outputHeight;
};
#pragma pack(pop)

static_assert(sizeof(PacketHeader) == 24, "PacketHeader must be 24 bytes");
static_assert(sizeof(VideoGeometryPayload) == 16, "VideoGeometryPayload must be 16 bytes");

} // namespace NitroBridge
