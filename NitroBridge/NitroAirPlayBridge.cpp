#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Airplay2Head.h"
#include "WinDnssdAdvertiser.h"
#include "nitro_bridge_protocol.h"

namespace {

constexpr size_t kMaxVideoQueuePackets = 60;
constexpr size_t kMaxVideoQueueBytes = 32u * 1024u * 1024u;
constexpr size_t kMaxAudioQueuePackets = 24;

struct OutboundPacket {
    NitroBridge::PacketHeader header{};
    std::vector<uint8_t> payload;
};

enum class DnssdMode {
    Auto,
    Bonjour,
    WinDnssd,
    External
};

struct BridgeOptions {
    std::string receiverName = "Nitro AirPlay";
    uint16_t bridgePort = NitroBridge::kDefaultBridgePort;
    uint16_t airplayPort = 7001;
    uint16_t raopPort = 5001;
    uint32_t displayWidth = 2560;
    uint32_t displayHeight = 1440;
    DnssdMode dnssdMode = DnssdMode::Auto;
    std::string hwAddr;
    bool verbose = false;
};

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

std::string JsonEscape(const std::string& input)
{
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char ch : input) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", ch);
                out += buf;
            } else {
                out += static_cast<char>(ch);
            }
            break;
        }
    }
    return out;
}

OutboundPacket MakePacket(NitroBridge::PacketType type, uint16_t flags,
                          uint64_t ptsUs, uint32_t param1,
                          const void* data, uint32_t size)
{
    OutboundPacket pkt;
    pkt.header.magic = NitroBridge::kMagic;
    pkt.header.version = NitroBridge::kVersion;
    pkt.header.type = static_cast<uint8_t>(type);
    pkt.header.flags = flags;
    pkt.header.ptsUs = ptsUs;
    pkt.header.param1 = param1;
    pkt.header.payloadSize = size;
    if (data && size > 0) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        pkt.payload.assign(bytes, bytes + size);
    }
    return pkt;
}

