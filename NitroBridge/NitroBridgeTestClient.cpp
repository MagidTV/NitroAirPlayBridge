#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "nitro_bridge_protocol.h"

namespace {

std::atomic<bool> g_stopRequested{false};

BOOL WINAPI ConsoleCtrlHandler(DWORD ctrlType)
{
    switch (ctrlType) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        g_stopRequested.store(true);
        return TRUE;
    default:
        return FALSE;
    }
}

bool RecvAll(SOCKET sock, void* data, size_t size)
{
    auto* ptr = static_cast<uint8_t*>(data);
    size_t got = 0;
    while (got < size && !g_stopRequested.load()) {
        const int n = ::recv(sock, reinterpret_cast<char*>(ptr + got),
                             static_cast<int>(size - got), 0);
        if (n <= 0) {
            return false;
        }
        got += static_cast<size_t>(n);
    }
    return got == size;
}

bool ParsePort(const char* text, uint16_t& outPort)
{
    if (!text || !*text) {
        return false;
    }
    char* end = nullptr;
    const unsigned long val = std::strtoul(text, &end, 10);
    if (!end || *end != '\0' || val == 0 || val > 65535) {
        return false;
    }
    outPort = static_cast<uint16_t>(val);
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    uint16_t port = NitroBridge::kDefaultBridgePort;
    bool checkHelloOnly = false;
    std::string dumpH264Path;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            if (!ParsePort(argv[++i], port)) {
                std::fprintf(stderr, "Invalid --port\n");
                return 2;
            }
        } else if (arg == "--check-hello") {
            checkHelloOnly = true;
        } else if (arg == "--dump-h264" && i + 1 < argc) {
            dumpH264Path = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::fprintf(stderr,
                "Usage: NitroBridgeTestClient.exe [--port <port>] [--check-hello] [--dump-h264 <path>]\n");
            return 0;
        } else {
            std::fprintf(stderr, "Unknown argument: %s\n", arg.c_str());
            return 2;
        }
    }

    SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);

    WSADATA wsaData{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        std::fprintf(stderr, "WSAStartup failed\n");
        return 1;
    }

    SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) {
        std::fprintf(stderr, "socket() failed: %d\n", WSAGetLastError());
        ::WSACleanup();
        return 1;
    }

    DWORD timeoutMs = checkHelloOnly ? 5000 : 3000;
    ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                 reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = ::htons(port);

    if (::connect(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        std::fprintf(stderr, "connect(127.0.0.1:%u) failed: %d\n", port, WSAGetLastError());
        ::closesocket(sock);
        ::WSACleanup();
        return 1;
    }

    std::ofstream h264Out;
    if (!dumpH264Path.empty()) {
        h264Out.open(dumpH264Path, std::ios::binary | std::ios::trunc);
        if (!h264Out.is_open()) {
            std::fprintf(stderr, "Failed to open dump file: %s\n", dumpH264Path.c_str());
            ::closesocket(sock);
            ::WSACleanup();
            return 1;
        }
    }

    bool connectedSession = false;
    bool senderPaused = false;
    NitroBridge::VideoGeometryPayload geom{};
    uint64_t videoFrames = 0;
    uint64_t videoBytes = 0;
    uint64_t audioBytes = 0;
    auto lastStats = std::chrono::steady_clock::now();

    std::vector<uint8_t> payload;
    while (!g_stopRequested.load()) {
        NitroBridge::PacketHeader hdr{};
        if (!RecvAll(sock, &hdr, sizeof(hdr))) {
            if (!g_stopRequested.load()) {
                std::fprintf(stderr, "Disconnected or read timeout\n");
            }
            ::closesocket(sock);
            ::WSACleanup();
            return checkHelloOnly ? 1 : 0;
        }

        if (hdr.magic != NitroBridge::kMagic || hdr.version != NitroBridge::kVersion ||
            hdr.payloadSize > NitroBridge::kMaxPayloadBytes) {
            std::fprintf(stderr, "Invalid packet header: magic=0x%08x ver=%u size=%u\n",
                         hdr.magic, hdr.version, hdr.payloadSize);
            ::closesocket(sock);
            ::WSACleanup();
            return 1;
        }

        payload.resize(hdr.payloadSize);
        if (hdr.payloadSize > 0 && !RecvAll(sock, payload.data(), hdr.payloadSize)) {
            std::fprintf(stderr, "Failed to read packet payload\n");
            ::closesocket(sock);
            ::WSACleanup();
            return 1;
        }

        const auto type = static_cast<NitroBridge::PacketType>(hdr.type);
        switch (type) {
        case NitroBridge::PacketType::Hello: {
            const std::string helloJson(reinterpret_cast<const char*>(payload.data()), payload.size());
            std::printf("HELLO %s\n", helloJson.c_str());
            std::fflush(stdout);
            if (checkHelloOnly) {
                ::closesocket(sock);
                ::WSACleanup();
                return 0;
            }
            break;
        }
        case NitroBridge::PacketType::SessionConnected: {
            connectedSession = true;
            const std::string info(reinterpret_cast<const char*>(payload.data()), payload.size());
            std::printf("SESSION_CONNECTED %s\n", info.c_str());
            std::fflush(stdout);
            break;
        }
        case NitroBridge::PacketType::SessionDisconnected: {
            connectedSession = false;
            const std::string info(reinterpret_cast<const char*>(payload.data()), payload.size());
            std::printf("SESSION_DISCONNECTED %s\n", info.c_str());
            std::fflush(stdout);
            break;
        }
        case NitroBridge::PacketType::VideoGeometry: {
            if (payload.size() == sizeof(geom)) {
                std::memcpy(&geom, payload.data(), sizeof(geom));
                std::printf("GEOMETRY src=%.0fx%.0f out=%.0fx%.0f\n",
                            geom.sourceWidth, geom.sourceHeight,
                            geom.outputWidth, geom.outputHeight);
                std::fflush(stdout);
            }
            break;
        }
        case NitroBridge::PacketType::VideoH264: {
            ++videoFrames;
            videoBytes += payload.size();
            if (h264Out.is_open() && !payload.empty()) {
                h264Out.write(reinterpret_cast<const char*>(payload.data()),
                              static_cast<std::streamsize>(payload.size()));
            }
            break;
        }
        case NitroBridge::PacketType::AudioPcm: {
            audioBytes += payload.size();
            break;
        }
        case NitroBridge::PacketType::SenderPaused: {
            senderPaused = (hdr.flags & NitroBridge::kFlagSenderPaused) != 0;
            std::printf("SENDER_PAUSED %s\n", senderPaused ? "true" : "false");
            std::fflush(stdout);
            break;
        }
        case NitroBridge::PacketType::AudioFlushed:
        case NitroBridge::PacketType::VolumeChanged:
        case NitroBridge::PacketType::Heartbeat:
        default:
            break;
        }

        const auto now = std::chrono::steady_clock::now();
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastStats).count();
        if (elapsedMs >= 1000) {
            const double sec = static_cast<double>(elapsedMs) / 1000.0;
            const double fps = static_cast<double>(videoFrames) / sec;
            const double vKbps = (static_cast<double>(videoBytes) * 8.0 / 1000.0) / sec;
            const double aKbps = (static_cast<double>(audioBytes) * 8.0 / 1000.0) / sec;
            std::printf("STATS session=%s paused=%s geom=%.0fx%.0f video=%.1f fps (%.0f kbps) audio=%.0f kbps\n",
                        connectedSession ? "on" : "off",
                        senderPaused ? "on" : "off",
                        geom.outputWidth, geom.outputHeight,
                        fps, vKbps, aKbps);
            std::fflush(stdout);
            videoFrames = 0;
            videoBytes = 0;
            audioBytes = 0;
            lastStats = now;
        }
    }

    ::closesocket(sock);
    ::WSACleanup();
    return 0;
}
