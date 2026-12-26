// Live Meter
// Copyright (c) 2026 lumen-tools and contributors
// SPDX-License-Identifier: MIT
//
// Shows the level of every channel that is played to the default playback device, as a small
// overlay on top of games. The overlay is a separate, click-through window that never takes the
// focus (like LT MangoHud Windows), so a game keeps running and playing sound. It lives in the
// system tray; a keyboard shortcut shows and hides it.

#ifndef NOMINMAX
 #define NOMINMAX
#endif
#ifndef UNICODE
 #define UNICODE
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <commctrl.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "resource.h"
#include "rtss_meter.h"

namespace
{
//==============================================================================
// Settings (an .ini file next to the program, or in %APPDATA%\Live Meter if that is not writable)
struct Settings
{
    bool showOverlay = true;
    unsigned hotkeyMods = MOD_CONTROL | MOD_ALT;
    unsigned hotkeyKey = 'L';       // Ctrl+Alt+L
    int corner = 1;          // 0 top left, 1 top right, 2 bottom left, 3 bottom right
    int size = 1;            // 0 small, 1 medium, 2 large
    bool startWithWindows = false;
    bool showInRtss = false; // inside RTSS's overlay in games, whatever layout is loaded there
};

Settings settings;
std::wstring iniPath;
bool firstStart = false;

std::wstring exePath()
{
    wchar_t buffer[MAX_PATH * 4] = {};
    GetModuleFileNameW (nullptr, buffer, (DWORD) std::size (buffer));
    return buffer;
}

std::wstring findIniPath()
{
    auto exe = exePath();
    auto folder = exe.substr (0, exe.find_last_of (L"\\/") + 1);
    auto path = folder + L"Live Meter.ini";
    // Portable: next to the program, if that folder is writable.
    HANDLE h = CreateFileW (path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE)
    {
        const bool existed = GetLastError() == ERROR_ALREADY_EXISTS;
        CloseHandle (h);
        if (! existed)
            DeleteFileW (path.c_str()); // only checked; written when something is saved
        return path;
    }
    PWSTR appData = nullptr;
    std::wstring result;
    if (SUCCEEDED (SHGetKnownFolderPath (FOLDERID_RoamingAppData, 0, nullptr, &appData)))
    {
        std::wstring dir = std::wstring (appData) + L"\\Live Meter";
        CreateDirectoryW (dir.c_str(), nullptr);
        result = dir + L"\\Live Meter.ini";
    }
    CoTaskMemFree (appData);
    return result;
}

int readInt (const wchar_t* key, int fallback)
{
    return (int) GetPrivateProfileIntW (L"LiveMeter", key, fallback, iniPath.c_str());
}

void writeInt (const wchar_t* key, int value)
{
    WritePrivateProfileStringW (L"LiveMeter", key, std::to_wstring (value).c_str(), iniPath.c_str());
}

void loadSettings()
{
    iniPath = findIniPath();
    firstStart = GetFileAttributesW (iniPath.c_str()) == INVALID_FILE_ATTRIBUTES;
    settings.showOverlay      = readInt (L"ShowOverlay", 1) != 0;
    settings.hotkeyMods       = (unsigned) readInt (L"HotkeyModifiers", MOD_CONTROL | MOD_ALT);
    settings.hotkeyKey        = (unsigned) readInt (L"HotkeyKey", 'L');
    // Earlier defaults (Ctrl+Alt+M, Ctrl+Alt+Ö) move to the new default Ctrl+Alt+L.
    if (settings.hotkeyMods == (MOD_CONTROL | MOD_ALT) && (settings.hotkeyKey == 'M' || settings.hotkeyKey == VK_OEM_3))
        settings.hotkeyKey = 'L';
    settings.corner           = std::clamp (readInt (L"Position", 1), 0, 3);
    settings.size             = std::clamp (readInt (L"Size", 1), 0, 2);
    settings.startWithWindows = readInt (L"StartWithWindows", 0) != 0;
    settings.showInRtss       = readInt (L"ShowInRtss", 0) != 0;
}

void saveSettings()
{
    writeInt (L"ShowOverlay", settings.showOverlay ? 1 : 0);
    writeInt (L"HotkeyModifiers", (int) settings.hotkeyMods);
    writeInt (L"HotkeyKey", (int) settings.hotkeyKey);
    writeInt (L"Position", settings.corner);
    writeInt (L"Size", settings.size);
    writeInt (L"StartWithWindows", settings.startWithWindows ? 1 : 0);
    writeInt (L"ShowInRtss", settings.showInRtss ? 1 : 0);
}

// Start with Windows: an entry in the user's autostart list (no administrator rights needed).
void applyStartWithWindows()
{
    HKEY key = nullptr;
    if (RegCreateKeyExW (HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, nullptr, 0,
                         KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    if (settings.startWithWindows)
    {
       #ifdef LM_UIACCESS
        // Windows starts autostart entries directly, which a uiAccess program refuses: start Live Meter.exe instead.
        auto exe = exePath();
        const std::wstring command = L"\"" + exe.substr (0, exe.find_last_of (L"\\/") + 1) + L"Live Meter.exe\"";
       #else
        const std::wstring command = L"\"" + exePath() + L"\"";
       #endif
        RegSetValueExW (key, L"Live Meter", 0, REG_SZ, reinterpret_cast<const BYTE*> (command.c_str()),
                        (DWORD) ((command.size() + 1) * sizeof (wchar_t)));
    }
    else
    {
        RegDeleteValueW (key, L"Live Meter");
    }
    RegCloseKey (key);
}

//==============================================================================
// Audio: WASAPI loopback recording of the default playback device. Runs on its own thread and
// follows the default device when it changes.
constexpr int maxChannels = 32;
std::atomic<float> peaks[maxChannels];         // highest level since the overlay last looked
std::atomic<int> channelCount { 0 };
std::atomic<unsigned> channelMask { 0 };
std::atomic<bool> audioStop { false };
CRITICAL_SECTION deviceNameLock;
std::wstring deviceName;                        // guarded by deviceNameLock

void setDeviceName (const std::wstring& name)
{
    EnterCriticalSection (&deviceNameLock);
    deviceName = name;
    LeaveCriticalSection (&deviceNameLock);
}

std::wstring getDeviceName()
{
    EnterCriticalSection (&deviceNameLock);
    auto name = deviceName;
    LeaveCriticalSection (&deviceNameLock);
    return name;
}

void notePeak (int channel, float value)
{
    float old = peaks[channel].load (std::memory_order_relaxed);
    while (value > old && ! peaks[channel].compare_exchange_weak (old, value, std::memory_order_relaxed)) {}
}

template <typename T> void release (T*& p) { if (p != nullptr) { p->Release(); p = nullptr; } }

std::wstring endpointId (IMMDevice* device)
{
    LPWSTR id = nullptr;
    std::wstring result;
    if (device != nullptr && SUCCEEDED (device->GetId (&id)))
        result = id;
    CoTaskMemFree (id);
    return result;
}

// PKEY_Device_FriendlyName, defined here (the MinGW libraries do not export it).
const PROPERTYKEY friendlyNameKey = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };

std::wstring friendlyName (IMMDevice* device)
{
    IPropertyStore* props = nullptr;
    std::wstring result;
    if (device != nullptr && SUCCEEDED (device->OpenPropertyStore (STGM_READ, &props)))
    {
        PROPVARIANT value;
        PropVariantInit (&value);
        if (SUCCEEDED (props->GetValue (friendlyNameKey, &value)) && value.vt == VT_LPWSTR)
            result = value.pwszVal;
        PropVariantClear (&value);
        props->Release();
    }
    return result;
}

DWORD WINAPI audioThread (LPVOID)
{
    CoInitializeEx (nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* enumerator = nullptr;
    CoCreateInstance (__uuidof (MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof (IMMDeviceEnumerator),
                      reinterpret_cast<void**> (&enumerator));

    while (! audioStop && enumerator != nullptr)
    {
        IMMDevice* device = nullptr;
        IAudioClient* client = nullptr;
        IAudioCaptureClient* capture = nullptr;
        WAVEFORMATEX* mix = nullptr;
        bool ok = SUCCEEDED (enumerator->GetDefaultAudioEndpoint (eRender, eConsole, &device))
               && SUCCEEDED (device->Activate (__uuidof (IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**> (&client)))
               && SUCCEEDED (client->GetMixFormat (&mix))
               && SUCCEEDED (client->Initialize (AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000, 0, mix, nullptr))
               && SUCCEEDED (client->GetService (__uuidof (IAudioCaptureClient), reinterpret_cast<void**> (&capture)))
               && SUCCEEDED (client->Start());

        const std::wstring id = endpointId (device);
        if (ok)
        {
            // Sample format of the mix (normally 32-bit float).
            int channels = mix->nChannels;
            const int bytes = mix->wBitsPerSample / 8;
            const int blockAlign = mix->nBlockAlign;
            bool isFloat = mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
            unsigned mask = 0;
            if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->cbSize >= 22)
            {
                auto* ext = reinterpret_cast<WAVEFORMATEXTENSIBLE*> (mix);
                mask = (unsigned) ext->dwChannelMask;
                isFloat = ext->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT;
            }
            channels = std::min (channels, maxChannels);
            channelCount = channels;
            channelMask = mask;
            setDeviceName (friendlyName (device));

            DWORD lastCheck = GetTickCount();
            while (! audioStop)
            {
                Sleep (10);
                // Follow the default device: start over when it changes.
                if (GetTickCount() - lastCheck > 1000)
                {
                    lastCheck = GetTickCount();
                    IMMDevice* current = nullptr;
                    const bool changed = FAILED (enumerator->GetDefaultAudioEndpoint (eRender, eConsole, &current))
                                         || endpointId (current) != id;
                    release (current);
                    if (changed)
                        break;
                }
                UINT32 packet = 0;
                HRESULT hr = capture->GetNextPacketSize (&packet);
                while (SUCCEEDED (hr) && packet > 0)
                {
                    BYTE* data = nullptr;
                    UINT32 frames = 0;
                    DWORD flags = 0;
                    hr = capture->GetBuffer (&data, &frames, &flags, nullptr, nullptr);
                    if (FAILED (hr))
                        break;
                    if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) == 0 && data != nullptr)
                        for (int ch = 0; ch < channels; ++ch)
                        {
                            float peak = 0.0f;
                            for (UINT32 i = 0; i < frames; ++i)
                            {
                                const BYTE* p = data + (size_t) i * (size_t) blockAlign + (size_t) ch * (size_t) bytes;
                                float v = 0.0f;
                                if (isFloat && bytes == 4)      { std::memcpy (&v, p, 4); }
                                else if (bytes == 2)            { int16_t s; std::memcpy (&s, p, 2); v = s / 32768.0f; }
                                else if (bytes == 3)            { v = (int32_t) ((uint32_t) p[0] << 8 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 24) / 2147483648.0f; }
                                else if (bytes == 4)            { int32_t s; std::memcpy (&s, p, 4); v = s / 2147483648.0f; }
                                peak = std::max (peak, std::fabs (v));
                            }
                            notePeak (ch, peak);
                        }
                    capture->ReleaseBuffer (frames);
                    hr = capture->GetNextPacketSize (&packet);
                }
                if (FAILED (hr))
                    break; // device removed or its format changed: start over
            }
            client->Stop();
        }
        else
        {
            channelCount = 0;
            setDeviceName (L"");
        }
        CoTaskMemFree (mix);
        release (capture);
        release (client);
        release (device);
        if (! audioStop)
            Sleep (ok ? 50 : 1000);
    }
    release (enumerator);
    CoUninitialize();
    return 0;
}

// The channels as Head Tracking Host shows them: its names (L, R, C, Lfe, Lss, Rss, Lrs, Rrs ...)
// and its order (side surrounds before rear surrounds). device = channel index in the device's audio.
struct Channel { std::wstring name; int device; int order; };

std::vector<Channel> channelLayout (int count, unsigned mask)
{
    const bool hasSide = (mask & SPEAKER_SIDE_LEFT) != 0, hasBack = (mask & SPEAKER_BACK_LEFT) != 0;
    // Speaker bit -> name and position in Head Tracking Host's order.
    struct Entry { unsigned bit; const wchar_t* name; int order; };
    const Entry entries[] = {
        { SPEAKER_FRONT_LEFT, L"L", 1 },             { SPEAKER_FRONT_RIGHT, L"R", 2 },
        { SPEAKER_FRONT_CENTER, L"C", 3 },           { SPEAKER_LOW_FREQUENCY, L"Lfe", 4 },
        // 5.1 has one surround pair (Ls Rs); 7.1 has side (Lss Rss) and rear (Lrs Rrs) surrounds.
        { SPEAKER_BACK_LEFT, hasSide ? L"Lrs" : L"Ls", hasSide ? 28 : 5 },
        { SPEAKER_BACK_RIGHT, hasSide ? L"Rrs" : L"Rs", hasSide ? 29 : 6 },
        { SPEAKER_FRONT_LEFT_OF_CENTER, L"Lc", 7 },  { SPEAKER_FRONT_RIGHT_OF_CENTER, L"Rc", 8 },
        { SPEAKER_BACK_CENTER, L"Cs", 9 },
        { SPEAKER_SIDE_LEFT, hasBack ? L"Lss" : L"Ls", hasBack ? 10 : 5 },
        { SPEAKER_SIDE_RIGHT, hasBack ? L"Rss" : L"Rs", hasBack ? 11 : 6 },
        { SPEAKER_TOP_CENTER, L"Tm", 12 },           { SPEAKER_TOP_FRONT_LEFT, L"Tfl", 13 },
        { SPEAKER_TOP_FRONT_CENTER, L"Tfc", 14 },    { SPEAKER_TOP_FRONT_RIGHT, L"Tfr", 15 },
        { SPEAKER_TOP_BACK_LEFT, L"Trl", 16 },       { SPEAKER_TOP_BACK_CENTER, L"Trc", 17 },
        { SPEAKER_TOP_BACK_RIGHT, L"Trr", 18 } };
    std::vector<Channel> result;
    for (const auto& e : entries)
        if ((mask & e.bit) != 0 && (int) result.size() < count)
            result.push_back ({ e.name, (int) result.size(), e.order });
    // Without a speaker layout (or more channels than speakers): numbers, in the device's order.
    while ((int) result.size() < count)
        result.push_back ({ std::to_wstring (result.size() + 1), (int) result.size(), 100 + (int) result.size() });
    std::stable_sort (result.begin(), result.end(), [] (const Channel& a, const Channel& b) { return a.order < b.order; });
    return result;
}

// The speaker setup's name (Mono, Stereo, Quad, 5.1, 7.1, 7.1.4), or the number of channels
// for any other setup, e.g. "16 ch".
std::wstring layoutName (const std::vector<Channel>& layout, bool shortForm)
{
    std::set<std::wstring> names;
    for (const auto& c : layout)
        names.insert (c.name);
    using Names = std::set<std::wstring>;
    const Names surround71 { L"L", L"R", L"C", L"Lfe", L"Lss", L"Rss", L"Lrs", L"Rrs" };
    Names surround714 = surround71;
    surround714.insert ({ L"Tfl", L"Tfr", L"Trl", L"Trr" });
    if (layout.size() == 1)                                              return L"Mono";
    if (names == Names { L"L", L"R" })                                    return L"Stereo";
    if (names == Names { L"L", L"R", L"Ls", L"Rs" })                      return L"Quad";
    if (names == Names { L"L", L"R", L"C", L"Lfe", L"Ls", L"Rs" })        return L"5.1";
    if (names == surround71)                                              return L"7.1";
    if (names == Names { L"L", L"R", L"C", L"Lfe", L"Ls", L"Rs", L"Lc", L"Rc" }) return L"7.1 wide";
    if (names == surround714)                                             return L"7.1.4";
    return std::to_wstring (layout.size()) + (shortForm ? L" ch" : L" channels");
}

//==============================================================================
// Keyboard shortcut
std::wstring keyName (unsigned vk)
{
    if (vk >= VK_F1 && vk <= VK_F24)
        return L"F" + std::to_wstring (vk - VK_F1 + 1);
    UINT scan = MapVirtualKeyW (vk, MAPVK_VK_TO_VSC);
    switch (vk)
    {
        case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_DIVIDE: case VK_NUMLOCK:
            scan |= 0x100; break;
        default: break;
    }
    wchar_t text[64] = {};
    if (GetKeyNameTextW ((LONG) (scan << 16), text, 64) > 0)
    {
        CharUpperW (text); // Windows names some keys in lower case (e.g. "ö"): shortcuts show "Ö"
        return text;
    }
    return L"Key " + std::to_wstring (vk);
}

std::wstring hotkeyText (unsigned mods, unsigned vk)
{
    std::wstring s;
    if (mods & MOD_CONTROL) s += L"Ctrl+";
    if (mods & MOD_ALT)     s += L"Alt+";
    if (mods & MOD_SHIFT)   s += L"Shift+";
    if (mods & MOD_WIN)     s += L"Win+";
    return s + keyName (vk);
}

//==============================================================================
// Windows
HINSTANCE instance;
HWND mainWindow, overlayWindow, settingsWindow;
HFONT uiFont;
constexpr UINT trayMessage = WM_APP + 1;
constexpr UINT showSettingsMessage = WM_APP + 2;   // sent by a second start of the program
constexpr int hotkeyId = 1;
UINT taskbarCreatedMessage;
bool hotkeyOk = true;

void updateSettingsWindow();
void updateOverlayPlace();

void registerHotkey()
{
    UnregisterHotKey (mainWindow, hotkeyId);
    hotkeyOk = RegisterHotKey (mainWindow, hotkeyId, settings.hotkeyMods | MOD_NOREPEAT, settings.hotkeyKey) != 0;
}

void setOverlayVisible (bool visible)
{
    settings.showOverlay = visible;
    saveSettings();
    updateOverlayPlace();
    updateSettingsWindow();
}

//==============================================================================
// Overlay
float displayLevels[maxChannels];
// The colours of Head Tracking Host.
const COLORREF background = RGB (0x2a, 0x2a, 0x2a), track = RGB (0x3a, 0x3a, 0x3c), accent = RGB (0x0a, 0x84, 0xff),
               secondary = RGB (0xa1, 0xa1, 0xa6);

struct OverlayLayout
{
    int padding, barWidth, gap, barHeight, labelHeight, headerHeight, labelFont, headerFont, outputHeight, statusHeight, width, height;
};

//==============================================================================
// Virtual Surround Host: while it runs, it writes its channel routing and the device it records to
// "%APPDATA%\Virtual Surround Host\status.txt" every two seconds (and deletes the file on exit).
// The overlay shows the routing in a line below the bars, but only while VSH runs and records the
// device measured here: then the bars show the channels as they arrive, before VSH's routing.
// Sidebar writes the same file; Skylight Horizon 360 writes one in its own folder.
std::wstring vshStatus; // the line, empty = not shown
std::wstring vshOutput; // below the header: where that program plays to, empty = not shown

std::wstring readStatusFile (const wchar_t* folder, const std::wstring& writer, const std::wstring& measured, std::wstring& output)
{
    PWSTR appData = nullptr;
    std::wstring path;
    if (SUCCEEDED (SHGetKnownFolderPath (FOLDERID_RoamingAppData, 0, nullptr, &appData)))
        path = std::wstring (appData) + L"\\" + folder + L"\\status.txt";
    CoTaskMemFree (appData);
    WIN32_FILE_ATTRIBUTE_DATA info {};
    if (path.empty() || measured.empty() || ! GetFileAttributesExW (path.c_str(), GetFileExInfoStandard, &info))
        return {};
    FILETIME nowFt;
    GetSystemTimeAsFileTime (&nowFt);
    const auto ticks = [] (const FILETIME& f) { return ((uint64_t) f.dwHighDateTime << 32) | f.dwLowDateTime; };
    const uint64_t written = ticks (info.ftLastWriteTime), now = ticks (nowFt);
    if (now > written && now - written > 6ull * 10000000ull)
        return {}; // not refreshed: VSH is not running (any more)

    HANDLE h = CreateFileW (path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return {};
    char buffer[2048];
    DWORD read = 0;
    const bool ok = ReadFile (h, buffer, sizeof (buffer) - 1, &read, nullptr);
    CloseHandle (h);
    if (! ok)
        return {};
    std::string text (buffer, read), routing, device, name, plays;
    size_t start = 0;
    while (start < text.size())
    {
        size_t end = text.find ('\n', start);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr (start, end - start);
        if (! line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind ("routing=", 0) == 0) routing = line.substr (8);
        if (line.rfind ("device=", 0) == 0)  device = line.substr (7);
        if (line.rfind ("name=", 0) == 0)    name = line.substr (5); // another program writing the file (Sidebar)
        if (line.rfind ("output=", 0) == 0)  plays = line.substr (7);
        start = end + 1;
    }
    const int length = MultiByteToWideChar (CP_UTF8, 0, device.c_str(), (int) device.size(), nullptr, 0);
    std::wstring wideDevice ((size_t) std::max (0, length), L'\0');
    if (length > 0)
        MultiByteToWideChar (CP_UTF8, 0, device.c_str(), (int) device.size(), wideDevice.data(), length);
    if (CompareStringOrdinal (wideDevice.c_str(), -1, measured.c_str(), -1, TRUE) != CSTR_EQUAL)
        return {}; // VSH records another device
    // The program that writes the file: VSH unless it names itself (Sidebar does).
    std::wstring who = writer;
    if (! name.empty())
    {
        const int n = MultiByteToWideChar (CP_UTF8, 0, name.c_str(), (int) name.size(), nullptr, 0);
        if (n > 0)
        {
            who.assign ((size_t) n, L'\0');
            MultiByteToWideChar (CP_UTF8, 0, name.c_str(), (int) name.size(), who.data(), n);
        }
    }
    output.clear();
    if (const int n = plays.empty() ? 0 : MultiByteToWideChar (CP_UTF8, 0, plays.c_str(), (int) plays.size(), nullptr, 0); n > 0)
    {
        output.assign ((size_t) n, L'\0');
        MultiByteToWideChar (CP_UTF8, 0, plays.c_str(), (int) plays.size(), output.data(), n);
        output = L"\u2192 " + output;
    }
    if (routing == "standard") return who + L": Standard channel routing";
    if (routing == "swapped")  return who + L": Side/Rear swapped";
    if (routing == "custom")   return who + L": Custom channel routing";
    return {};
}

std::wstring readVshStatus (const std::wstring& measured, std::wstring& output)
{
    output.clear();
    const auto status = readStatusFile (L"Virtual Surround Host", L"VSH", measured, output);
    return ! status.empty() ? status : readStatusFile (L"Skylight Horizon 360", L"Skylight Horizon 360", measured, output);
}

// The width of a text in the overlay's label font.
int labelTextWidth (const std::wstring& text, int fontPx)
{
    static std::wstring lastText;
    static int lastFont = 0, lastWidth = 0;
    if (text == lastText && fontPx == lastFont)
        return lastWidth; // measured once, not at every repaint
    HDC dc = GetDC (nullptr);
    HFONT font = CreateFontW (-fontPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ old = SelectObject (dc, font);
    SIZE size {};
    GetTextExtentPoint32W (dc, text.c_str(), (int) text.size(), &size);
    SelectObject (dc, old);
    DeleteObject (font);
    ReleaseDC (nullptr, dc);
    lastText = text;
    lastFont = fontPx;
    lastWidth = (int) size.cx;
    return lastWidth;
}

// Like Head Tracking Host's input levels: 4 px gaps, 10 px labels in a 14 px row; the size setting
// scales the bars.
OverlayLayout overlayLayout (int channels, float scale)
{
    static const int bars[]    = { 12, 18, 26 };
    static const int heights[] = { 56, 80, 120 };
    OverlayLayout l {};
    auto px = [scale] (float v) { return (int) std::lround (v * scale); };
    const float big = settings.size == 2 ? 1.2f : 1.0f;
    l.padding = px (10);
    l.barWidth = px ((float) bars[settings.size]);
    l.gap = px (4);
    l.barHeight = px ((float) heights[settings.size]);
    l.labelFont = px (10 * big);
    l.labelHeight = px (14 * big);
    l.headerFont = px (11 * big);
    l.headerHeight = px (18 * big);
    l.outputHeight = vshOutput.empty() || channels == 0 ? 0 : l.labelHeight + px (4);
    l.statusHeight = vshStatus.empty() || channels == 0 ? 0 : l.labelHeight + px (2);
    const int n = std::max (channels, 2);
    l.width = std::max (2 * l.padding + n * l.barWidth + (n - 1) * l.gap, px (settings.size == 0 ? 120.0f : 150.0f));
    if (l.statusHeight > 0)
        l.width = std::max (l.width, 2 * l.padding + labelTextWidth (vshStatus, l.labelFont) + px (2));
    l.height = 2 * l.padding + l.headerHeight + l.outputHeight + l.barHeight + 2 + l.labelHeight + l.statusHeight;
    return l;
}

// How large the meter is drawn on a screen: 1 at 1080p, and the same share of every larger screen. Windows' scaling does
// not count (everyone sets it as they like). A small, dense screen (handhelds: 210 to 320 pixels per inch) gets as much
// as its text needs to be read.
float screenScale (HMONITOR monitor)
{
    MONITORINFO mi {};
    mi.cbSize = sizeof (mi);
    if (! GetMonitorInfoW (monitor, &mi))
        return 1.0f;
    const float shorter = (float) std::min (mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top);
    using DpiForMonitor = HRESULT (WINAPI*) (HMONITOR, int, UINT*, UINT*);
    static const auto dpiForMonitor = (DpiForMonitor) (void*) GetProcAddress (LoadLibraryW (L"shcore.dll"), "GetDpiForMonitor");
    UINT x = 0, y = 0;
    float readable = 0.0f;
    if (dpiForMonitor != nullptr && SUCCEEDED (dpiForMonitor (monitor, 2 /* MDT_RAW_DPI: the screen's own */, &x, &y)))
    {
        const float density = std::sqrt ((float) x * (float) y);
        if (density > 60.0f && density < 500.0f) // some televisions and projectors report nonsense
            readable = std::min (density / 180.0f, 2.0f);
    }
    return std::clamp (std::max (shorter / 1080.0f, readable), 1.0f, 4.0f);
}

float overlayScale = 1.0f; // of the screen the overlay is on

// Sidebar's panel (lumen-tools/Sidebar), if it runs: the overlay stays just below it, so the panel is never covered.
// Both use the UIAccess band; without this the overlay pushed itself in front of the panel every second.
HWND sidebarPanel()
{
    HWND found = nullptr;
    for (HWND h = FindWindowExW (nullptr, nullptr, nullptr, L"Sidebar"); h != nullptr && found == nullptr;
         h = FindWindowExW (nullptr, h, nullptr, L"Sidebar"))
    {
        DWORD pid = 0;
        GetWindowThreadProcessId (h, &pid);
        HANDLE process = OpenProcess (PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (process == nullptr)
            continue;
        wchar_t path[MAX_PATH] {};
        DWORD size = MAX_PATH;
        if (QueryFullProcessImageNameW (process, 0, path, &size))
        {
            const std::wstring exe (path, size);
            const auto name = exe.substr (exe.find_last_of (L"\\/") + 1);
            if (CompareStringOrdinal (name.c_str(), -1, L"Sidebar.exe", -1, TRUE) == CSTR_EQUAL)
                found = h;
        }
        CloseHandle (process);
    }
    return found;
}

// Puts the overlay into the chosen corner of the screen the active window is on, above everything
// (except Sidebar's panel).
void placeOverlay()
{
    HWND panel = sidebarPanel();
    // Only below a topmost panel that is out on a screen: below a normal window the overlay would lose its own topmost
    // place, and the closed panel waits off every screen (still topmost) - then the overlay goes to the very front as
    // usual, above Lossless Scaling's picture.
    if (panel != nullptr && ((GetWindowLongW (panel, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0 || ! IsWindowVisible (panel)
                             || MonitorFromWindow (panel, MONITOR_DEFAULTTONULL) == nullptr))
        panel = nullptr;
    HWND above = panel != nullptr ? panel : HWND_TOPMOST;
    HWND fg = GetForegroundWindow();
    HMONITOR monitor = MonitorFromWindow (fg != nullptr ? fg : overlayWindow, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi {};
    mi.cbSize = sizeof (mi);
    GetMonitorInfoW (monitor, &mi);
    const float scale = overlayScale = screenScale (monitor);
    const auto l = overlayLayout (channelCount, scale);
    const int margin = (int) std::lround (16 * scale);
    // The work area: the screen without the taskbar (wherever it is).
    const RECT& m = mi.rcWork;
    const int x = (settings.corner % 2 == 0) ? m.left + margin : m.right - margin - l.width;
    // At the top a little lower, below a bar overlay at the screen edge (e.g. LT MangoHud): two
    // overlays that overlap keep pushing each other to the front.
    const int topOffset = (int) std::lround (40 * scale);
    const int y = (settings.corner < 2) ? m.top + margin + topOffset : m.bottom - margin - l.height;

    RECT current;
    GetWindowRect (overlayWindow, &current);
    if (current.left != x || current.top != y || current.right - current.left != l.width || current.bottom - current.top != l.height)
    {
        SetWindowPos (overlayWindow, above, x, y, l.width, l.height, SWP_NOACTIVATE);
        HRGN region = CreateRoundRectRgn (0, 0, l.width + 1, l.height + 1, (int) (10 * scale), (int) (10 * scale));
        SetWindowRgn (overlayWindow, region, TRUE);
    }
    else
    {
        // Fullscreen games are often topmost too: stay above them.
        SetWindowPos (overlayWindow, above, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

void fillRounded (HDC dc, const RECT& r, COLORREF colour, int radius)
{
    HBRUSH brush = CreateSolidBrush (colour);
    HGDIOBJ oldBrush = SelectObject (dc, brush);
    HGDIOBJ oldPen = SelectObject (dc, GetStockObject (NULL_PEN));
    RoundRect (dc, r.left, r.top, r.right + 1, r.bottom + 1, 2 * radius, 2 * radius);
    SelectObject (dc, oldPen);
    SelectObject (dc, oldBrush);
    DeleteObject (brush);
}

void paintOverlay (HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC target = BeginPaint (hwnd, &ps);
    RECT client;
    GetClientRect (hwnd, &client);
    const int w = client.right, h = client.bottom;
    HDC dc = CreateCompatibleDC (target);
    HBITMAP bitmap = CreateCompatibleBitmap (target, w, h);
    HGDIOBJ oldBitmap = SelectObject (dc, bitmap);

    const float scale = overlayScale;
    const int channels = channelCount;
    const auto l = overlayLayout (channels, scale);
    const int radius = std::max (1, (int) std::lround (2 * scale));

    HBRUSH bg = CreateSolidBrush (background);
    FillRect (dc, &client, bg);
    DeleteObject (bg);
    SetBkMode (dc, TRANSPARENT);
    SetTextColor (dc, secondary);

    // Header, like the group titles in Head Tracking Host: the device and its number of channels.
    HFONT headerFont = CreateFontW (-l.headerFont, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                    CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ oldFont = SelectObject (dc, headerFont);
    const auto layout = channelLayout (channels, channelMask);
    // The speaker setup always stays visible on the right; only a long device name is shortened.
    const std::wstring name = channels > 0 ? getDeviceName() : std::wstring (L"No playback device");
    const std::wstring setup = channels > 0 ? L"  \u00b7  " + layoutName (layout, true) : std::wstring();
    RECT headerArea { l.padding, l.padding, w - l.padding, l.padding + l.headerHeight };
    SIZE setupSize {};
    if (! setup.empty())
        GetTextExtentPoint32W (dc, setup.c_str(), (int) setup.size(), &setupSize);
    RECT nameArea = headerArea;
    nameArea.right = std::max (nameArea.left, nameArea.right - (int) setupSize.cx);
    RECT nameUsed = nameArea; // how wide the (possibly shortened) name really is
    DrawTextW (dc, name.c_str(), -1, &nameUsed, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX | DT_CALCRECT);
    nameUsed.right = std::min (nameUsed.right, nameArea.right);
    DrawTextW (dc, name.c_str(), -1, &nameArea, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (! setup.empty())
    {
        RECT setupArea { nameUsed.right, headerArea.top, headerArea.right, headerArea.bottom };
        DrawTextW (dc, setup.c_str(), -1, &setupArea, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
    }

    // Bars, -60 dB to 0 dB, in Head Tracking Host's order and with its channel names.
    HFONT labelFont = CreateFontW (-l.labelFont, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                   CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    SelectObject (dc, labelFont);
    // Below it, where VSH, Sidebar or Skylight Horizon plays the sound to.
    if (l.outputHeight > 0)
    {
        RECT output { l.padding, l.padding + l.headerHeight - (int) std::lround (3 * scale), w - l.padding, l.padding + l.headerHeight + l.labelHeight };
        DrawTextW (dc, vshOutput.c_str(), -1, &output, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    const int barsWidth = channels * l.barWidth + std::max (0, channels - 1) * l.gap;
    int x = (w - barsWidth) / 2;
    const int top = l.padding + l.headerHeight + l.outputHeight;
    for (const auto& channel : layout)
    {
        RECT bar { x, top, x + l.barWidth, top + l.barHeight };
        fillRounded (dc, bar, track, radius);
        const float level = displayLevels[channel.device];
        if (level > 0.001f)
        {
            const float db = std::max (-60.0f, 20.0f * std::log10 (level));
            const float amount = std::clamp ((db + 60.0f) / 60.0f, 0.0f, 1.0f);
            RECT fill = bar;
            fill.top = bar.bottom - (int) std::lround (amount * l.barHeight);
            if (fill.bottom - fill.top > 0)
                fillRounded (dc, fill, accent, radius);
        }
        RECT label { x - l.gap, top + l.barHeight + 2, x + l.barWidth + l.gap, top + l.barHeight + 2 + l.labelHeight };
        DrawTextW (dc, channel.name.c_str(), -1, &label, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        x += l.barWidth + l.gap;
    }
    if (l.statusHeight > 0)
    {
        RECT status { l.padding, h - l.padding - l.labelHeight, w - l.padding, h - l.padding };
        DrawTextW (dc, vshStatus.c_str(), -1, &status, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    BitBlt (target, 0, 0, w, h, dc, 0, 0, SRCCOPY);
    SelectObject (dc, oldFont);
    DeleteObject (headerFont);
    DeleteObject (labelFont);
    SelectObject (dc, oldBitmap);
    DeleteObject (bitmap);
    DeleteDC (dc);
    EndPaint (hwnd, &ps);
}

//==============================================================================
// Show in RTSS: while the active game has RTSS's overlay, the meter is drawn there (rtss_meter.h) instead of in the
// overlay window, always with eight channels. Everywhere else the window shows as usual.
bool shownInRtss = false;

// The bar of RTSS's meter a channel belongs to, by its name; -1: none (height channels, unnamed ones).
int rtssBar (const std::wstring& name)
{
    static const wchar_t* const names[8] = { L"L", L"R", L"C", L"Lfe", L"Lss", L"Rss", L"Lrs", L"Rrs" };
    for (int i = 0; i < 8; ++i)
        if (name == names[i])
            return i;
    if (name == L"Ls") return 4;
    if (name == L"Rs") return 5;
    return name == L"1" ? 0 : name == L"2" ? 1 : -1;
}

// RTSS's font is wider than the window's: shorter words, so the line fits below the bars.
std::string rtssStatus (std::wstring line)
{
    for (const auto& [from, to] : { std::pair<const wchar_t*, const wchar_t*> { L" channel routing", L" routing" },
                                    { L"Skylight Horizon 360", L"Skylight" } })
        if (const auto at = line.find (from); at != std::wstring::npos)
            line.replace (at, wcslen (from), to);
    return rtss::narrow (line);
}

bool drawInRtss()
{
    HWND game = GetForegroundWindow();
    DWORD pid = 0;
    if (game == nullptr || GetWindowThreadProcessId (game, &pid) == 0 || pid == GetCurrentProcessId())
        return false;
    RECT client {};
    GetClientRect (game, &client);

    const int channels = channelCount;
    const auto layout = channelLayout (channels, channelMask);
    rtss::Meter meter;
    meter.device = rtss::narrow (channels > 0 ? getDeviceName() : std::wstring (L"No playback device"));
    meter.setup = channels > 0 ? rtss::narrow (layoutName (layout, true)) : std::string();
    meter.output = channels > 0 ? rtss::narrow (vshOutput) : std::string();
    meter.status = channels > 0 ? rtssStatus (vshStatus) : std::string();
    meter.corner = settings.corner;
    meter.size = settings.size;
    for (const auto& channel : layout)
    {
        const int bar = rtssBar (channel.name);
        const float level = displayLevels[channel.device];
        if (bar >= 0 && level > 0.001f)
            meter.bars[bar] = (int) std::lround (std::clamp ((20.0f * std::log10 (level) + 60.0f) / 60.0f, 0.0f, 1.0f) * 100.0f);
    }
    meter.scale = screenScale (MonitorFromWindow (game, MONITOR_DEFAULTTONEAREST));
    return rtss::draw (meter, pid, client.right, client.bottom) != rtss::Result::notThere;
}

// While WinGlass shades the part of the screen the meter is on, the meter stays out of screen capture. Otherwise WinGlass
// takes it too, and its shaded copy shines through the meter's see-through background. Only then, so screenshots and
// recordings still show it. WinGlass's window is topmost while it works.
BOOL CALLBACK findShader (HWND hwnd, LPARAM found)
{
    RECT r, meter, both;
    if (! IsWindowVisible (hwnd) || (GetWindowLongW (hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0
        || ! GetWindowRect (hwnd, &r) || ! GetWindowRect (overlayWindow, &meter) || ! IntersectRect (&both, &r, &meter))
        return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId (hwnd, &pid);
    HANDLE process = OpenProcess (PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr)
        return TRUE;
    wchar_t path[MAX_PATH] {};
    DWORD size = MAX_PATH;
    const bool known = QueryFullProcessImageNameW (process, 0, path, &size) != FALSE;
    CloseHandle (process);
    const std::wstring exe (path, known ? size : 0);
    if (CompareStringOrdinal (exe.substr (exe.find_last_of (L"\\/") + 1).c_str(), -1, L"WinGlass.exe", -1, TRUE) != CSTR_EQUAL)
        return TRUE;
    *reinterpret_cast<bool*> (found) = true;
    return FALSE;
}

void stayOutOfShader()
{
    static ULONGLONG checked = 0;
    static bool out = false;
    if (GetTickCount64() - checked < 100)
        return;
    checked = GetTickCount64();
    bool shader = false;
    EnumWindows (findShader, (LPARAM) &shader);
    if (shader != out && SetWindowDisplayAffinity (overlayWindow, shader ? 0x11 /* WDA_EXCLUDEFROMCAPTURE */ : WDA_NONE))
        out = shader;
}

// Overlay window or RTSS: called with every update of the levels, and when a setting changes.
void updateOverlayPlace()
{
    stayOutOfShader();
    // Also with the window hidden: then the meter is only in RTSS.
    const bool inRtss = settings.showInRtss && drawInRtss();
    if (shownInRtss && ! inRtss)
        rtss::clear();
    shownInRtss = inRtss;
    const bool window = settings.showOverlay && ! inRtss;
    if (window == (IsWindowVisible (overlayWindow) != FALSE))
        return;
    if (window)
        placeOverlay();
    ShowWindow (overlayWindow, window ? SW_SHOWNOACTIVATE : SW_HIDE);
}

LRESULT CALLBACK overlayProc (HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
        case WM_PAINT:
            paintOverlay (hwnd);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_TIMER:
        {
            if (wParam == 1)
            {
                for (int ch = 0; ch < maxChannels; ++ch)
                    displayLevels[ch] = std::max (peaks[ch].exchange (0.0f), displayLevels[ch] * 0.93f); // as in Head Tracking Host: slow, calm release
                updateOverlayPlace();
                if (IsWindowVisible (hwnd))
                    InvalidateRect (hwnd, nullptr, FALSE);
            }
            else if (wParam == 2)
            {
                std::wstring output;
                auto status = readVshStatus (channelCount > 0 ? getDeviceName() : std::wstring(), output);
                const bool changed = status != vshStatus || output != vshOutput;
                vshOutput = std::move (output);
                vshStatus = std::move (status);
                if (IsWindowVisible (hwnd))
                {
                    placeOverlay(); // the size follows the status line
                    if (changed)
                        InvalidateRect (hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW (hwnd, msg, wParam, lParam);
}

//==============================================================================
// Tray icon
void addTrayIcon()
{
    NOTIFYICONDATAW nid {};
    nid.cbSize = sizeof (nid);
    nid.hWnd = mainWindow;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = trayMessage;
    nid.hIcon = (HICON) LoadImageW (instance, MAKEINTRESOURCEW (IDI_APP), IMAGE_ICON, GetSystemMetrics (SM_CXSMICON),
                                    GetSystemMetrics (SM_CYSMICON), LR_DEFAULTCOLOR);
    wcscpy_s (nid.szTip, L"Live Meter");
    Shell_NotifyIconW (NIM_ADD, &nid);
}

void removeTrayIcon()
{
    NOTIFYICONDATAW nid {};
    nid.cbSize = sizeof (nid);
    nid.hWnd = mainWindow;
    nid.uID = 1;
    Shell_NotifyIconW (NIM_DELETE, &nid);
}

void showSettings();

void showTrayMenu()
{
    HMENU menu = CreatePopupMenu();
    AppendMenuW (menu, MF_STRING | (settings.showOverlay ? MF_CHECKED : 0), 1,
                 (L"Show overlay\t" + hotkeyText (settings.hotkeyMods, settings.hotkeyKey)).c_str());
    AppendMenuW (menu, MF_STRING, 2, L"Settings...");
    AppendMenuW (menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW (menu, MF_STRING, 3, L"Exit");
    POINT p;
    GetCursorPos (&p);
    SetForegroundWindow (mainWindow);
    const int command = TrackPopupMenu (menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, p.x, p.y, 0, mainWindow, nullptr);
    DestroyMenu (menu);
    switch (command)
    {
        case 1: setOverlayVisible (! settings.showOverlay); break;
        case 2: showSettings(); break;
        case 3: DestroyWindow (mainWindow); break;
        default: break;
    }
}

LRESULT CALLBACK mainProc (HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == trayMessage)
    {
        if (LOWORD (lParam) == WM_LBUTTONUP)
            showSettings();
        else if (LOWORD (lParam) == WM_RBUTTONUP || LOWORD (lParam) == WM_CONTEXTMENU)
            showTrayMenu();
        return 0;
    }
    if (msg == showSettingsMessage)
    {
        showSettings();
        return 0;
    }
    if (msg == taskbarCreatedMessage && taskbarCreatedMessage != 0)
    {
        addTrayIcon(); // Explorer restarted
        return 0;
    }
    switch (msg)
    {
        case WM_HOTKEY:
            if (wParam == hotkeyId)
                setOverlayVisible (! settings.showOverlay);
            return 0;
        case WM_DESTROY:
            KillTimer (overlayWindow, 1);
            if (shownInRtss)
                rtss::clear();
            removeTrayIcon();
            PostQuitMessage (0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW (hwnd, msg, wParam, lParam);
}

//==============================================================================
// Settings window
enum ControlId
{
    idShowOverlay = 100, idHotkey, idPosition, idSize, idStartWithWindows, idExit, idClose, idDevice, idHotkeyNote, idShowInRtss
};
bool capturingHotkey = false;

HWND control (int id) { return GetDlgItem (settingsWindow, id); }

void updateSettingsWindow()
{
    if (settingsWindow == nullptr)
        return;
    Button_SetCheck (control (idShowOverlay), settings.showOverlay ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck (control (idStartWithWindows), settings.startWithWindows ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck (control (idShowInRtss), settings.showInRtss ? BST_CHECKED : BST_UNCHECKED);
    ComboBox_SetCurSel (control (idPosition), settings.corner);
    ComboBox_SetCurSel (control (idSize), settings.size);
    SetWindowTextW (control (idHotkey), capturingHotkey ? L"Press the keys... (Esc: cancel)"
                                                        : hotkeyText (settings.hotkeyMods, settings.hotkeyKey).c_str());
    SetWindowTextW (control (idHotkeyNote), hotkeyOk ? L"" : L"This shortcut is used by another program. Choose another one.");
}

void updateDeviceText()
{
    if (settingsWindow == nullptr)
        return;
    const int channels = channelCount;
    const std::wstring text = channels > 0 ? L"Measuring: " + getDeviceName() + L" (" + layoutName (channelLayout (channels, channelMask), false) + L")"
                                           : std::wstring (L"Measuring: no playback device");
    wchar_t current[512] = {};
    GetWindowTextW (control (idDevice), current, 512);
    if (text != current)
        SetWindowTextW (control (idDevice), text.c_str());
}

// While "Press the keys..." is shown, the next key with at least one modifier (or an F key)
// becomes the shortcut. Called from the message loop for every key press.
bool handleHotkeyCapture (const MSG& m)
{
    if (! capturingHotkey || (m.message != WM_KEYDOWN && m.message != WM_SYSKEYDOWN))
        return false;
    const unsigned vk = (unsigned) m.wParam;
    if (vk == VK_ESCAPE)
    {
        capturingHotkey = false;
        registerHotkey();
        updateSettingsWindow();
        return true;
    }
    if (vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT || vk == VK_LWIN || vk == VK_RWIN
        || vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_LMENU || vk == VK_RMENU || vk == VK_LSHIFT || vk == VK_RSHIFT)
        return true; // wait for the main key
    unsigned mods = 0;
    if (GetKeyState (VK_CONTROL) < 0) mods |= MOD_CONTROL;
    if (GetKeyState (VK_MENU) < 0)    mods |= MOD_ALT;
    if (GetKeyState (VK_SHIFT) < 0)   mods |= MOD_SHIFT;
    if (GetKeyState (VK_LWIN) < 0 || GetKeyState (VK_RWIN) < 0) mods |= MOD_WIN;
    const bool functionKey = vk >= VK_F1 && vk <= VK_F24;
    if (mods == 0 && ! functionKey)
        return true; // a plain key would get in the way while typing: needs a modifier
    capturingHotkey = false;
    const auto oldMods = settings.hotkeyMods, oldKey = settings.hotkeyKey;
    settings.hotkeyMods = mods;
    settings.hotkeyKey = vk;
    registerHotkey();
    if (! hotkeyOk)
    {
        settings.hotkeyMods = oldMods; // taken by another program: keep the previous one
        settings.hotkeyKey = oldKey;
        registerHotkey();
        hotkeyOk = false;
    }
    saveSettings();
    updateSettingsWindow();
    return true;
}

LRESULT CALLBACK settingsProc (HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
        case WM_COMMAND:
        {
            const int id = LOWORD (wParam), code = HIWORD (wParam);
            if (id == idShowOverlay && code == BN_CLICKED)
                setOverlayVisible (Button_GetCheck (control (idShowOverlay)) == BST_CHECKED);
            else if (id == idStartWithWindows && code == BN_CLICKED)
            {
                settings.startWithWindows = Button_GetCheck (control (idStartWithWindows)) == BST_CHECKED;
                saveSettings();
                applyStartWithWindows();
            }
            else if (id == idShowInRtss && code == BN_CLICKED)
            {
                settings.showInRtss = Button_GetCheck (control (idShowInRtss)) == BST_CHECKED;
                saveSettings();
                updateOverlayPlace();
            }
            else if (id == idHotkey && code == BN_CLICKED)
            {
                capturingHotkey = true;
                UnregisterHotKey (mainWindow, hotkeyId); // so the current shortcut can be pressed again
                updateSettingsWindow();
                SetFocus (control (idHotkey));
            }
            else if ((id == idPosition || id == idSize) && code == CBN_SELCHANGE)
            {
                settings.corner = ComboBox_GetCurSel (control (idPosition));
                settings.size = ComboBox_GetCurSel (control (idSize));
                saveSettings();
                placeOverlay();
                InvalidateRect (overlayWindow, nullptr, FALSE);
            }
            else if (id == idClose)
                ShowWindow (hwnd, SW_HIDE);
            else if (id == idExit)
                DestroyWindow (mainWindow);
            return 0;
        }
        case WM_TIMER:
            updateDeviceText();
            return 0;
        case WM_CLOSE:
            if (capturingHotkey)
            {
                capturingHotkey = false;
                registerHotkey();
            }
            ShowWindow (hwnd, SW_HIDE); // stays in the tray
            return 0;
        case WM_CTLCOLORSTATIC:
            if ((HWND) lParam == control (idHotkeyNote))
            {
                SetTextColor ((HDC) wParam, RGB (200, 40, 40));
                SetBkMode ((HDC) wParam, TRANSPARENT);
                return (LRESULT) GetSysColorBrush (COLOR_BTNFACE);
            }
            break;
        default:
            break;
    }
    return DefWindowProcW (hwnd, msg, wParam, lParam);
}

void createSettingsWindow()
{
    const float scale = GetDpiForSystem() / 96.0f;
    auto px = [scale] (int v) { return (int) std::lround (v * scale); };
    const int width = px (420), height = px (374);
    RECT r { 0, 0, width, height };
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectEx (&r, style, FALSE, 0);
    RECT work;
    SystemParametersInfoW (SPI_GETWORKAREA, 0, &work, 0);
    settingsWindow = CreateWindowExW (0, L"LiveMeterSettings", L"Live Meter", style,
                                      work.left + ((work.right - work.left) - (r.right - r.left)) / 2,
                                      work.top + ((work.bottom - work.top) - (r.bottom - r.top)) / 2,
                                      r.right - r.left, r.bottom - r.top, nullptr, nullptr, instance, nullptr);

    auto add = [&] (const wchar_t* cls, const wchar_t* text, DWORD extra, int x, int y, int w, int h, int id)
    {
        HWND c = CreateWindowExW (0, cls, text, WS_CHILD | WS_VISIBLE | extra, px (x), px (y), px (w), px (h),
                                  settingsWindow, (HMENU) (INT_PTR) id, instance, nullptr);
        SendMessageW (c, WM_SETFONT, (WPARAM) uiFont, TRUE);
        return c;
    };
    const int left = 16, labelW = 130, fieldX = 156, fieldW = 248;
    add (L"BUTTON", L"Show overlay", BS_AUTOCHECKBOX | WS_TABSTOP, left, 14, 300, 22, idShowOverlay);

    add (L"STATIC", L"Shortcut (show / hide):", SS_CENTERIMAGE, left, 46, labelW, 26, 0);
    add (L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, fieldX, 46, fieldW, 26, idHotkey);
    add (L"STATIC", L"", 0, fieldX, 74, fieldW, 32, idHotkeyNote);

    add (L"STATIC", L"Position:", SS_CENTERIMAGE, left, 108, labelW, 26, 0);
    HWND position = add (L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, fieldX, 108, fieldW, 200, idPosition);
    for (auto* item : { L"Top left", L"Top right", L"Bottom left", L"Bottom right" })
        ComboBox_AddString (position, item);

    add (L"STATIC", L"Size:", SS_CENTERIMAGE, left, 142, labelW, 26, 0);
    HWND size = add (L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, fieldX, 142, fieldW, 200, idSize);
    for (auto* item : { L"Small", L"Medium", L"Large" })
        ComboBox_AddString (size, item);

    add (L"BUTTON", L"Show in RTSS", BS_AUTOCHECKBOX | WS_TABSTOP, left, 178, 388, 22, idShowInRtss);
    add (L"STATIC", L"In games, next to any RTSS overlay.", 0, left + 18, 200, 370, 20, 0);
    add (L"BUTTON", L"Start with Windows (in the tray)", BS_AUTOCHECKBOX | WS_TABSTOP, left, 224, 300, 22, idStartWithWindows);
    add (L"STATIC", L"", SS_ENDELLIPSIS, left, 258, 388, 22, idDevice);
    add (L"STATIC", L"The overlay shows every channel played to the default playback device. "
                    L"It never takes the focus, so games keep running.", 0, left, 282, 388, 40, 0);

    add (L"BUTTON", L"Exit", BS_PUSHBUTTON | WS_TABSTOP, left, 332, 90, 28, idExit);
    add (L"BUTTON", L"Close", BS_DEFPUSHBUTTON | WS_TABSTOP, 314, 332, 90, 28, idClose);

    SetTimer (settingsWindow, 1, 500, nullptr);
    updateSettingsWindow();
    updateDeviceText();
}

void showSettings()
{
    if (settingsWindow == nullptr)
        createSettingsWindow();
    updateSettingsWindow();
    updateDeviceText();
    ShowWindow (settingsWindow, SW_SHOWNORMAL);
    SetForegroundWindow (settingsWindow);
}

void registerClass (const wchar_t* name, WNDPROC proc, HBRUSH brush)
{
    WNDCLASSEXW wc {};
    wc.cbSize = sizeof (wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW (nullptr, IDC_ARROW);
    wc.hbrBackground = brush;
    wc.lpszClassName = name;
    wc.hIcon = LoadIconW (instance, MAKEINTRESOURCEW (IDI_APP));
    wc.hIconSm = (HICON) LoadImageW (instance, MAKEINTRESOURCEW (IDI_APP), IMAGE_ICON, GetSystemMetrics (SM_CXSMICON),
                                     GetSystemMetrics (SM_CYSMICON), LR_DEFAULTCOLOR);
    RegisterClassExW (&wc);
}
} // namespace

int WINAPI wWinMain (HINSTANCE hInstance, HINSTANCE, PWSTR, int)
{
   #ifndef LM_UIACCESS
    // Installed with the Windows setup, LiveMeterUIAccess.exe sits next to this program: the same meter with
    // UIAccess, the band above all normal windows (as the on-screen keyboard), so the overlay shows above fullscreen
    // games too. Windows grants it only to a signed program in Program Files started through the shell, so it is
    // started from here. If Windows refuses, this program shows the meter itself (as the portable version).
    {
        auto exe = exePath();
        const std::wstring top = exe.substr (0, exe.find_last_of (L"\\/") + 1) + L"LiveMeterUIAccess.exe";
        if (GetFileAttributesW (top.c_str()) != INVALID_FILE_ATTRIBUTES)
        {
            SHELLEXECUTEINFOW sei { sizeof (sei) };
            sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
            sei.lpFile = top.c_str();
            sei.nShow = SW_SHOWNORMAL;
            if (ShellExecuteExW (&sei))
                return 0;
        }
    }
   #endif
    // One running copy: a second start opens the settings of the first one.
    HANDLE mutex = CreateMutexW (nullptr, TRUE, L"LiveMeter.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        if (HWND other = FindWindowW (L"LiveMeterMain", nullptr))
            PostMessageW (other, showSettingsMessage, 0, 0);
        return 0;
    }

    instance = hInstance;
    SetProcessDpiAwarenessContext (DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc { sizeof (icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx (&icc);
    InitializeCriticalSection (&deviceNameLock);
    for (auto& p : peaks)
        p = 0.0f;

    NONCLIENTMETRICSW metrics {};
    metrics.cbSize = sizeof (metrics);
    SystemParametersInfoW (SPI_GETNONCLIENTMETRICS, sizeof (metrics), &metrics, 0);
    uiFont = CreateFontIndirectW (&metrics.lfMessageFont);

    loadSettings();
    if (settings.startWithWindows)
        applyStartWithWindows(); // keeps the autostart entry pointing at this program

    registerClass (L"LiveMeterMain", mainProc, nullptr);
    registerClass (L"LiveMeterOverlay", overlayProc, nullptr);
    registerClass (L"LiveMeterSettings", settingsProc, GetSysColorBrush (COLOR_BTNFACE));

    taskbarCreatedMessage = RegisterWindowMessageW (L"TaskbarCreated");
    mainWindow = CreateWindowExW (0, L"LiveMeterMain", L"Live Meter", 0, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);

    // The overlay: on top, click-through, never focused, not in the taskbar or Alt+Tab.
    overlayWindow = CreateWindowExW (WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                     L"LiveMeterOverlay", L"Live Meter Overlay", WS_POPUP, 0, 0, 100, 100,
                                     nullptr, nullptr, instance, nullptr);
    SetLayeredWindowAttributes (overlayWindow, 0, 225, LWA_ALPHA);
    SetTimer (overlayWindow, 1, 33, nullptr);    // levels, ~30 times per second
    SetTimer (overlayWindow, 2, 1000, nullptr);  // position and staying on top

    addTrayIcon();
    registerHotkey();

    HANDLE audio = CreateThread (nullptr, 0, audioThread, nullptr, 0, nullptr);

    placeOverlay();
    updateOverlayPlace();
    if (firstStart)
    {
        saveSettings();
        showSettings();
    }

    MSG m;
    while (GetMessageW (&m, nullptr, 0, 0) > 0)
    {
        if (handleHotkeyCapture (m))
            continue;
        if (settingsWindow != nullptr && IsDialogMessageW (settingsWindow, &m))
            continue;
        TranslateMessage (&m);
        DispatchMessageW (&m);
    }

    audioStop = true;
    WaitForSingleObject (audio, 3000);
    CloseHandle (audio);
    UnregisterHotKey (mainWindow, hotkeyId);
    DeleteObject (uiFont);
    CoUninitialize();
    ReleaseMutex (mutex);
    CloseHandle (mutex);
    return 0;
}