bool SendAll(SOCKET sock, const void* data, size_t size)
{
    const auto* ptr = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < size && !g_stopRequested.load()) {
        const int chunk = static_cast<int>((std::min)(size - sent, static_cast<size_t>(1024 * 1024)));
        const int n = ::send(sock, reinterpret_cast<const char*>(ptr + sent), chunk, 0);
        if (n <= 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return sent == size;
}

bool SendPacket(SOCKET sock, const OutboundPacket& pkt)
{
    if (!SendAll(sock, &pkt.header, sizeof(pkt.header))) {
        return false;
    }
    if (!pkt.payload.empty() && !SendAll(sock, pkt.payload.data(), pkt.payload.size())) {
        return false;
    }
    return true;
}

class TcpBridgeServer {
public:
    explicit TcpBridgeServer(const BridgeOptions& options)
        : m_options(options)
    {
    }

    ~TcpBridgeServer()
    {
        Stop();
    }

    bool Start()
    {
        m_listenSock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (m_listenSock == INVALID_SOCKET) {
            std::fprintf(stderr, "[NitroAirPlayBridge] socket() failed: %d\n", WSAGetLastError());
            return false;
        }

        BOOL reuse = TRUE;
        ::setsockopt(m_listenSock, SOL_SOCKET, SO_REUSEADDR,
                     reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
        addr.sin_port = ::htons(m_options.bridgePort);

        if (::bind(m_listenSock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            std::fprintf(stderr, "[NitroAirPlayBridge] bind(127.0.0.1:%u) failed: %d\n",
                         m_options.bridgePort, WSAGetLastError());
            ::closesocket(m_listenSock);
            m_listenSock = INVALID_SOCKET;
            return false;
        }

        if (::listen(m_listenSock, 1) == SOCKET_ERROR) {
            std::fprintf(stderr, "[NitroAirPlayBridge] listen() failed: %d\n", WSAGetLastError());
            ::closesocket(m_listenSock);
            m_listenSock = INVALID_SOCKET;
            return false;
        }

        m_running.store(true);
        m_acceptThread = std::thread(&TcpBridgeServer::AcceptLoop, this);
        m_sendThread = std::thread(&TcpBridgeServer::SendLoop, this);
        return true;
    }

    void Stop()
    {
        m_running.store(false);
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            m_queueCv.notify_all();
        }
        if (m_listenSock != INVALID_SOCKET) {
            ::closesocket(m_listenSock);
            m_listenSock = INVALID_SOCKET;
        }
        CloseClientSocket();
        if (m_acceptThread.joinable()) {
            m_acceptThread.join();
        }
        if (m_sendThread.joinable()) {
            m_sendThread.join();
        }
    }

    void OnConnected(const std::string& name, const std::string& deviceId)
    {
        std::string payload = name + "\n" + deviceId;
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            m_connected = true;
            m_remoteName = name;
            m_remoteDeviceId = deviceId;
            m_hasGeometry = false;
            m_senderPaused = false;
            m_hasLastKeyFrame = false;
            m_lastKeyFrame = OutboundPacket{};
            m_videoQueue.clear();
            m_videoQueueBytes = 0;
            m_audioQueue.clear();
            m_controlQueue.push_back(MakePacket(
                NitroBridge::PacketType::SessionConnected, 0, 0, 0,
                payload.data(), static_cast<uint32_t>(payload.size())));
        }
        m_queueCv.notify_one();
    }

    void OnDisconnected(const std::string& name, const std::string& deviceId)
    {
        std::string payload = name + "\n" + deviceId;
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            m_connected = false;
            m_remoteName.clear();
            m_remoteDeviceId.clear();
            m_hasGeometry = false;
            m_senderPaused = false;
            m_hasLastKeyFrame = false;
            m_lastKeyFrame = OutboundPacket{};
            m_videoQueue.clear();
            m_videoQueueBytes = 0;
            m_audioQueue.clear();
            m_controlQueue.push_back(MakePacket(
                NitroBridge::PacketType::SessionDisconnected, 0, 0, 0,
                payload.data(), static_cast<uint32_t>(payload.size())));
        }
        m_queueCv.notify_one();
    }

    void OnGeometryChanged(float sourceW, float sourceH, float outputW, float outputH)
    {
        NitroBridge::VideoGeometryPayload geom{sourceW, sourceH, outputW, outputH};
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            m_hasGeometry = true;
            m_geometry = geom;
            m_controlQueue.push_back(MakePacket(
                NitroBridge::PacketType::VideoGeometry, 0, 0, 0,
                &geom, sizeof(geom)));
        }
        m_queueCv.notify_one();
    }

    void OnSenderPaused(bool paused)
    {
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            m_senderPaused = paused;
            m_controlQueue.push_back(MakePacket(
                NitroBridge::PacketType::SenderPaused,
                paused ? NitroBridge::kFlagSenderPaused : 0,
                0, 0, nullptr, 0));
        }
        m_queueCv.notify_one();
    }

    void OnAudioFlushed()
    {
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            m_audioQueue.clear();
            m_controlQueue.push_back(MakePacket(
                NitroBridge::PacketType::AudioFlushed, 0, 0, 0, nullptr, 0));
        }
        m_queueCv.notify_one();
    }

    void OnVolumeChanged(float volumeDb)
    {
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            m_controlQueue.push_back(MakePacket(
                NitroBridge::PacketType::VolumeChanged, 0, 0, 0,
                &volumeDb, sizeof(volumeDb)));
        }
        m_queueCv.notify_one();
    }

    void OnVideoH264(const SFgH264AccessUnit* au)
    {
        if (!au || !au->data || au->dataLen == 0 || au->dataLen > NitroBridge::kMaxPayloadBytes) {
            return;
        }
        const uint16_t flags = au->isKey ? NitroBridge::kFlagVideoKeyFrame : 0;
        OutboundPacket pkt = MakePacket(
            NitroBridge::PacketType::VideoH264, flags, au->pts, au->duration,
            au->data, au->dataLen);

        std::lock_guard<std::mutex> lock(m_queueMutex);
        if (au->isKey) {
            m_lastKeyFrame = pkt;
            m_hasLastKeyFrame = true;
        }
        if (!HasClientLocked()) {
            return;
        }

        // Drop queued video forward to a keyframe if the client falls behind.
        if (m_videoQueue.size() >= kMaxVideoQueuePackets ||
            m_videoQueueBytes + pkt.payload.size() > kMaxVideoQueueBytes) {
            if (au->isKey) {
                m_videoQueue.clear();
                m_videoQueueBytes = 0;
            } else {
                while (!m_videoQueue.empty() &&
                       (m_videoQueue.front().header.flags & NitroBridge::kFlagVideoKeyFrame) == 0) {
                    m_videoQueueBytes -= m_videoQueue.front().payload.size();
                    m_videoQueue.pop_front();
                }
                if (m_videoQueue.size() >= kMaxVideoQueuePackets ||
                    m_videoQueueBytes + pkt.payload.size() > kMaxVideoQueueBytes) {
                    m_videoQueue.clear();
                    m_videoQueueBytes = 0;
                }
            }
        }

        m_videoQueueBytes += pkt.payload.size();
        m_videoQueue.push_back(std::move(pkt));
        m_queueCv.notify_one();
    }

    void OnAudioPcm(const SFgAudioFrame* frame)
    {
        if (!frame || !frame->data || frame->dataLen == 0 || frame->dataLen > NitroBridge::kMaxPayloadBytes) {
            return;
        }
        const uint16_t flags = NitroBridge::PackAudioFlags(frame->channels, frame->bitsPerSample);
        OutboundPacket pkt = MakePacket(
            NitroBridge::PacketType::AudioPcm, flags, frame->pts, frame->sampleRate,
            frame->data, frame->dataLen);

        std::lock_guard<std::mutex> lock(m_queueMutex);
        if (!HasClientLocked()) {
            return;
        }
        while (m_audioQueue.size() >= kMaxAudioQueuePackets) {
            m_audioQueue.pop_front();
        }
        m_audioQueue.push_back(std::move(pkt));
        m_queueCv.notify_one();
    }

