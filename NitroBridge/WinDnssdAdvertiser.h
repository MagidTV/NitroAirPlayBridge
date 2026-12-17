#pragma once

// MIT License
// Copyright (c) 2026 NitroStream Contributors
//
// Built-in Windows mDNS / DNS-SD advertiser using Win32 DnsServiceRegister
// (<windns.h> / dnsapi.lib), eliminating the Apple Bonjour requirement on
// Windows 10/11.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windns.h>

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

class WinDnssdAdvertiser {
public:
    WinDnssdAdvertiser() = default;
    ~WinDnssdAdvertiser() { Stop(); }

    WinDnssdAdvertiser(const WinDnssdAdvertiser&) = delete;
    WinDnssdAdvertiser& operator=(const WinDnssdAdvertiser&) = delete;

    static std::string DefaultHardwareAddressHex()
    {
        wchar_t host[256]{};
        DWORD len = static_cast<DWORD>(sizeof(host) / sizeof(host[0]));
        if (!GetComputerNameExW(ComputerNameDnsHostname, host, &len) || len == 0) {
            std::wcscpy(host, L"NitroAirPlay");
        }
        // FNV-1a 64-bit hash of the hostname, with locally-administered unicast bit set (0x02).
        uint64_t hash = 14695981039346656037ULL;
        for (DWORD i = 0; i < len && host[i] != L'\0'; ++i) {
            hash ^= static_cast<uint64_t>(host[i]);
            hash *= 1099511628211ULL;
        }
        uint8_t mac[6]{
            0x02,
            static_cast<uint8_t>((hash >> 32) & 0xFF),
            static_cast<uint8_t>((hash >> 24) & 0xFF),
            static_cast<uint8_t>((hash >> 16) & 0xFF),
            static_cast<uint8_t>((hash >> 8) & 0xFF),
            static_cast<uint8_t>(hash & 0xFF),
        };
        char buf[16]{};
        std::snprintf(buf, sizeof(buf), "%02X%02X%02X%02X%02X%02X",
                      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return std::string(buf);
    }

    bool Start(const std::string& receiverName, uint16_t airplayPort,
               uint16_t raopPort, const std::string& hwAddr12Hex, bool verbose)
    {
        Stop();

        const std::string hwUpper = NormalizeHex12(hwAddr12Hex);
        if (hwUpper.size() != 12) {
            std::fprintf(stderr, "[WinDnssd] Invalid 12-hex hardware address\n");
            return false;
        }

        const std::wstring hostLocal = GetLocalHostFqdn();
        const std::wstring nameW = Utf8ToWide(receiverName);
        if (nameW.empty() || hostLocal.empty()) {
            return false;
        }

        // Format deviceid as AA:BB:CC:DD:EE:FF
        std::string deviceId;
        deviceId.reserve(17);
        for (size_t i = 0; i < 12; i += 2) {
            if (i > 0) deviceId.push_back(':');
            deviceId.push_back(hwUpper[i]);
            deviceId.push_back(hwUpper[i + 1]);
        }
        const std::wstring deviceIdW = Utf8ToWide(deviceId);
        const std::wstring hwUpperW = Utf8ToWide(hwUpper);

        // 1. Register _airplay._tcp.local
        const std::wstring airplayInstance = nameW + L"._airplay._tcp.local";
        const std::vector<std::pair<const wchar_t*, std::wstring>> airplayProps = {
            {L"srcvers", L"845.5.1"},
            {L"deviceid", deviceIdW},
            {L"features", L"0x5A7FFEE6,0x0"},
            {L"model", L"AppleTV14,1"},
            {L"flags", L"0x4"},
            {L"pw", L"false"},
            {L"vv", L"2"},
        };

        if (!RegisterOne(airplayInstance, hostLocal, airplayPort, airplayProps,
                         m_airplayInstance, m_airplayRegistered, verbose)) {
            Stop();
            return false;
        }

        // 2. Register _raop._tcp.local
        const std::wstring raopInstance = hwUpperW + L"@" + nameW + L"._raop._tcp.local";
        const std::vector<std::pair<const wchar_t*, std::wstring>> raopProps = {
            {L"txtvers", L"1"},
            {L"ch", L"2"},
            {L"cn", L"0,1,3"},
            {L"et", L"0,3,5"},
            {L"sv", L"false"},
            {L"da", L"true"},
            {L"sr", L"44100"},
            {L"ss", L"16"},
            {L"pw", L"false"},
            {L"vn", L"3"},
            {L"tp", L"TCP,UDP"},
            {L"md", L"0,1,2"},
            {L"vs", L"845.5.1"},
            {L"sm", L"false"},
            {L"ek", L"1"},
            {L"sf", L"0x4"},
            {L"ft", L"0x5A7FFEE6,0x0"},
            {L"am", L"AppleTV14,1"},
        };

        if (!RegisterOne(raopInstance, hostLocal, raopPort, raopProps,
                         m_raopInstance, m_raopRegistered, verbose)) {
            Stop();
            return false;
        }

        return true;
    }

    void Stop()
    {
        DeregisterOne(m_raopInstance, m_raopRegistered);
        DeregisterOne(m_airplayInstance, m_airplayRegistered);
    }

private:
    struct RegisterContext {
        HANDLE doneEvent = nullptr;
        DWORD status = ERROR_TIMEOUT;
        PDNS_SERVICE_INSTANCE registeredInstance = nullptr;
    };

    static void WINAPI RegisterCallback(DWORD status, PVOID queryContext,
                                        PDNS_SERVICE_INSTANCE instance)
    {
        auto* ctx = static_cast<RegisterContext*>(queryContext);
        if (!ctx) {
            if (instance) DnsServiceFreeInstance(instance);
            return;
        }
        ctx->status = status;
        ctx->registeredInstance = instance;
        if (ctx->doneEvent) {
            SetEvent(ctx->doneEvent);
        }
    }

    static std::string NormalizeHex12(const std::string& input)
    {
        std::string out;
        out.reserve(12);
        for (unsigned char ch : input) {
            if (std::isxdigit(ch)) {
                out.push_back(static_cast<char>(std::toupper(ch)));
            }
        }
        return out;
    }

    static std::wstring Utf8ToWide(const std::string& s)
    {
        if (s.empty()) return {};
        const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (len <= 0) return {};
        std::wstring out(static_cast<size_t>(len), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
        return out;
    }

    static std::wstring GetLocalHostFqdn()
    {
        wchar_t buf[256]{};
        DWORD len = static_cast<DWORD>(sizeof(buf) / sizeof(buf[0]));
        if (!GetComputerNameExW(ComputerNameDnsHostname, buf, &len) || len == 0) {
            return L"localhost.local";
        }
        return std::wstring(buf, len) + L".local";
    }

    static bool RegisterOne(const std::wstring& instanceName,
                            const std::wstring& hostName,
                            uint16_t port,
                            const std::vector<std::pair<const wchar_t*, std::wstring>>& props,
                            PDNS_SERVICE_INSTANCE& outInstance,
                            bool& outRegistered,
                            bool verbose)
    {
        std::vector<PCWSTR> keys;
        std::vector<PCWSTR> vals;
        keys.reserve(props.size());
        vals.reserve(props.size());
        for (const auto& kv : props) {
            keys.push_back(kv.first);
            vals.push_back(kv.second.c_str());
        }

        PDNS_SERVICE_INSTANCE inst = DnsServiceConstructInstance(
            instanceName.c_str(),
            hostName.c_str(),
            nullptr,
            nullptr,
            port,
            0,
            0,
            static_cast<DWORD>(props.size()),
            keys.data(),
            vals.data());

        if (!inst) {
            std::fprintf(stderr, "[WinDnssd] DnsServiceConstructInstance failed for %ls\n",
                         instanceName.c_str());
            return false;
        }

        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ev) {
            DnsServiceFreeInstance(inst);
            return false;
        }

        RegisterContext ctx{};
        ctx.doneEvent = ev;

        DNS_SERVICE_REGISTER_REQUEST req{};
        req.Version = DNS_QUERY_REQUEST_VERSION1;
        req.InterfaceIndex = 0;
        req.pServiceInstance = inst;
        req.pRegisterCompletionCallback = RegisterCallback;
        req.pQueryContext = &ctx;
        req.hCredentials = nullptr;
        req.unicastEnabled = FALSE;

        const DWORD rc = DnsServiceRegister(&req, nullptr);
        if (rc != DNS_REQUEST_PENDING && rc != ERROR_SUCCESS) {
            std::fprintf(stderr, "[WinDnssd] DnsServiceRegister failed for %ls: %lu\n",
                         instanceName.c_str(), rc);
            CloseHandle(ev);
            DnsServiceFreeInstance(inst);
            return false;
        }

        const DWORD waitRes = WaitForSingleObject(ev, 3000);
        CloseHandle(ev);
        DnsServiceFreeInstance(inst);

        if (waitRes != WAIT_OBJECT_0 || ctx.status != ERROR_SUCCESS) {
            std::fprintf(stderr, "[WinDnssd] Registration did not succeed for %ls (wait=%lu status=%lu)\n",
                         instanceName.c_str(), waitRes, ctx.status);
            if (ctx.registeredInstance) {
                DnsServiceFreeInstance(ctx.registeredInstance);
            }
            return false;
        }

        outInstance = ctx.registeredInstance;
        outRegistered = true;
        if (verbose) {
            std::fprintf(stderr, "[WinDnssd] Registered %ls on port %u\n",
                         instanceName.c_str(), port);
        }
        return true;
    }

    static void DeregisterOne(PDNS_SERVICE_INSTANCE& inst, bool& registered)
    {
        if (!registered || !inst) {
            return;
        }
        DNS_SERVICE_REGISTER_REQUEST req{};
        req.Version = DNS_QUERY_REQUEST_VERSION1;
        req.InterfaceIndex = 0;
        req.pServiceInstance = inst;
        DnsServiceDeRegister(&req, nullptr);
        DnsServiceFreeInstance(inst);
        inst = nullptr;
        registered = false;
    }

    PDNS_SERVICE_INSTANCE m_airplayInstance = nullptr;
    bool m_airplayRegistered = false;
    PDNS_SERVICE_INSTANCE m_raopInstance = nullptr;
    bool m_raopRegistered = false;
};
