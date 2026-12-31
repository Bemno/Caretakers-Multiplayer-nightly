// HTTPS through Windows itself (WinHTTP): it fetches root certificates that are missing on a
// computer, which Python did not (coopnet/tls.py). Blocking: call it on a thread of its own.
#pragma once

#include <winhttp.h>

#include "net_util.hpp"

namespace coopsync::net
{
    struct HttpRefused : std::runtime_error { int status; explicit HttpRefused(int s) : std::runtime_error("HTTP Error " + std::to_string(s)), status(s) {} };
    struct HttpAnswer { int status = 0; std::string body; };

    // block(data, got, total) takes the answer in pieces when given.
    inline HttpAnswer http(const wchar_t* method, const std::string& url, const std::string& agent, const std::string& headers = {}, std::string_view body = {},
                           const std::function<void(std::string_view, uint64_t, uint64_t)>& block = {})
    {
        struct H { HINTERNET h{}; ~H() { if (h) WinHttpCloseHandle(h); } };
        const auto need = [](bool ok) { if (!ok) { const auto e = GetLastError(); throw std::runtime_error("HTTP error " + std::to_string(e)); } };
        const auto w = wide(url);
        URL_COMPONENTS u{};
        u.dwStructSize = sizeof(u);
        u.dwHostNameLength = u.dwUrlPathLength = u.dwExtraInfoLength = static_cast<DWORD>(-1);
        need(WinHttpCrackUrl(w.c_str(), 0, 0, &u));
        const std::wstring host{u.lpszHostName, u.dwHostNameLength}, path{u.lpszUrlPath, u.dwUrlPathLength + u.dwExtraInfoLength};
        H session, link, request;
        session.h = WinHttpOpen(wide(agent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
        need(session.h);
        WinHttpSetTimeouts(session.h, 30000, 30000, 30000, 30000);
        link.h = WinHttpConnect(session.h, host.c_str(), u.nPort, 0);
        need(link.h);
        request.h = WinHttpOpenRequest(link.h, method, path.c_str(), nullptr, nullptr, nullptr, u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
        need(request.h);
        const auto head = wide(headers);
        need(WinHttpSendRequest(request.h, head.empty() ? nullptr : head.c_str(), static_cast<DWORD>(head.size()), const_cast<char*>(body.data()),
                                static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0));
        need(WinHttpReceiveResponse(request.h, nullptr));
        DWORD status = 0, size = sizeof(status);
        need(WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr));
        if (status >= 400) throw HttpRefused(static_cast<int>(status));
        DWORD total = 0;
        size = sizeof(total);
        WinHttpQueryHeaders(request.h, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &total, &size, nullptr);
        HttpAnswer out{static_cast<int>(status), {}};
        std::string piece(1 << 16, '\0');
        uint64_t all = 0;
        for (DWORD n = 0;;)
        {
            need(WinHttpReadData(request.h, piece.data(), static_cast<DWORD>(piece.size()), &n));
            if (!n) break;
            all += n;
            if (block) block({piece.data(), n}, all, total);
            else out.body.append(piece.data(), n);
        }
        // A line cut off can end like a whole answer.
        if (total && all != total) throw std::runtime_error("the answer was cut off");
        return out;
    }

    // Lines for Lua from the worker threads.
    class Mailbox
    {
        std::mutex m_lock;
        Lines m_lines;

      public:
        void put(std::string line) { const std::lock_guard lock{m_lock}; m_lines.push_back(std::move(line)); }
        Lines take() { const std::lock_guard lock{m_lock}; return std::exchange(m_lines, {}); }
    };

    inline const char* wine_version()
    {
        const auto f = reinterpret_cast<const char* (*)()>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version"));
        return f ? f() : nullptr;
    }
} // namespace coopsync::net