private:
    bool HasClientLocked() const
    {
        return m_clientSock != INVALID_SOCKET;
    }

    void CloseClientSocket()
    {
        std::lock_guard<std::mutex> sockLock(m_clientMutex);
        if (m_clientSock != INVALID_SOCKET) {
            ::shutdown(m_clientSock, SD_BOTH);
            ::closesocket(m_clientSock);
            m_clientSock = INVALID_SOCKET;
        }
    }

    std::string BuildHelloJson() const
    {
        std::string json = "{\"protocol\":\"nitro-airplay-bridge\",\"version\":1";
        json += ",\"receiverName\":\"" + JsonEscape(m_options.receiverName) + "\"";
        json += ",\"airplayPort\":" + std::to_string(m_options.airplayPort);
        json += ",\"raopPort\":" + std::to_string(m_options.raopPort);
        json += ",\"displayWidth\":" + std::to_string(m_options.displayWidth);
        json += ",\"displayHeight\":" + std::to_string(m_options.displayHeight);
        json += "}";
        return json;
    }

    void AcceptLoop()
    {
        while (m_running.load() && !g_stopRequested.load()) {
            fd_set readSet;
            FD_ZERO(&readSet);
            FD_SET(m_listenSock, &readSet);
            timeval tv{0, 200000};
            const int ready = ::select(0, &readSet, nullptr, nullptr, &tv);
            if (ready <= 0) {
                continue;
            }

            sockaddr_in clientAddr{};
            int addrLen = sizeof(clientAddr);
            SOCKET accepted = ::accept(m_listenSock, reinterpret_cast<sockaddr*>(&clientAddr), &addrLen);
            if (accepted == INVALID_SOCKET) {
                continue;
            }

            BOOL nodelay = TRUE;
            ::setsockopt(accepted, IPPROTO_TCP, TCP_NODELAY,
                         reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

            {
                std::lock_guard<std::mutex> sockLock(m_clientMutex);
                if (m_clientSock != INVALID_SOCKET) {
                    ::shutdown(m_clientSock, SD_BOTH);
                    ::closesocket(m_clientSock);
                    m_clientSock = INVALID_SOCKET;
                }
                m_clientSock = accepted;
            }

            {
                std::lock_guard<std::mutex> lock(m_queueMutex);
                m_videoQueue.clear();
                m_videoQueueBytes = 0;
                m_audioQueue.clear();
                m_controlQueue.clear();

                const std::string hello = BuildHelloJson();
                m_controlQueue.push_back(MakePacket(
                    NitroBridge::PacketType::Hello, 0, 0, 0,
                    hello.data(), static_cast<uint32_t>(hello.size())));

                if (m_connected) {
                    const std::string connPayload = m_remoteName + "\n" + m_remoteDeviceId;
                    m_controlQueue.push_back(MakePacket(
                        NitroBridge::PacketType::SessionConnected, 0, 0, 0,
                        connPayload.data(), static_cast<uint32_t>(connPayload.size())));
                    if (m_hasGeometry) {
                        m_controlQueue.push_back(MakePacket(
                            NitroBridge::PacketType::VideoGeometry, 0, 0, 0,
                            &m_geometry, sizeof(m_geometry)));
                    }
                    if (m_hasLastKeyFrame) {
                        m_videoQueueBytes += m_lastKeyFrame.payload.size();
                        m_videoQueue.push_back(m_lastKeyFrame);
                    }
                    if (m_senderPaused) {
                        m_controlQueue.push_back(MakePacket(
                            NitroBridge::PacketType::SenderPaused,
                            NitroBridge::kFlagSenderPaused, 0, 0, nullptr, 0));
                    }
                }
            }
            m_queueCv.notify_one();

            if (m_options.verbose) {
                std::fprintf(stderr, "[NitroAirPlayBridge] Client connected on 127.0.0.1:%u\n",
                             m_options.bridgePort);
            }
        }
    }

    void SendLoop()
    {
        auto lastHeartbeat = std::chrono::steady_clock::now();
        while (m_running.load() && !g_stopRequested.load()) {
            OutboundPacket pkt;
            bool hasPacket = false;
            SOCKET sock = INVALID_SOCKET;

            {
                std::unique_lock<std::mutex> lock(m_queueMutex);
                m_queueCv.wait_for(lock, std::chrono::milliseconds(250), [&]() {
                    return !m_running.load() || g_stopRequested.load() ||
                           (m_clientSock != INVALID_SOCKET &&
                            (!m_controlQueue.empty() || !m_audioQueue.empty() || !m_videoQueue.empty()));
                });

                if (!m_running.load() || g_stopRequested.load()) {
                    break;
                }

                {
                    std::lock_guard<std::mutex> sockLock(m_clientMutex);
                    sock = m_clientSock;
                }

                if (sock != INVALID_SOCKET) {
                    if (!m_controlQueue.empty()) {
                        pkt = std::move(m_controlQueue.front());
                        m_controlQueue.pop_front();
                        hasPacket = true;
                    } else if (!m_audioQueue.empty()) {
                        pkt = std::move(m_audioQueue.front());
                        m_audioQueue.pop_front();
                        hasPacket = true;
                    } else if (!m_videoQueue.empty()) {
                        pkt = std::move(m_videoQueue.front());
                        m_videoQueueBytes -= pkt.payload.size();
                        m_videoQueue.pop_front();
                        hasPacket = true;
                    } else {
                        const auto now = std::chrono::steady_clock::now();
                        if (now - lastHeartbeat >= std::chrono::seconds(1)) {
                            pkt = MakePacket(NitroBridge::PacketType::Heartbeat, 0, 0, 0, nullptr, 0);
                            hasPacket = true;
                            lastHeartbeat = now;
                        }
                    }
                }
            }

            if (hasPacket && sock != INVALID_SOCKET) {
                if (!SendPacket(sock, pkt)) {
                    if (m_options.verbose) {
                        std::fprintf(stderr, "[NitroAirPlayBridge] Client disconnected\n");
                    }
                    std::lock_guard<std::mutex> sockLock(m_clientMutex);
                    if (m_clientSock == sock) {
                        ::shutdown(m_clientSock, SD_BOTH);
                        ::closesocket(m_clientSock);
                        m_clientSock = INVALID_SOCKET;
                    }
                }
            }
        }
    }

    BridgeOptions m_options;
    std::atomic<bool> m_running{false};
    SOCKET m_listenSock = INVALID_SOCKET;
    std::mutex m_clientMutex;
    SOCKET m_clientSock = INVALID_SOCKET;

    std::mutex m_queueMutex;
    std::condition_variable m_queueCv;
    std::deque<OutboundPacket> m_controlQueue;
    std::deque<OutboundPacket> m_audioQueue;
    std::deque<OutboundPacket> m_videoQueue;
    size_t m_videoQueueBytes = 0;

    bool m_connected = false;
    std::string m_remoteName;
    std::string m_remoteDeviceId;
    bool m_hasGeometry = false;
    NitroBridge::VideoGeometryPayload m_geometry{};
    bool m_senderPaused = false;
    bool m_hasLastKeyFrame = false;
    OutboundPacket m_lastKeyFrame;

    std::thread m_acceptThread;
    std::thread m_sendThread;
};

