// Live Meter
// Copyright (c) 2026 lumen-tools and contributors
// SPDX-License-Identifier: MIT
//
// "Show in RTSS": the meter inside the overlay of RivaTuner Statistics Server (RTSS), next to whatever layout is
// loaded there, e.g. lumen-tools/MangoHud-RTSS-Overlays. RTSS lets several programs put something into its overlay,
// each into a slot of its own in a piece of shared memory (RTSSSharedMemory.h in RTSS's SDK), and draws it inside the
// game. Nothing is injected by Live Meter itself. The same drawing as in lumen-tools/Sidebar (RtssMeter.cs).
#pragma once

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace rtss
{
constexpr const char* owner = "LiveMeter";
constexpr const char* sidebarOwner = "SidebarLiveMeter"; // Sidebar shows its own meter there

// Offsets in RTSS's shared memory; the sizes and places of its two lists are in its header.
constexpr DWORD slotOwner = 256, slotText = 512, slotTextSize = 4096, slotBuffer = slotText + slotTextSize,
                slotBufferSize = 262144, slotText2 = slotBuffer + slotBufferSize, slotText2Size = 32768;
constexpr DWORD appFlags = 4 + 260, appResolutionX = 9224, appResolutionY = 9228;
constexpr DWORD samples = 512, objectSize = 36 + samples * 4; // one moving bar: RTSS_EMBEDDED_OBJECT_GRAPH

struct Meter
{
    std::string device, setup, output, status; // the lines; output and status may be empty
    int bars[8] {};                            // 0 to 100
    int corner = 1, size = 1;                  // as in Live Meter's settings
    float scale = 1.0f;                        // Windows' scaling
};

// The font RTSS's overlay is drawn with. Everything in it shares one font, so the meter's text sizes are shares of it.
struct Font
{
    std::string tag;     // the layout's font tag (RTSS 7.3.7 and newer), repeated in the meter's text
    double height = 20;  // pixels
    int zoom = 1;        // RTSS multiplies every position and size by it
};

// RTSS draws only the ASCII letters: "Kopfh\u00f6rer" is "Kopfhoerer", other accents come off.
inline std::string narrow (const std::wstring& text)
{
    std::wstring spelled;
    for (wchar_t c : text)
        switch (c)
        {
            case L'\u00e4': spelled += L"ae"; break;
            case L'\u00f6': spelled += L"oe"; break;
            case L'\u00fc': spelled += L"ue"; break;
            case L'\u00c4': spelled += L"Ae"; break;
            case L'\u00d6': spelled += L"Oe"; break;
            case L'\u00dc': spelled += L"Ue"; break;
            case L'\u00df': spelled += L"ss"; break;
            case L'\u2192': spelled += L"to"; break; // the arrow in front of the output
            default: spelled += c; break;
        }
    std::wstring parts ((size_t) std::max (1, NormalizeString (NormalizationD, spelled.c_str(), (int) spelled.size(), nullptr, 0)), L'\0');
    const int length = spelled.empty() ? 0 : NormalizeString (NormalizationD, spelled.c_str(), (int) spelled.size(), parts.data(), (int) parts.size());
    std::string result;
    for (int i = 0; i < length; ++i)
        if (const wchar_t c = parts[(size_t) i]; c >= 32 && c <= 126 && c != L'<' && c != L'>' && c != L'%') // those would be read as a tag
            result += (char) c;
    return result;
}

inline std::string shorten (const std::string& text, double characters)
{
    const size_t room = (size_t) std::max (4.0, characters);
    if (text.size() <= room)
        return text;
    auto cut = text.substr (0, room - 3);
    while (! cut.empty() && (cut.back() == ' ' || cut.back() == '('))
        cut.pop_back();
    return cut + "...";
}

inline void append (std::string& text, const char* format, ...)
{
    char buffer[512];
    va_list args;
    va_start (args, format);
    vsnprintf (buffer, sizeof (buffer), format, args);
    va_end (args);
    text += buffer;
}

// The meter as RTSS's hypertext, written the way its own Overlay editor does it: every part is a layer (L) at a fixed
// place (P) with a fixed size (E), a filled area is a bar over the whole layer (B=0,0 and a backspace), and the moving
// bars are the embedded objects (OBJ) that follow one another in the slot's buffer.
inline std::string hypertext (const Meter& m, const Font& font, int screenWidth, int screenHeight)
{
    static const char* const channels[8] = { "L", "R", "C", "Lfe", "Lss", "Rss", "Lrs", "Rrs" };
    static const int barWidths[] = { 12, 18, 26 }, barHeights[] = { 56, 80, 120 };
    const double big = m.size == 2 ? 1.2 : 1.0, unit = (double) m.scale / font.zoom, characterWidth = 0.66;
    auto px = [unit] (double v) { return std::max (1, (int) std::lround (v * unit)); };
    // The font size (in Live Meter's pixels) at which a text of this many characters fits.
    auto fitting = [&] (double wanted, size_t length, int width)
    { return length == 0 ? wanted : std::min (wanted, width / ((double) length * characterWidth * unit)); };

    // As overlayLayout and placeOverlay in main.cpp.
    const int padding = px (10), barWidth = px (barWidths[m.size]), gap = px (4), barHeight = px (barHeights[m.size]);
    const int label = px (14 * big), header = px (18 * big);
    const double labelFont = 10 * big, headerFont = 11 * big;
    const int outputHeight = m.output.empty() ? 0 : label + px (4), statusHeight = m.status.empty() ? 0 : label + px (2);
    const int inner = 8 * barWidth + 7 * gap, width = 2 * padding + inner;
    const int height = 2 * padding + header + outputHeight + barHeight + 2 + label + statusHeight;
    // Positions are in RTSS's zoomed pixels as well.
    const int fullWidth = screenWidth / font.zoom, fullHeight = screenHeight / font.zoom, margin = px (16);
    const int left = m.corner % 2 == 0 ? margin : fullWidth - margin - width;
    // At the top below a bar at the screen's edge, also where the layout's font makes that bar higher.
    const int underBar = (int) std::ceil (31 * font.height / 20 / font.zoom) + 2 + px (8);
    const int top = m.corner < 2 ? std::max (margin + px (40), underBar) : fullHeight - margin - height;

    std::string text = font.tag;
    int layer = 28; // MangoHud-RTSS-Overlays uses 0 to 26
    auto area = [&] (int x, int y, int w, int h, int radius, const char* colour)
    {
        append (text, "<P=%d,%d><L%d><C=%s><B=0,0", x, y, layer++, colour);
        if (! font.tag.empty())
            append (text, ",R%d", radius); // rounded bars came with the font tag
        append (text, ">\b<C><E=%d,%d> ", w, h);
    };
    auto line = [&] (int x, int y, int w, int h, int align, double size, const std::string& what)
    {
        append (text, "<P=%d,%d><L%d><E=%d,%d,%d><S=%d><C=A1A1A6>", x, y, layer++, w, h, align,
                std::max (10, (int) std::lround (100 * size * m.scale / font.height)));
        text += what + "<C><S>";
    };

    area (left, top, width, height, px (5), "E12A2A2A");
    // The speaker setup always stays; only a long device name is shortened.
    const std::string setup = m.setup.empty() ? std::string() : " - " + m.setup;
    line (left + padding, top + padding, inner, header, 0, headerFont,
          shorten (m.device, inner / (headerFont * unit * characterWidth) - (double) setup.size()) + setup);
    if (outputHeight > 0)
        line (left + padding, top + padding + header - px (3), inner, label, 0, labelFont,
              shorten (m.output, inner / (labelFont * unit * characterWidth)));
    const int barTop = top + padding + header + outputHeight;
    for (int i = 0; i < 8; ++i)
    {
        const int x = left + padding + i * (barWidth + gap);
        // A light veil that makes the window's 3A3A3C out of the background and stays as see-through as that is.
        area (x, barTop, barWidth, barHeight, px (2), "337A7A84");
        append (text, "<P=%d,%d><L%d><E=%d,%d><C=0A84FF><OBJ=%X><C>", x, barTop, layer++, barWidth, barHeight, i * objectSize);
        line (x - gap, barTop + barHeight + 2, barWidth + 2 * gap, label, 4, fitting (labelFont, strlen (channels[i]), barWidth + 2 * gap), channels[i]);
    }
    if (statusHeight > 0)
        line (left + padding, top + height - padding - label, inner, label, 4, fitting (labelFont, m.status.size(), inner), m.status);
    return text;
}

inline DWORD number (const BYTE* memory, size_t offset)
{
    DWORD value;
    memcpy (&value, memory + offset, sizeof (value));
    return value;
}

inline std::wstring pathOf (DWORD pid)
{
    std::wstring result;
    if (HANDLE process = OpenProcess (PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid))
    {
        wchar_t path[MAX_PATH * 2] {};
        DWORD size = MAX_PATH * 2;
        if (QueryFullProcessImageNameW (process, 0, path, &size))
            result.assign (path, size);
        CloseHandle (process);
    }
    return result;
}

inline std::wstring rtssFolder()
{
    std::wstring result;
    HANDLE list = CreateToolhelp32Snapshot (TH32CS_SNAPPROCESS, 0);
    if (list == INVALID_HANDLE_VALUE)
        return result;
    PROCESSENTRY32W entry {};
    entry.dwSize = sizeof (entry);
    for (BOOL more = Process32FirstW (list, &entry); more && result.empty(); more = Process32NextW (list, &entry))
        if (CompareStringOrdinal (entry.szExeFile, -1, L"RTSS.exe", -1, TRUE) == CSTR_EQUAL)
            result = pathOf (entry.th32ProcessID);
    CloseHandle (list);
    return result.substr (0, result.find_last_of (L"\\/") + 1);
}

// The font the overlay really has: a layout with locked settings brings its own (<FNT=face,height,weight,zoom>);
// otherwise it is the one in RTSS's profile of the game, or in its global profile.
inline Font findFont (const BYTE* memory, DWORD pid)
{
    const DWORD entrySize = number (memory, 20), first = number (memory, 24), count = number (memory, 28);
    for (DWORD i = 0; i < count; ++i)
    {
        const BYTE* slot = memory + first + (size_t) i * entrySize;
        const char* name = (const char*) slot + slotOwner;
        if (*name == 0 || strncmp (name, owner, 256) == 0)
            continue;
        for (const auto& part : { std::pair<DWORD, DWORD> { slotText, slotTextSize }, { slotText2, slotText2Size } })
        {
            if (part.first + part.second > entrySize)
                continue;
            const char* text = (const char*) slot + part.first;
            const std::string content (text, strnlen (text, part.second));
            const size_t start = content.find ("<FNT="), end = start == std::string::npos ? start : content.find ('>', start);
            if (end == std::string::npos)
                continue;
            Font font;
            font.tag = content.substr (start, end - start + 1);
            int height = 0, weight = 0, zoom = 1;
            const size_t comma = font.tag.find (',');
            if (comma != std::string::npos && sscanf (font.tag.c_str() + comma, ",%d,%d,%d", &height, &weight, &zoom) >= 1 && height != 0)
            {
                font.zoom = std::clamp (zoom, 1, 10);
                font.height = (double) std::abs (height) * font.zoom;
                return font;
            }
        }
    }
    static std::wstring folder;
    static ULONGLONG asked = 0;
    if (folder.empty() || GetTickCount64() - asked > 30000)
    {
        folder = rtssFolder();
        asked = GetTickCount64();
    }
    Font font;
    const auto exe = pathOf (pid);
    const std::wstring global = folder + L"Profiles\\Global", own = folder + L"Profiles\\" + exe.substr (exe.find_last_of (L"\\/") + 1) + L".cfg";
    auto value = [&] (const wchar_t* section, const wchar_t* key, int fallback)
    {
        const int common = (int) GetPrivateProfileIntW (section, key, fallback, global.c_str());
        return exe.empty() ? common : (int) GetPrivateProfileIntW (section, key, common, own.c_str());
    };
    font.zoom = std::clamp (value (L"OSD", L"ZoomRatio", 2), 1, 10);
    font.height = std::max (6, std::abs (value (L"Font", L"Height", -9))) * (double) font.zoom;
    return font;
}

// The shared memory, open for as long as one update takes: a restarted RTSS makes a new one.
class Memory
{
public:
    Memory()
    {
        mapping = OpenFileMappingW (FILE_MAP_READ | FILE_MAP_WRITE, FALSE, L"RTSSSharedMemoryV2");
        if (mapping != nullptr)
            data = (BYTE*) MapViewOfFile (mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
        if (data != nullptr && (number (data, 0) != 0x52545353 /* RTSS */ || number (data, 4) < 0x0002000e
                                || number (data, 20) < slotBuffer + slotBufferSize))
        {
            UnmapViewOfFile (data);
            data = nullptr;
        }
    }
    ~Memory()
    {
        if (data != nullptr) UnmapViewOfFile (data);
        if (mapping != nullptr) CloseHandle (mapping);
    }
    Memory (const Memory&) = delete;
    Memory& operator= (const Memory&) = delete;

    // The game's entry in RTSS's list of programs it draws in, or null.
    const BYTE* program (DWORD pid) const
    {
        const DWORD size = number (data, 8), first = number (data, 12), count = number (data, 16);
        for (DWORD i = 0; pid != 0 && i < count; ++i)
        {
            const BYTE* entry = data + first + (size_t) i * size;
            if (number (entry, 0) == pid && (number (entry, appFlags) & 0xffff) != 0)
                return entry;
        }
        return nullptr;
    }

    // A program's slot; the first one is kept for MSI Afterburner. With claim, a free one if it has none yet.
    BYTE* slot (const char* name, bool claim)
    {
        const DWORD size = number (data, 20), first = number (data, 24), count = number (data, 28);
        BYTE* empty = nullptr;
        for (DWORD i = 1; i < count; ++i)
        {
            BYTE* at = data + first + (size_t) i * size;
            if (strncmp ((const char*) at + slotOwner, name, 256) == 0)
                return at;
            if (at[slotOwner] == 0 && empty == nullptr)
                empty = at;
        }
        if (! claim || empty == nullptr)
            return nullptr;
        strcpy ((char*) empty + slotOwner, name);
        return empty;
    }

    // RTSS locks its overlay while a game draws it. Not waited for long (this runs on the window's thread): the next
    // update is 33 ms away. A lock older than 100 ms was left behind by a crashed program.
    bool lock()
    {
        static ULONGLONG since = 0;
        for (int i = 0; i < 200; ++i)
        {
            if ((InterlockedOr ((volatile LONG*) (data + 36), 1) & 1) == 0)
            {
                since = 0;
                return true;
            }
            SwitchToThread();
        }
        const ULONGLONG now = GetTickCount64();
        if (since == 0)
            since = now;
        if (now - since < 100)
            return false;
        since = 0;
        return true;
    }

    void unlockAndRedraw()
    {
        InterlockedExchange ((volatile LONG*) (data + 36), 0);
        InterlockedIncrement ((volatile LONG*) (data + 32));
    }

    BYTE* data = nullptr;

private:
    HANDLE mapping = nullptr;
};

// The "+ Live Meter" layouts of MangoHud-RTSS-Overlays carry an empty layer at 3,7 with the size 7x3 (made by their
// tools/make_live_meter.py): while such a layout is loaded, the meter is wanted in RTSS without a setting here.
inline bool wantsMeter()
{
    static bool wanted = false;
    static ULONGLONG asked = 0;
    const ULONGLONG now = GetTickCount64();
    if (asked != 0 && now - asked < 1000)
        return wanted;
    asked = now;
    wanted = false;
    Memory memory;
    const BYTE* editor = memory.data != nullptr ? memory.slot ("RTSSOverlayEditor", false) : nullptr;
    if (editor == nullptr)
        return wanted;
    const DWORD size = number (memory.data, 20);
    for (const auto& part : { std::pair<DWORD, DWORD> { slotText, slotTextSize }, { slotText2, slotText2Size } })
    {
        if (part.first + part.second > size)
            continue;
        const char* text = (const char*) editor + part.first;
        const std::string content (text, strnlen (text, part.second));
        for (size_t at = content.find ("<P=3,7><L"); at != std::string::npos && ! wanted; at = content.find ("<P=3,7><L", at + 1))
            if (const size_t end = content.find ('>', at + 7); end != std::string::npos)
                wanted = content.compare (end + 1, 7, "<E=7,3>") == 0;
    }
    return wanted;
}

enum class Result { notThere, drawn, retry };

// Draws the meter in the program with this process id. notThere: RTSS does not draw in it (or does not run).
inline Result draw (Meter meter, DWORD pid, int windowWidth, int windowHeight)
{
    Memory memory;
    if (memory.data == nullptr)
        return Result::notThere;
    const BYTE* entry = memory.program (pid);
    if (entry == nullptr)
        return Result::notThere;
    if (const BYTE* other = memory.slot (sidebarOwner, false); other != nullptr && other[slotText] != 0)
        return Result::drawn; // Sidebar's meter is there already: not a second one

    int width = windowWidth, height = windowHeight;
    if (number (memory.data, 4) >= 0x00020014 && number (memory.data, 8) > appResolutionY + 4
        && number (entry, appResolutionX) - 1 < 32767 && number (entry, appResolutionY) - 1 < 32767)
    {
        width = (int) number (entry, appResolutionX);
        height = (int) number (entry, appResolutionY);
    }
    if (width <= 0 || height <= 0)
        return Result::notThere;
    // A full screen game that draws fewer pixels than the screen has is enlarged with everything in it.
    if (windowWidth > 0)
        meter.scale *= std::clamp ((float) width / (float) windowWidth, 0.25f, 4.0f);

    static std::string lastText;
    static int lastBars[8];
    static ULONGLONG lastWrite = 0;
    static Font font;
    static DWORD fontFor = 0;
    static ULONGLONG fontAsked = 0;
    const ULONGLONG now = GetTickCount64();
    if (fontFor != pid || now - fontAsked >= 1000)
    {
        font = findFont (memory.data, pid);
        fontFor = pid;
        fontAsked = now;
    }
    const std::string text = hypertext (meter, font, width, height);
    // Written when something changed, and once a second in any case (RTSS may have started again meanwhile).
    if (text == lastText && memcmp (meter.bars, lastBars, sizeof (lastBars)) == 0 && now - lastWrite < 1000)
        return Result::drawn;
    BYTE* slot = memory.slot (owner, true);
    if (slot == nullptr)
        return Result::notThere; // all slots are taken
    if (! memory.lock())
        return Result::retry;
    for (int i = 0; i < 8; ++i)
    {
        // A bar-style graph over its whole layer (width and height 0), all samples at the present height.
        BYTE* object = slot + slotBuffer + i * objectSize;
        const DWORD head[6] = { 0x47523030 /* GR00 */, objectSize, 0, 0, 0, 8 | 32 /* bar, vertical: from the bottom up */ };
        const float range[2] = { 0.0f, 100.0f };
        memcpy (object, head, sizeof (head));
        memcpy (object + 24, range, sizeof (range));
        memcpy (object + 32, &samples, sizeof (samples));
        float values[samples];
        std::fill (values, values + samples, (float) meter.bars[i]);
        memcpy (object + 36, values, sizeof (values));
    }
    const size_t length = std::min<size_t> (text.size(), slotTextSize - 1);
    memcpy (slot + slotText, text.data(), length);
    memset (slot + slotText + length, 0, slotTextSize - length);
    memory.unlockAndRedraw();
    lastText = text;
    memcpy (lastBars, meter.bars, sizeof (lastBars));
    lastWrite = now;
    return Result::drawn;
}

// Takes the meter out of RTSS's overlay and gives the slot back.
inline void clear()
{
    Memory memory;
    BYTE* slot = memory.data != nullptr ? memory.slot (owner, false) : nullptr;
    if (slot == nullptr)
        return;
    const bool locked = memory.lock();
    memset (slot, 0, slotBuffer + 8 * objectSize);
    if (locked)
        memory.unlockAndRedraw();
}
} // namespace rtss
