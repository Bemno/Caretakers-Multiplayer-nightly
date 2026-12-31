// The left mouse button, the keys typed into the report box and the clipboard, straight from
// Windows. Port of coopnet/keys.py and clip.py, which say why the game's own input is not enough.
#pragma once

#include <array>

#include "net_util.hpp"

namespace coopsync::net
{
    // Bit 0 = pressed since the last call: catches clicks shorter than one poll.
    inline bool left_mouse_down() { return (GetAsyncKeyState(VK_LBUTTON) & 0x8001) != 0; }

    // Keys are read only while the report box is open and the game is in front.
    class Typing
    {
        bool m_away = false;
        std::set<int> m_down;

        static bool held(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

      public:
        bool on = false;
        void set(bool yes) { on = yes; m_away = false; m_down.clear(); }
        std::vector<unsigned> poll()
        {
            static constexpr std::array SKIP{0x10, 0x11, 0x12, 0x14, 0x0D, 0x09, 0x5B, 0x5C, 0x5D, 0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5};
            if (!on) return {};
            wchar_t name[64]{};
            const HWND front = GetForegroundWindow();
            GetClassNameW(front, name, 64);
            if (std::wstring_view{name} != L"UnrealWindow") { m_away = true; return {}; }
            std::set<int> pressed;
            std::vector<int> fresh;
            for (int vk = 0x08; vk < 0xFF; ++vk)
            {
                if (std::find(SKIP.begin(), SKIP.end(), vk) != SKIP.end() || !held(vk)) continue;
                pressed.insert(vk);
                if (!m_down.contains(vk)) fresh.push_back(vk);
            }
            m_down = pressed;
            // Keys already held when the player comes back were pressed in the other window.
            if (std::exchange(m_away, false)) return {};
            BYTE state[256]{};
            for (const int vk : {0x10, 0x11, 0x12, 0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5}) if (held(vk)) state[vk] = 0x80;
            if (GetKeyState(VK_CAPITAL) & 1) state[VK_CAPITAL] = 1;
            const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(front, nullptr));
            std::vector<unsigned> out;
            for (const int vk : fresh)
            {
                if (vk == VK_BACK || vk == VK_ESCAPE) { out.push_back(static_cast<unsigned>(vk)); continue; }
                if (state[VK_CONTROL] && !state[VK_MENU]) continue;
                wchar_t text[8]{};
                // Flag 4: leaves the keyboard's dead-key state alone for the game.
                const int n = ToUnicodeEx(static_cast<UINT>(vk), MapVirtualKeyExW(static_cast<UINT>(vk), 0, layout), state, text, 8, 4, layout);
                for (int i = 0; i < n; ++i) if (text[i] >= 0x20) out.push_back(text[i]);
            }
            return out;
        }
    };

    struct Clipboard
    {
        bool open = false;
        Clipboard() { for (int i = 0; i < 20 && !open; ++i) { open = OpenClipboard(nullptr) != 0; if (!open) Sleep(10); } }
        ~Clipboard() { if (open) CloseClipboard(); }
        Clipboard(const Clipboard&) = delete;
        Clipboard& operator=(const Clipboard&) = delete;
    };
    inline std::string clip_read()
    {
        const Clipboard c;
        const HANDLE h = c.open ? GetClipboardData(CF_UNICODETEXT) : nullptr;
        const auto* text = h ? static_cast<const wchar_t*>(GlobalLock(h)) : nullptr;
        if (!text) return "";
        const auto out = utf8(text);
        GlobalUnlock(h);
        return out;
    }
    inline void clip_write(const std::string& text)
    {
        const Clipboard c;
        if (!c.open) return;
        const auto w = wide(text);
        const HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
        void* p = h ? GlobalLock(h) : nullptr;
        if (p)
        {
            std::memcpy(p, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(h);
            EmptyClipboard();
        }
        if (h && (!p || !SetClipboardData(CF_UNICODETEXT, h))) GlobalFree(h);
    }
} // namespace coopsync::net