class BridgeAirPlayCallback final : public IAirServerCallback {
public:
    BridgeAirPlayCallback(TcpBridgeServer& server, bool verbose)
        : m_server(server), m_verbose(verbose)
    {
    }

    void connected(const char* remoteName, const char* remoteDeviceId) override
    {
        const std::string name = remoteName ? remoteName : "";
        const std::string id = remoteDeviceId ? remoteDeviceId : "";
        std::fprintf(stderr, "[NitroAirPlayBridge] Connected: %s (%s)\n", name.c_str(), id.c_str());
        m_server.OnConnected(name, id);
    }

    void disconnected(const char* remoteName, const char* remoteDeviceId) override
    {
        const std::string name = remoteName ? remoteName : "";
        const std::string id = remoteDeviceId ? remoteDeviceId : "";
        std::fprintf(stderr, "[NitroAirPlayBridge] Disconnected: %s (%s)\n", name.c_str(), id.c_str());
        m_server.OnDisconnected(name, id);
    }

    void outputAudio(SFgAudioFrame* data, const char*, const char*) override
    {
        m_server.OnAudioPcm(data);
    }

    void outputH264AccessUnit(SFgH264AccessUnit* data, const char*, const char*) override
    {
        m_server.OnVideoH264(data);
    }

    void outputVideo(SFgVideoFrame*, const char*, const char*) override
    {
        // Headless mode uses outputH264AccessUnit directly.
    }

    void videoGeometryChanged(float sourceWidth, float sourceHeight,
                              float outputWidth, float outputHeight,
                              const char*, const char*) override
    {
        if (m_verbose) {
            std::fprintf(stderr, "[NitroAirPlayBridge] Geometry: src=%.0fx%.0f out=%.0fx%.0f\n",
                         sourceWidth, sourceHeight, outputWidth, outputHeight);
        }
        m_server.OnGeometryChanged(sourceWidth, sourceHeight, outputWidth, outputHeight);
    }

    void videoSenderPausedChanged(bool paused, const char*, const char*) override
    {
        if (m_verbose) {
            std::fprintf(stderr, "[NitroAirPlayBridge] Sender paused: %s\n", paused ? "true" : "false");
        }
        m_server.OnSenderPaused(paused);
    }

    void setVolume(float volume, const char*, const char*) override
    {
        m_server.OnVolumeChanged(volume);
    }

    bool approvePairingRequest(const char*, const char*, const char*, const char*,
                               const char*, const char*, const char*, const char*) override
    {
        return true;
    }

    bool requestPinApproval(const char*, const char*) override
    {
        return true;
    }

    void log(int level, const char* msg) override
    {
        if (m_verbose && msg) {
            std::fprintf(stderr, "[AirPlayLib:%d] %s\n", level, msg);
        }
    }

    void audioFlushed(const char*, const char*) override
    {
        m_server.OnAudioFlushed();
    }

    void receiverEvent(int event) override
    {
        if (m_verbose) {
            std::fprintf(stderr, "[NitroAirPlayBridge] Receiver event: %d\n", event);
        }
    }

private:
    TcpBridgeServer& m_server;
    bool m_verbose = false;
};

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

const char* StartErrorString(int err)
{
    switch (err) {
    case FG_SERVER_OK: return "OK";
    case FG_SERVER_ERROR_BONJOUR: return "Bonjour/mDNS service unavailable (use --external-dnssd or start Bonjour Service)";
    case FG_SERVER_ERROR_PORT_IN_USE: return "AirPlay or RAOP TCP port already in use";
    case FG_SERVER_ERROR_INVALID_NAME: return "Invalid receiver name (must be 1..50 UTF-8 bytes)";
    default: return "Unknown error";
    }
}

bool IsBonjourServiceRunning()
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        return false;
    }
    SC_HANDLE svc = OpenServiceW(scm, L"Bonjour Service", SERVICE_QUERY_STATUS);
    if (!svc) {
        CloseServiceHandle(scm);
        return false;
    }
    SERVICE_STATUS status{};
    const BOOL ok = QueryServiceStatus(svc, &status);
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return ok && status.dwCurrentState == SERVICE_RUNNING;
}

bool ParseUintRange(const char* text, uint32_t minVal, uint32_t maxVal, uint32_t& outVal)
{
    if (!text || !*text) {
        return false;
    }
    char* end = nullptr;
    const unsigned long val = std::strtoul(text, &end, 10);
    if (!end || *end != '\0') {
        return false;
    }
    outVal = (std::max)(minVal, (std::min)(maxVal, static_cast<uint32_t>(val)));
    return true;
}

void PrintUsage()
{
    std::fprintf(stderr,
        "Usage: NitroAirPlayBridge.exe [options]\n"
        "  --name <name>           AirPlay receiver name (default: \"Nitro AirPlay\")\n"
        "  --bridge-port <port>    Local TCP bridge port (default: 19420)\n"
        "  --airplay-port <port>   AirPlay TCP port (default: 7001)\n"
        "  --raop-port <port>      RAOP TCP port (default: 5001)\n"
        "  --width <pixels>        Advertised display width (640..3840, default: 2560)\n"
        "  --height <pixels>       Advertised display height (480..2160, default: 1440)\n"
        "  --win-dnssd             Force built-in Windows DNS-SD advertisement\n"
        "  --bonjour               Force Apple Bonjour Service advertisement\n"
        "  --external-dnssd        Skip mDNS registration (MIRRORSIM_EXTERNAL_DNSSD=1)\n"
        "  --hw-addr <12-hex>      Set 12-hex hardware address (MIRRORSIM_HARDWARE_ADDRESS)\n"
        "  --verbose               Enable verbose diagnostics\n");
}

} // namespace

int main(int argc, char** argv)
{
    BridgeOptions opts;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            PrintUsage();
            return 0;
        } else if (arg == "--name" && i + 1 < argc) {
            opts.receiverName = argv[++i];
        } else if (arg == "--bridge-port" && i + 1 < argc) {
            if (!ParsePort(argv[++i], opts.bridgePort)) {
                std::fprintf(stderr, "Invalid --bridge-port\n");
                return 2;
            }
        } else if (arg == "--airplay-port" && i + 1 < argc) {
            if (!ParsePort(argv[++i], opts.airplayPort)) {
                std::fprintf(stderr, "Invalid --airplay-port\n");
                return 2;
            }
        } else if (arg == "--raop-port" && i + 1 < argc) {
            if (!ParsePort(argv[++i], opts.raopPort)) {
                std::fprintf(stderr, "Invalid --raop-port\n");
                return 2;
            }
        } else if (arg == "--width" && i + 1 < argc) {
            if (!ParseUintRange(argv[++i], 640, 3840, opts.displayWidth)) {
                std::fprintf(stderr, "Invalid --width\n");
                return 2;
            }
        } else if (arg == "--height" && i + 1 < argc) {
            if (!ParseUintRange(argv[++i], 480, 2160, opts.displayHeight)) {
                std::fprintf(stderr, "Invalid --height\n");
                return 2;
            }
        } else if (arg == "--external-dnssd") {
            opts.dnssdMode = DnssdMode::External;
        } else if (arg == "--win-dnssd") {
            opts.dnssdMode = DnssdMode::WinDnssd;
        } else if (arg == "--bonjour") {
            opts.dnssdMode = DnssdMode::Bonjour;
        } else if (arg == "--hw-addr" && i + 1 < argc) {
            opts.hwAddr = argv[++i];
        } else if (arg == "--verbose") {
            opts.verbose = true;
        } else {
            std::fprintf(stderr, "Unknown argument: %s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }

    DnssdMode effectiveMode = opts.dnssdMode;
    if (effectiveMode == DnssdMode::Auto) {
        effectiveMode = IsBonjourServiceRunning() ? DnssdMode::Bonjour : DnssdMode::WinDnssd;
    }

    if (effectiveMode != DnssdMode::Bonjour) {
        SetEnvironmentVariableA("MIRRORSIM_EXTERNAL_DNSSD", "1");
    }
    if (effectiveMode == DnssdMode::WinDnssd && opts.hwAddr.empty()) {
        opts.hwAddr = WinDnssdAdvertiser::DefaultHardwareAddressHex();
    }
    if (!opts.hwAddr.empty()) {
        SetEnvironmentVariableA("MIRRORSIM_HARDWARE_ADDRESS", opts.hwAddr.c_str());
    }

    SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);

    WSADATA wsaData{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        std::fprintf(stderr, "[NitroAirPlayBridge] WSAStartup failed\n");
        return 1;
    }

    TcpBridgeServer bridge(opts);
    if (!bridge.Start()) {
        ::WSACleanup();
        return 1;
    }

    BridgeAirPlayCallback callback(bridge, opts.verbose);
    void* serverHandle = fgServerStartHeadlessWithDisplay(
        opts.receiverName.c_str(), opts.raopPort, opts.airplayPort, &callback,
        opts.displayWidth, opts.displayHeight);
    if (!serverHandle) {
        const int err = fgServerLastStartError();
        std::fprintf(stderr, "[NitroAirPlayBridge] fgServerStartHeadless failed (%d): %s\n",
                     err, StartErrorString(err));
        bridge.Stop();
        ::WSACleanup();
        return 1;
    }

    WinDnssdAdvertiser winDnssd;
    const char* modeLabel = "bonjour";
    if (effectiveMode == DnssdMode::WinDnssd) {
        modeLabel = "win-dnssd";
        if (!winDnssd.Start(opts.receiverName, opts.airplayPort, opts.raopPort,
                            opts.hwAddr, opts.verbose)) {
            std::fprintf(stderr, "[NitroAirPlayBridge] Failed to register Windows DNS-SD services\n");
            fgServerStop(serverHandle);
            bridge.Stop();
            ::WSACleanup();
            return 1;
        }
    } else if (effectiveMode == DnssdMode::External) {
        modeLabel = "external-dnssd";
    }

    std::fprintf(stderr,
        "[NitroAirPlayBridge] Listening: bridge=127.0.0.1:%u airplay=%u raop=%u name=\"%s\" (%s)\n",
        opts.bridgePort, opts.airplayPort, opts.raopPort, opts.receiverName.c_str(), modeLabel);
    std::fflush(stderr);

    while (!g_stopRequested.load()) {
        const int health = fgServerGetHealth(serverHandle);
        if (health != FG_SERVER_OK) {
            std::fprintf(stderr, "[NitroAirPlayBridge] Server health error (%d): %s\n",
                         health, StartErrorString(health));
            if (effectiveMode == DnssdMode::Bonjour && health == FG_SERVER_ERROR_BONJOUR) {
                break;
            }
        }
        Sleep(250);
    }

    std::fprintf(stderr, "[NitroAirPlayBridge] Shutting down...\n");
    fgServerStop(serverHandle);
    winDnssd.Stop();
    bridge.Stop();
    ::WSACleanup();
    return 0;
}
