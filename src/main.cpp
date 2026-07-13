#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "comdlg32.lib")

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <commctrl.h>
#include <shellapi.h>
#include <winreg.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <gdiplus.h>
#include <commdlg.h>
#include <cctype>
#include <cwctype>
#include <string>
#include <vector>
#include <algorithm>
#include "icons_data.h"
#include "installer.h"

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

// ---- Acrylic backdrop ----
struct AccentPolicy { int accent_state, accent_flags; unsigned int gradient_color; int animation_id; };
struct WindowCompositionAttribData { int attribute; void* data; size_t size_of_data; };
using SetWindowCompositionAttributeFn = BOOL(WINAPI*)(HWND, void*);

static void TryEnableAcrylic(HWND hwnd) {
    auto user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;
    auto fn = reinterpret_cast<SetWindowCompositionAttributeFn>(
        GetProcAddress(user32, "SetWindowCompositionAttribute"));
    if (!fn) return;
    AccentPolicy accent{ 4, 2, 0x96F7F7FA, 0 };
    WindowCompositionAttribData data{ 19, &accent, sizeof(accent) };
    fn(hwnd, &data);
}

static void ApplySystemBackdrop(HWND hwnd) {
    const MARGINS m{ -1,-1,-1,-1 };
    DwmExtendFrameIntoClientArea(hwnd, &m);
    const DWORD corner = 2;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    const DWORD border = 0xFFFFFFFE;
    DwmSetWindowAttribute(hwnd, 34, &border, sizeof(border));
    for (int attr : {38, 1029}) {
        const int v = 3;
        if (SUCCEEDED(DwmSetWindowAttribute(hwnd, attr, &v, sizeof(v)))) return;
    }
    TryEnableAcrylic(hwnd);
}

// ---- Globals ----
static ID2D1Factory*          g_factory  = nullptr;
static ID2D1HwndRenderTarget* g_rt       = nullptr;
static IDWriteFactory*        g_dwrite   = nullptr;
static IDWriteTextFormat*     g_tfTitle  = nullptr;  // app name
static IDWriteTextFormat*     g_tfBtn    = nullptr;  // button text
static UINT  g_dpi  = 96;
static HWND  g_hwnd = nullptr;

static float Scale(float v)    { return v * g_dpi / 96.0f; }
static int   ScaleInt(float v) { return static_cast<int>(Scale(v) + 0.5f); }
static void  Invalidate()      { if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE); }

static const int CELL    = 80;  // logical px per cell
static const int GAP     = 6;
static const int MARGIN  = 10;
static const int TITLE_H = 40;

static int  g_hovered    = -1;
static int  g_scrollY    = 0;
static bool g_closeHov   = false;
static bool g_refreshHov = false;
static bool g_addHov     = false;

// Custom icons loaded at runtime (from custom_icons\ folder)
struct CustomIcon { std::wstring path; ID2D1Bitmap* bmp; };
static std::vector<CustomIcon> g_custom;  // runtime-loaded custom icons
static std::vector<ID2D1Bitmap*> g_bitmaps; // bitmaps for built-in icons (index matches g_ico_resources)

// Magic prefix to prevent manual copy bypass
static const wchar_t* CUSTOM_PREFIX = L"fip_custom_";


// ---- GDI+ custom icon import ----
static ULONG_PTR g_gdiplusToken = 0;

static void GdiplusInit() {
    Gdiplus::GdiplusStartupInput si;
    Gdiplus::GdiplusStartup(&g_gdiplusToken, &si, nullptr);
}
static void GdiplusShutdown() {
    if (g_gdiplusToken) Gdiplus::GdiplusShutdown(g_gdiplusToken);
}

// Get CLSID for encoder by mime type
static bool GetEncoderClsid(const wchar_t* mime, CLSID* clsid) {
    UINT n = 0, sz = 0;
    Gdiplus::GetImageEncodersSize(&n, &sz);
    std::vector<BYTE> buf(sz);
    auto* codecs = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    Gdiplus::GetImageEncoders(n, sz, codecs);
    for (UINT i = 0; i < n; i++) {
        if (wcscmp(codecs[i].MimeType, mime) == 0) { *clsid = codecs[i].Clsid; return true; }
    }
    return false;
}

// Convert image file to square-cropped, multi-size ICO, save to outPath
// Returns true on success
static bool ConvertToIco(const wchar_t* srcPath, const wchar_t* outPath) {
    Gdiplus::Bitmap* src = Gdiplus::Bitmap::FromFile(srcPath);
    if (!src || src->GetLastStatus() != Gdiplus::Ok) { delete src; return false; }

    int sw = (int)src->GetWidth(), sh = (int)src->GetHeight();
    int side = (std::max)(sw, sh);

    // Create square RGBA canvas, center the image
    Gdiplus::Bitmap canvas(side, side, PixelFormat32bppARGB);
    Gdiplus::Graphics g(&canvas);
    g.Clear(Gdiplus::Color(0, 0, 0, 0));
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    int ox = (side - sw) / 2, oy = (side - sh) / 2;
    g.DrawImage(src, ox, oy, sw, sh);
    delete src;

    static const int SIZES[] = {16, 24, 32, 48, 64, 128, 256};
    static const int NSIZE = 7;

    // Build ICO file manually
    // ICO header: ICONDIR + ICONDIRENTRY * N + image data
    struct ICONDIRENTRY { BYTE w, h, colors, reserved; WORD planes, bpp; DWORD size, offset; };
    struct ICONDIR { WORD reserved, type, count; };

    std::vector<std::vector<BYTE>> pngs(NSIZE);
    for (int i = 0; i < NSIZE; i++) {
        int s = SIZES[i];
        Gdiplus::Bitmap resized(s, s, PixelFormat32bppARGB);
        Gdiplus::Graphics gr(&resized);
        gr.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        gr.DrawImage(&canvas, 0, 0, s, s);

        IStream* stream = nullptr;
        CreateStreamOnHGlobal(nullptr, TRUE, &stream);
        CLSID pngClsid;
        GetEncoderClsid(L"image/png", &pngClsid);
        resized.Save(stream, &pngClsid);
        STATSTG stat{};
        stream->Stat(&stat, STATFLAG_NONAME);
        DWORD sz = (DWORD)stat.cbSize.LowPart;
        pngs[i].resize(sz);
        LARGE_INTEGER li{}; stream->Seek(li, STREAM_SEEK_SET, nullptr);
        ULONG read; stream->Read(pngs[i].data(), sz, &read);
        stream->Release();
    }

    // Calculate offsets
    DWORD headerSz = sizeof(ICONDIR) + sizeof(ICONDIRENTRY) * NSIZE;
    std::vector<DWORD> offsets(NSIZE);
    offsets[0] = headerSz;
    for (int i = 1; i < NSIZE; i++) offsets[i] = offsets[i-1] + (DWORD)pngs[i-1].size();

    HANDLE hf = CreateFileW(outPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;
    DWORD written;
    ICONDIR dir{ 0, 1, (WORD)NSIZE };
    WriteFile(hf, &dir, sizeof(dir), &written, nullptr);
    for (int i = 0; i < NSIZE; i++) {
        int s = SIZES[i];
        ICONDIRENTRY e{ (BYTE)(s==256?0:s), (BYTE)(s==256?0:s), 0, 0, 1, 32,
                        (DWORD)pngs[i].size(), offsets[i] };
        WriteFile(hf, &e, sizeof(e), &written, nullptr);
    }
    for (int i = 0; i < NSIZE; i++)
        WriteFile(hf, pngs[i].data(), (DWORD)pngs[i].size(), &written, nullptr);
    CloseHandle(hf);
    return true;
}

// Get custom icons directory (next to exe)
static std::wstring GetCustomDir() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe);
    auto p = dir.rfind(L'\\');
    if (p != std::wstring::npos) dir = dir.substr(0, p+1);
    return dir + L"custom_icons\\";
}

static ID2D1Bitmap* CreateBitmapFromIcoData(const unsigned char* data, unsigned int size); // forward decl

// Load custom icons from custom_icons\ folder (only files with CUSTOM_PREFIX)
static void LoadCustomIcons() {
    std::wstring dir = GetCustomDir();
    CreateDirectoryW(dir.c_str(), nullptr);
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"*.ico").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcsstr(fd.cFileName, CUSTOM_PREFIX) != fd.cFileName) continue;
        g_custom.push_back({ dir + fd.cFileName, nullptr });
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// Ask Explorer to re-query icon/association data without restarting the shell.
static void RefreshShellIcons() {
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSHNOWAIT, nullptr, nullptr);
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
        reinterpret_cast<LPARAM>(L"Shell Icons"),
        SMTO_ABORTIFHUNG | SMTO_NOTIMEOUTIFNOTHUNG, 1000, nullptr);
}

static std::wstring TrimCopy(std::wstring value) {
    size_t first = 0;
    while (first < value.size() && std::iswspace(value[first])) first++;
    size_t last = value.size();
    while (last > first && std::iswspace(value[last - 1])) last--;
    value = value.substr(first, last - first);
    if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
        value = value.substr(1, value.size() - 2);
    return value;
}

static std::wstring StripIconIndexSuffix(std::wstring value) {
    value = TrimCopy(value);
    size_t comma = value.find_last_of(L',');
    if (comma == std::wstring::npos) return value;

    size_t pos = comma + 1;
    while (pos < value.size() && std::iswspace(value[pos])) pos++;
    if (pos < value.size() && value[pos] == L'-') pos++;

    bool hasDigit = false;
    for (; pos < value.size(); pos++) {
        if (!std::iswdigit(value[pos])) return value;
        hasDigit = true;
    }
    return hasDigit ? TrimCopy(value.substr(0, comma)) : value;
}

static std::wstring ExpandAndNormalizePath(std::wstring value) {
    value = StripIconIndexSuffix(value);
    if (!value.empty() && value.front() == L'@')
        value.erase(value.begin());
    if (value.empty()) return value;

    DWORD needed = ExpandEnvironmentStringsW(value.c_str(), nullptr, 0);
    if (needed > 0) {
        std::wstring expanded(needed, L'\0');
        DWORD written = ExpandEnvironmentStringsW(value.c_str(), &expanded[0], needed);
        if (written > 0 && written <= needed) {
            expanded.resize(written - 1);
            value = expanded;
        }
    }

    wchar_t full[MAX_PATH] = {};
    DWORD fullLen = GetFullPathNameW(value.c_str(), MAX_PATH, full, nullptr);
    if (fullLen > 0 && fullLen < MAX_PATH)
        value = full;

    std::replace(value.begin(), value.end(), L'/', L'\\');
    while (value.size() > 3 && value.back() == L'\\')
        value.pop_back();
    return value;
}

static bool IsPathUnderWindowsDirectory(const std::wstring& rawPath) {
    wchar_t winDir[MAX_PATH] = {};
    UINT winLen = GetWindowsDirectoryW(winDir, MAX_PATH);
    if (winLen == 0 || winLen >= MAX_PATH) return false;

    std::wstring path = ExpandAndNormalizePath(rawPath);
    std::wstring root = ExpandAndNormalizePath(winDir);
    if (path.empty() || root.empty()) return false;

    if (_wcsicmp(path.c_str(), root.c_str()) == 0)
        return true;

    if (root.back() != L'\\')
        root += L'\\';
    return _wcsnicmp(path.c_str(), root.c_str(), root.size()) == 0;
}

static bool GetDesktopIniIconReference(const wchar_t* folder, std::wstring& iconPath) {
    iconPath.clear();
    if (!folder || !*folder) return false;

    std::wstring iniPath = std::wstring(folder) + L"\\desktop.ini";
    DWORD iniAttr = GetFileAttributesW(iniPath.c_str());
    if (iniAttr == INVALID_FILE_ATTRIBUTES || (iniAttr & FILE_ATTRIBUTE_DIRECTORY))
        return false;

    wchar_t buffer[MAX_PATH] = {};
    GetPrivateProfileStringW(L".ShellClassInfo", L"IconResource", L"",
        buffer, static_cast<DWORD>(_countof(buffer)), iniPath.c_str());
    if (!buffer[0]) {
        GetPrivateProfileStringW(L".ShellClassInfo", L"IconFile", L"",
            buffer, static_cast<DWORD>(_countof(buffer)), iniPath.c_str());
    }

    if (buffer[0]) {
        iconPath = buffer;
        return true;
    }
    return false;
}

static bool ShouldBlockWindowsManagedFolderIcon(const wchar_t* folder) {
    std::wstring currentIcon;
    if (!GetDesktopIniIconReference(folder, currentIcon))
        return false;
    return IsPathUnderWindowsDirectory(currentIcon);
}

static void ShowWindowsManagedFolderWarning() {
    MessageBoxW(nullptr,
        L"This folder appears to use a Windows-managed system icon. Folder Icon Picker will not overwrite it because restoring that icon reliably is more complex.\n\n"
        L"To change it anyway, manually review or remove the folder's hidden desktop.ini first.",
        L"Folder Icon Picker",
        MB_OK | MB_ICONWARNING);
}

static std::wstring GetDesktopIniPath(const wchar_t* folder) {
    return std::wstring(folder) + L"\\desktop.ini";
}

static bool IsDirectoryPath(const wchar_t* path) {
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

static bool IsIcoFilePath(const wchar_t* path) {
    if (!path || !*path) return false;
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY))
        return false;

    std::wstring value(path);
    return value.size() >= 4 && _wcsicmp(value.c_str() + value.size() - 4, L".ico") == 0;
}

static bool PrivateProfileHasPreservedSettings(const std::wstring& iniPath) {
    wchar_t sections[4096] = {};
    DWORD sectionChars = GetPrivateProfileSectionNamesW(sections,
        static_cast<DWORD>(_countof(sections)), iniPath.c_str());
    if (sectionChars >= _countof(sections) - 2)
        return true;

    for (wchar_t* section = sections; *section; section += wcslen(section) + 1) {
        if (_wcsicmp(section, L".ShellClassInfo") != 0)
            return true;
    }

    wchar_t shellInfo[4096] = {};
    DWORD shellInfoChars = GetPrivateProfileSectionW(L".ShellClassInfo", shellInfo,
        static_cast<DWORD>(_countof(shellInfo)), iniPath.c_str());
    if (shellInfoChars >= _countof(shellInfo) - 2)
        return true;

    for (wchar_t* entry = shellInfo; *entry; entry += wcslen(entry) + 1) {
        std::wstring key(entry);
        size_t eq = key.find(L'=');
        if (eq != std::wstring::npos)
            key = key.substr(0, eq);
        key = TrimCopy(key);

        if (_wcsicmp(key.c_str(), L"IconFile") != 0 &&
            _wcsicmp(key.c_str(), L"IconIndex") != 0 &&
            _wcsicmp(key.c_str(), L"IconResource") != 0) {
            return true;
        }
    }

    return false;
}

static bool DesktopIniHasPreservedSettings(const std::wstring& iniPath) {
    if (PrivateProfileHasPreservedSettings(iniPath))
        return true;

    HANDLE file = CreateFileW(iniPath.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return true;

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) {
        CloseHandle(file);
        return true;
    }
    if (size.QuadPart <= 0) {
        CloseHandle(file);
        return false;
    }
    if (size.QuadPart > 1024 * 1024) {
        CloseHandle(file);
        return true;
    }

    std::vector<unsigned char> bytes(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    BOOL ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok || read != bytes.size())
        return true;

    std::string text;
    text.reserve(bytes.size());
    for (unsigned char b : bytes) {
        if (b != 0)
            text.push_back(static_cast<char>(std::tolower(b)));
    }

    if (text.find('{') != std::string::npos)
        return true;

    static const char* markers[] = {
        "[extshellfolderviews]",
        "[viewstate]",
        "iconarea_image=",
        "iconarea_text=",
        "infotip=",
        "nosharing=",
        "logo="
    };
    for (const char* marker : markers) {
        if (text.find(marker) != std::string::npos)
            return true;
    }
    return false;
}

static void RemoveEmptyShellClassInfoSection(const std::wstring& iniPath) {
    wchar_t section[1024] = {};
    DWORD chars = GetPrivateProfileSectionW(L".ShellClassInfo", section,
        static_cast<DWORD>(_countof(section)), iniPath.c_str());
    if (chars == 0)
        WritePrivateProfileStringW(L".ShellClassInfo", nullptr, nullptr, iniPath.c_str());
}

static bool ClearFolderIconFields(const std::wstring& iniPath) {
    bool ok = true;
    ok = WritePrivateProfileStringW(L".ShellClassInfo", L"IconFile", nullptr, iniPath.c_str()) && ok;
    ok = WritePrivateProfileStringW(L".ShellClassInfo", L"IconIndex", nullptr, iniPath.c_str()) && ok;
    ok = WritePrivateProfileStringW(L".ShellClassInfo", L"IconResource", nullptr, iniPath.c_str()) && ok;
    RemoveEmptyShellClassInfoSection(iniPath);
    WritePrivateProfileStringW(nullptr, nullptr, nullptr, iniPath.c_str());
    return ok;
}

static bool SetFolderSystemFlag(const wchar_t* folder, bool enabled) {
    DWORD attr = GetFileAttributesW(folder);
    if (attr == INVALID_FILE_ATTRIBUTES) return false;
    DWORD next = enabled ? (attr | FILE_ATTRIBUTE_SYSTEM) : (attr & ~FILE_ATTRIBUTE_SYSTEM);
    return SetFileAttributesW(folder, next) != FALSE;
}

static bool SetDesktopIniAttributes(const std::wstring& iniPath) {
    return SetFileAttributesW(iniPath.c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM) != FALSE;
}

static bool RestoreFolderIconPreservingDesktopIni(const wchar_t* folder) {
    if (!IsDirectoryPath(folder)) return false;

    std::wstring iniPath = GetDesktopIniPath(folder);
    DWORD iniAttr = GetFileAttributesW(iniPath.c_str());
    if (iniAttr == INVALID_FILE_ATTRIBUTES)
        return SetFolderSystemFlag(folder, false);

    SetFileAttributesW(iniPath.c_str(), FILE_ATTRIBUTE_NORMAL);

    if (DesktopIniHasPreservedSettings(iniPath)) {
        bool ok = ClearFolderIconFields(iniPath);
        ok = SetDesktopIniAttributes(iniPath) && ok;
        return ok;
    }

    bool deleted = DeleteFileW(iniPath.c_str()) != FALSE;
    bool clearedSystem = SetFolderSystemFlag(folder, false);
    return deleted && clearedSystem;
}

static void NotifyFolderIconChanged(const wchar_t* folder) {
    SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATH | SHCNF_FLUSH, folder, nullptr);
    RefreshShellIcons();
}

static bool ClearFolderIcon(const wchar_t* folder) {
    if (!IsDirectoryPath(folder)) return false;
    if (ShouldBlockWindowsManagedFolderIcon(folder)) {
        ShowWindowsManagedFolderWarning();
        return false;
    }

    bool ok = RestoreFolderIconPreservingDesktopIni(folder);
    if (ok) NotifyFolderIconChanged(folder);
    return ok;
}

static bool ApplyFolderIcon(const wchar_t* folder, const wchar_t* icoPath) {
    if (!IsDirectoryPath(folder) || !IsIcoFilePath(icoPath)) return false;
    if (ShouldBlockWindowsManagedFolderIcon(folder)) {
        ShowWindowsManagedFolderWarning();
        return false;
    }

    if (!RestoreFolderIconPreservingDesktopIni(folder))
        return false;

    std::wstring iniPath = GetDesktopIniPath(folder);
    DWORD iniAttr = GetFileAttributesW(iniPath.c_str());
    if (iniAttr != INVALID_FILE_ATTRIBUTES)
        SetFileAttributesW(iniPath.c_str(), FILE_ATTRIBUTE_NORMAL);

    std::wstring iconResource = std::wstring(icoPath) + L",0";
    bool ok = WritePrivateProfileStringW(L".ShellClassInfo", L"IconResource",
        iconResource.c_str(), iniPath.c_str()) != FALSE;
    WritePrivateProfileStringW(nullptr, nullptr, nullptr, iniPath.c_str());

    ok = SetDesktopIniAttributes(iniPath) && ok;
    ok = SetFolderSystemFlag(folder, true) && ok;
    if (ok) NotifyFolderIconChanged(folder);
    return ok;
}

// Manual full refresh: restart Explorer so the shell rebuilds visible icons.
static void RestartExplorer() {
    RefreshShellIcons();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{ sizeof(pe) };
        if (Process32FirstW(snap, &pe)) {
            do {
                if (_wcsicmp(pe.szExeFile, L"explorer.exe") == 0) {
                    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                    if (h) { TerminateProcess(h, 0); CloseHandle(h); }
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
}

// Load 256x256 HICON from in-memory ico bytes, render to D2D bitmap
static ID2D1Bitmap* CreateBitmapFromIcoData(const unsigned char* data, unsigned int size) {
    HICON hicon = nullptr;
    // Write to temp file then load -- simplest reliable path for HICON from memory
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    wchar_t path[MAX_PATH];
    static int s_idx = 0;
    wsprintfW(path, L"%s__fip_%d.ico", tmp, s_idx++);
    HANDLE hf = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        DWORD written;
        WriteFile(hf, data, size, &written, nullptr);
        CloseHandle(hf);
        hicon = static_cast<HICON>(LoadImageW(nullptr, path, IMAGE_ICON, 256, 256, LR_LOADFROMFILE));
        if (!hicon)
            hicon = static_cast<HICON>(LoadImageW(nullptr, path, IMAGE_ICON, 64, 64, LR_LOADFROMFILE));
        DeleteFileW(path);
    }
    if (!hicon) return nullptr;

    // Render HICON to DIB
    HDC hdc = GetDC(nullptr);
    HDC memDC = CreateCompatibleDC(hdc);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = 256;
    bi.bmiHeader.biHeight      = -256;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) { DeleteDC(memDC); ReleaseDC(nullptr, hdc); DestroyIcon(hicon); return nullptr; }

    HBITMAP old = static_cast<HBITMAP>(SelectObject(memDC, bmp));
    // transparent background
    memset(bits, 0, 256*256*4);
    DrawIconEx(memDC, 0, 0, hicon, 256, 256, 0, nullptr, DI_NORMAL);
    SelectObject(memDC, old);
    DeleteDC(memDC);
    ReleaseDC(nullptr, hdc);
    DestroyIcon(hicon);

    // Get pixels -- alpha channel is preserved by DrawIconEx on zeroed buffer
    HDC hdc2 = GetDC(nullptr);
    std::vector<UINT32> pixels(256*256);
    GetDIBits(hdc2, bmp, 0, 256, pixels.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, hdc2);
    DeleteObject(bmp);

    // Premultiply alpha for D2D (BGRA layout)
    for (auto& p : pixels) {
        BYTE b2 = p & 0xFF, g2 = (p>>8)&0xFF, r2 = (p>>16)&0xFF, a2 = (p>>24)&0xFF;
        p = (a2<<24) | ((r2*a2/255)<<16) | ((g2*a2/255)<<8) | (b2*a2/255);
    }

    ID2D1Bitmap* d2bmp = nullptr;
    if (g_rt) {
        D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        g_rt->CreateBitmap(D2D1::SizeU(256,256), pixels.data(), 256*4, props, &d2bmp);
    }
    return d2bmp;
}

static D2D1_COLOR_F ToColor(COLORREF c, float a = 1.f) {
    return D2D1::ColorF(GetRValue(c)/255.f, GetGValue(c)/255.f, GetBValue(c)/255.f, a);
}

// 4 buttons evenly spaced in the middle of the title bar
// order: 0=Add, 1=Refresh, 2=RegMenu, 3=Reset
static D2D1_RECT_F BtnRect(int i) {
    RECT rc; GetClientRect(g_hwnd, &rc);
    float titleLeft = Scale(130.f);
    float titleRight = (float)rc.right - Scale(44.f);
    float h = Scale(24.f), cy = Scale((float)TITLE_H) * 0.5f;
    float avail = titleRight - titleLeft;
    float gap = Scale(6.f);
    float w = (avail - gap * 3) / 4.f;
    float x = titleLeft + i * (w + gap);
    return D2D1::RectF(x, cy - h*0.5f, x + w, cy + h*0.5f);
}

static D2D1_RECT_F RefreshRect() { return BtnRect(1); }
static bool HitRefresh(int mx, int my) {
    auto r = RefreshRect();
    return mx >= r.left && mx <= r.right && my >= r.top && my <= r.bottom;
}

static void DrawRefreshButton() {
    auto cr = RefreshRect();
    float r = Scale(5.f);
    ID2D1SolidColorBrush* bg = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(255,255,255), g_refreshHov ? 0.35f : 0.18f), &bg);
    g_rt->FillRoundedRectangle(D2D1::RoundedRect(cr, r, r), bg);
    bg->Release();
    ID2D1SolidColorBrush* brd = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(180,190,210), 0.4f), &brd);
    g_rt->DrawRoundedRectangle(D2D1::RoundedRect(cr, r, r), brd, Scale(0.75f));
    brd->Release();
    if (g_tfBtn) {
        ID2D1SolidColorBrush* tc = nullptr;
        g_rt->CreateSolidColorBrush(ToColor(RGB(40,50,70), 0.85f), &tc);
        g_rt->DrawTextW(L"Restart Explorer", 16, g_tfBtn, cr, tc,
            D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE_NATURAL);
        tc->Release();
    }
}

static void DrawTitleBar() {
    if (!g_tfTitle) return;
    float cy = Scale((float)TITLE_H) * 0.5f;
    float pad = Scale(12.f), th = Scale(14.f);
    D2D1_RECT_F tr = D2D1::RectF(pad, cy - th*0.5f, Scale(200.f), cy + th*0.5f);
    ID2D1SolidColorBrush* tc = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(40,50,70), 0.7f), &tc);
    g_rt->DrawTextW(L"Folder Icon Picker", 18, g_tfTitle, tr, tc,
        D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE_NATURAL);
    tc->Release();
}

static bool g_resetHov = false;
static bool g_regHov   = false;
static bool g_menuRegistered = false;

static int g_activeIdx = -1;
static int g_ctxTarget = -1; // index of icon being right-clicked
static HWND g_ctxMenu = nullptr;

static std::wstring GetAppliedDatPath() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    auto pos = p.rfind(L'\\');
    if (pos != std::wstring::npos) p = p.substr(0, pos + 1);
    return p + L"applied.dat";
}

static std::wstring GetAppliedIconPath() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    auto pos = p.rfind(L'\\');
    if (pos != std::wstring::npos) p = p.substr(0, pos + 1);
    return p + L"applied_icon.ico";
}

static bool IsShellIconsKey(const wchar_t* path) {
    return path && _wcsicmp(path, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Icons") == 0;
}

static bool IsProtectedShellIconValue(const wchar_t* name) {
    return name && wcscmp(name, L"29") == 0;
}

static void DeleteRegValue(HKEY hive, const wchar_t* path, const wchar_t* name) {
    HKEY key;
    if (RegOpenKeyExW(hive, path, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, name);
        RegCloseKey(key);
    }
}

static void RemoveAllShellIconOverrides() {
    const wchar_t* shellIcons = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Icons";
    HKEY hives[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
    for (HKEY hive : hives) {
        DeleteRegValue(hive, shellIcons, L"3");
        DeleteRegValue(hive, shellIcons, L"4");
        DeleteRegValue(hive, shellIcons, L"29");
    }

    wchar_t tmp[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tmp)) {
        DeleteFileW((std::wstring(tmp) + L"FolderIconPicker_apply.ico").c_str());
    }
}

static void RemoveShortcutOverlayOverride() {
    const wchar_t* shellIcons = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Icons";
    HKEY hives[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
    for (HKEY hive : hives)
        DeleteRegValue(hive, shellIcons, L"29");

    wchar_t tmp[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tmp)) {
        DeleteFileW((std::wstring(tmp) + L"FolderIconPicker_apply.ico").c_str());
    }
}

static void SaveApplied(int idx) {
    g_activeIdx = idx;
    auto path = GetAppliedDatPath();
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return;
    wchar_t buf[16]; wsprintfW(buf, L"%d", idx);
    DWORD w; WriteFile(hf, buf, (DWORD)(wcslen(buf) * sizeof(wchar_t)), &w, nullptr);
    CloseHandle(hf);
}

static void LoadApplied() {
    auto path = GetAppliedDatPath();
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return;
    wchar_t buf[16] = {};
    DWORD r; ReadFile(hf, buf, sizeof(buf) - sizeof(wchar_t), &r, nullptr);
    CloseHandle(hf);
    g_activeIdx = _wtoi(buf);
}

// Read current applied icon path from registry, then match to grid index
static void RefreshActiveIdx() {
    wchar_t val[MAX_PATH] = {};
    DWORD sz = sizeof(val); DWORD type = 0;
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\Folder\\DefaultIcon",
            0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
        RegQueryValueExW(key, L"", nullptr, &type, (LPBYTE)val, &sz);
        RegCloseKey(key);
    }
    // Strip ,0 suffix
    std::wstring applied(val);
    if (applied.size() > 2 && applied.substr(applied.size()-2) == L",0")
        applied = applied.substr(0, applied.size()-2);

    if (applied.empty() || applied.find(L"shell32") != std::wstring::npos) {
        SaveApplied(-1); return;
    }

    // Check custom icons
    for (int j = 0; j < (int)g_custom.size(); j++) {
        if (_wcsicmp(g_custom[j].path.c_str(), applied.c_str()) == 0) {
            SaveApplied(g_ico_count + j); return;
        }
    }

    // Check built-in applied icon path. Keep the legacy temp path for older builds.
    std::wstring builtinPath = GetAppliedIconPath();
    if (_wcsicmp(applied.c_str(), builtinPath.c_str()) == 0) {
        if (g_activeIdx >= 0 && g_activeIdx < g_ico_count) return;
    }
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring legacyBuiltinPath = std::wstring(tmp) + L"FolderIconPicker_apply.ico";
    if (_wcsicmp(applied.c_str(), legacyBuiltinPath.c_str()) == 0) {
        if (g_activeIdx >= 0 && g_activeIdx < g_ico_count) return;
    }
    SaveApplied(-1);
}

// Reset default: delete registry keys so Windows uses built-in folder/shortcut icons.
static bool SetReg(HKEY hive, const wchar_t* path, const wchar_t* name, const wchar_t* val); // forward decl
static bool ApplyGlobalIconPath(const std::wstring& iconPath); // forward decl

static void ResetDefault() {
    RemoveAllShellIconOverrides();
    SetReg(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\Directory\\DefaultIcon", L"",
           L"%SystemRoot%\\system32\\shell32.dll,3");
    SetReg(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\Folder\\DefaultIcon", L"",
           L"%SystemRoot%\\system32\\shell32.dll,3");
    RefreshShellIcons();
}

static D2D1_RECT_F ResetRect() { return BtnRect(3); }
static bool HitReset(int mx, int my) {
    auto r = ResetRect();
    return mx >= r.left && mx <= r.right && my >= r.top && my <= r.bottom;
}
static void DrawResetButton() {
    auto cr = ResetRect();
    float r = Scale(5.f);
    ID2D1SolidColorBrush* bg = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(255,255,255), g_resetHov ? 0.35f : 0.18f), &bg);
    g_rt->FillRoundedRectangle(D2D1::RoundedRect(cr, r, r), bg);
    bg->Release();
    ID2D1SolidColorBrush* brd = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(180,190,210), 0.4f), &brd);
    g_rt->DrawRoundedRectangle(D2D1::RoundedRect(cr, r, r), brd, Scale(0.75f));
    brd->Release();
    if (g_tfBtn) {
        ID2D1SolidColorBrush* tc = nullptr;
        g_rt->CreateSolidColorBrush(ToColor(RGB(40,50,70), 0.85f), &tc);
        g_rt->DrawTextW(L"Reset Default", 13, g_tfBtn, cr, tc,
            D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE_NATURAL);
        tc->Release();
    }
}

// RegMenu button: right of reset button
static D2D1_RECT_F RegMenuRect() { return BtnRect(2); }
static bool HitRegMenu(int mx, int my) {
    auto r = RegMenuRect();
    return mx >= r.left && mx <= r.right && my >= r.top && my <= r.bottom;
}
static void RefreshMenuRegistered() {
    g_menuRegistered = IsContextMenuRegistered();
}
static void DrawRegMenuButton() {
    auto cr = RegMenuRect();
    float r = Scale(5.f);
    ID2D1SolidColorBrush* bg = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(255,255,255), g_regHov ? 0.35f : 0.18f), &bg);
    g_rt->FillRoundedRectangle(D2D1::RoundedRect(cr, r, r), bg);
    bg->Release();
    ID2D1SolidColorBrush* brd = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(180,190,210), 0.4f), &brd);
    g_rt->DrawRoundedRectangle(D2D1::RoundedRect(cr, r, r), brd, Scale(0.75f));
    brd->Release();
    if (g_tfBtn) {
        ID2D1SolidColorBrush* tc = nullptr;
        g_rt->CreateSolidColorBrush(ToColor(RGB(40,50,70), 0.85f), &tc);
        const wchar_t* text = g_menuRegistered ? L"Uninstall Menu" : L"Install Menu";
        g_rt->DrawTextW(text, (UINT32)wcslen(text), g_tfBtn, cr, tc,
            D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE_NATURAL);
        tc->Release();
    }
}

// Add button: left of refresh button
static D2D1_RECT_F AddRect() { return BtnRect(0); }
static bool HitAdd(int mx, int my) {
    auto r = AddRect();
    return mx >= r.left && mx <= r.right && my >= r.top && my <= r.bottom;
}
static void DrawAddButton() {
    auto cr = AddRect();
    float r = Scale(5.f);
    ID2D1SolidColorBrush* bg = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(255,255,255), g_addHov ? 0.35f : 0.18f), &bg);
    g_rt->FillRoundedRectangle(D2D1::RoundedRect(cr, r, r), bg);
    bg->Release();
    ID2D1SolidColorBrush* brd = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(180,190,210), 0.4f), &brd);
    g_rt->DrawRoundedRectangle(D2D1::RoundedRect(cr, r, r), brd, Scale(0.75f));
    brd->Release();
    if (g_tfBtn) {
        ID2D1SolidColorBrush* tc = nullptr;
        g_rt->CreateSolidColorBrush(ToColor(RGB(40,50,70), 0.85f), &tc);
        g_rt->DrawTextW(L"+ Add Icon", 10, g_tfBtn, cr, tc,
            D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE_NATURAL);
        tc->Release();
    }
}

// Open file dialog, convert to ico, add to custom list
static void DoAddIcon() {
    wchar_t buf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = g_hwnd;
    ofn.lpstrFilter = L"Image Files\0*.png;*.jpg;*.jpeg;*.ico\0";
    ofn.lpstrFile   = buf;
    ofn.nMaxFile    = MAX_PATH;
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return;

    std::wstring dir = GetCustomDir();
    CreateDirectoryW(dir.c_str(), nullptr);

    // Generate unique filename with magic prefix
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t fname[MAX_PATH];
    wsprintfW(fname, L"%s%04d%02d%02d%02d%02d%02d.ico",
        CUSTOM_PREFIX, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring outPath = dir + fname;

    if (!ConvertToIco(buf, outPath.c_str())) {
        wchar_t msg[512];
        wsprintfW(msg, L"Failed to convert:\n%s", buf);
        MessageBoxW(g_hwnd, msg, L"Error", MB_OK | MB_ICONERROR);
        return;
    }

    // Load and add to g_custom
    HANDLE hf = CreateFileW(outPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return;
    DWORD sz = GetFileSize(hf, nullptr);
    std::vector<BYTE> data(sz);
    DWORD rd; ReadFile(hf, data.data(), sz, &rd, nullptr);
    CloseHandle(hf);
    ID2D1Bitmap* bmp = CreateBitmapFromIcoData(data.data(), sz);
    if (bmp) {
        g_custom.push_back({ outPath, bmp });
        Invalidate();
    }
}
static D2D1_RECT_F CloseRect() {
    RECT rc; GetClientRect(g_hwnd, &rc);
    float m = Scale(6.f), sz = Scale(28.f);
    float r = (float)rc.right;
    float cy = Scale((float)TITLE_H) * 0.5f;
    return D2D1::RectF(r - m - sz, cy - sz*0.5f, r - m, cy + sz*0.5f);
}

static bool HitClose(int mx, int my) {
    auto cr = CloseRect();
    return mx >= cr.left && mx <= cr.right && my >= cr.top && my <= cr.bottom;
}

static void DrawCloseButton() {
    auto cr = CloseRect();
    float r = Scale(6.f);
    // background
    float alpha = g_closeHov ? 0.18f : 0.0f;
    if (g_closeHov) {
        ID2D1SolidColorBrush* bg = nullptr;
        g_rt->CreateSolidColorBrush(ToColor(RGB(220,60,60), alpha), &bg);
        g_rt->FillRoundedRectangle(D2D1::RoundedRect(cr, r, r), bg);
        bg->Release();
    }
    // border
    ID2D1SolidColorBrush* brd = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(180,180,190), g_closeHov ? 0.5f : 0.3f), &brd);
    g_rt->DrawRoundedRectangle(D2D1::RoundedRect(cr, r, r), brd, Scale(1.f));
    brd->Release();
    // X mark
    float pad = Scale(8.f);
    ID2D1SolidColorBrush* xb = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(80,80,90), g_closeHov ? 0.9f : 0.55f), &xb);
    g_rt->DrawLine(D2D1::Point2F(cr.left+pad, cr.top+pad),
                   D2D1::Point2F(cr.right-pad, cr.bottom-pad), xb, Scale(1.5f));
    g_rt->DrawLine(D2D1::Point2F(cr.right-pad, cr.top+pad),
                   D2D1::Point2F(cr.left+pad, cr.bottom-pad), xb, Scale(1.5f));
    xb->Release();
}

static bool EnsureRT() {
    if (g_rt) return true;
    if (!g_factory) return false;
    RECT rc{}; GetClientRect(g_hwnd, &rc);
    D2D1_SIZE_U sz = D2D1::SizeU(
        static_cast<UINT>((std::max)(1L, rc.right - rc.left)),
        static_cast<UINT>((std::max)(1L, rc.bottom - rc.top)));
    HRESULT hr = g_factory->CreateHwndRenderTarget(
        D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_UNKNOWN, D2D1_ALPHA_MODE_PREMULTIPLIED)),
        D2D1::HwndRenderTargetProperties(g_hwnd, sz), &g_rt);
    if (FAILED(hr)) return false;
    g_rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    return true;
}

static void EnsureBitmaps() {
    if ((int)g_bitmaps.size() != g_ico_count) {
        g_bitmaps.resize(g_ico_count, nullptr);
        for (int i = 0; i < g_ico_count; i++)
            if (!g_bitmaps[i])
                g_bitmaps[i] = CreateBitmapFromIcoData(g_ico_resources[i].data, g_ico_resources[i].size);
    }
    // Create bitmaps for custom icons that don't have one yet
    for (auto& c : g_custom) {
        if (c.bmp) continue;
        HANDLE hf = CreateFileW(c.path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (hf == INVALID_HANDLE_VALUE) continue;
        DWORD sz = GetFileSize(hf, nullptr);
        std::vector<BYTE> data(sz);
        DWORD rd; ReadFile(hf, data.data(), sz, &rd, nullptr);
        CloseHandle(hf);
        c.bmp = CreateBitmapFromIcoData(data.data(), sz);
    }
}

static void DrawCell(int x, int y, int size, int idx) {
    float fx = (float)x, fy = (float)y, fs = (float)size;
    float r = Scale(10.f);
    bool hov = (idx == g_hovered);

    // soft shadow layers
    static const float sh_ex[] = {6,4,2,1};
    static const float sh_al[] = {0.010f,0.018f,0.028f,0.038f};
    for (int i = 0; i < 4; i++) {
        float e = Scale(sh_ex[i]);
        ID2D1SolidColorBrush* b = nullptr;
        g_rt->CreateSolidColorBrush(ToColor(RGB(15,23,42), sh_al[i]), &b);
        g_rt->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(fx-e, fy-e*0.5f, fx+fs+e, fy+fs+e), r+e, r+e), b);
        b->Release();
    }

    // card
    bool active = (idx == g_activeIdx);
    ID2D1SolidColorBrush* fill = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(255,255,255), hov ? 0.45f : 0.25f), &fill);
    auto rr = D2D1::RoundedRect(D2D1::RectF(fx, fy, fx+fs, fy+fs), r, r);
    g_rt->FillRoundedRectangle(rr, fill);
    fill->Release();

    // icon
    if (idx < (int)g_bitmaps.size() && g_bitmaps[idx]) {
        float pad = Scale(8.f);
        g_rt->DrawBitmap(g_bitmaps[idx],
            D2D1::RectF(fx+pad, fy+pad, fx+fs-pad, fy+fs-pad),
            1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }

    // active: green dot top-left
    if (active) {
        float dr = Scale(5.f), dm = Scale(5.f);
        D2D1_ELLIPSE dot = D2D1::Ellipse(D2D1::Point2F(fx+dm+dr, fy+dm+dr), dr, dr);
        ID2D1SolidColorBrush* gb = nullptr;
        g_rt->CreateSolidColorBrush(ToColor(RGB(52,199,89), 1.f), &gb);
        g_rt->FillEllipse(dot, gb); gb->Release();
        // white ring
        g_rt->CreateSolidColorBrush(ToColor(RGB(255,255,255), 0.7f), &gb);
        g_rt->DrawEllipse(dot, gb, Scale(1.2f)); gb->Release();
    }

    // hover border
    if (hov) {
        ID2D1SolidColorBrush* brd = nullptr;
        g_rt->CreateSolidColorBrush(ToColor(RGB(100,140,255), 0.65f), &brd);
        g_rt->DrawRoundedRectangle(rr, brd, Scale(1.5f));
        brd->Release();
    }
}

static int GetCols() {
    RECT rc; GetClientRect(g_hwnd, &rc);
    int cell = ScaleInt((float)CELL), gap = ScaleInt((float)GAP), margin = ScaleInt((float)MARGIN);
    return (std::max)(1, (int(rc.right) - 2*margin + gap) / (cell + gap));
}

static int MaxScrollY() {
    RECT rc; GetClientRect(g_hwnd, &rc);
    int cell = ScaleInt((float)CELL), gap = ScaleInt((float)GAP), margin = ScaleInt((float)MARGIN);
    int title_h = ScaleInt((float)TITLE_H);
    int cols = GetCols();
    int total_icons = g_ico_count + (int)g_custom.size();
    int rows = (total_icons + cols - 1) / cols;
    int total = rows * (cell + gap) - gap + 2*margin;
    return (std::max)(0, total - (int(rc.bottom) - title_h));
}

static int HitTest(int mx, int my) {
    RECT rc; GetClientRect(g_hwnd, &rc);
    int cell = ScaleInt((float)CELL), gap = ScaleInt((float)GAP), margin = ScaleInt((float)MARGIN);
    int title_h = ScaleInt((float)TITLE_H);
    int cols = GetCols();
    int sx = margin, sy = title_h + margin - g_scrollY;
    int total_icons = g_ico_count + (int)g_custom.size();
    for (int i = 0; i < total_icons; i++) {
        int x = sx + (i % cols) * (cell + gap);
        int y = sy + (i / cols) * (cell + gap);
        if (mx >= x && mx < x+cell && my >= y && my < y+cell) return i;
    }
    return -1;
}

static void Paint() {
    if (!EnsureRT()) return;
    EnsureBitmaps();
    RECT rc; GetClientRect(g_hwnd, &rc);
    int W = rc.right, H = rc.bottom;
    int cell = ScaleInt((float)CELL), gap = ScaleInt((float)GAP), margin = ScaleInt((float)MARGIN);
    int title_h = ScaleInt((float)TITLE_H);
    int cols = GetCols();
    int sx = margin, sy = title_h + margin - g_scrollY;

    g_rt->BeginDraw();
    g_rt->Clear(ToColor(RGB(245,247,251), 0.15f));

    for (int i = 0; i < g_ico_count; i++) {
        int x = sx + (i % cols) * (cell + gap);
        int y = sy + (i / cols) * (cell + gap);
        if (y + cell < title_h || y > H) continue;
        DrawCell(x, y, cell, i);
    }
    // Draw custom icons after built-ins
    int total_builtin = g_ico_count;
    for (int j = 0; j < (int)g_custom.size(); j++) {
        int i = total_builtin + j;
        int x = sx + (i % cols) * (cell + gap);
        int y = sy + (i / cols) * (cell + gap);
        if (y + cell < title_h || y > H) continue;
        // Draw cell using custom bitmap
        float fx=(float)x, fy=(float)y, fs=(float)cell;
        float r2=Scale(10.f); bool hov=(i==g_hovered);
        static const float sh_ex[]={6,4,2,1}, sh_al[]={0.010f,0.018f,0.028f,0.038f};
        for(int k=0;k<4;k++){float e=Scale(sh_ex[k]);ID2D1SolidColorBrush*b=nullptr;g_rt->CreateSolidColorBrush(ToColor(RGB(15,23,42),sh_al[k]),&b);g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(fx-e,fy-e*0.5f,fx+fs+e,fy+fs+e),r2+e,r2+e),b);b->Release();}
        bool active2=(i==g_activeIdx);
        ID2D1SolidColorBrush*fill=nullptr;g_rt->CreateSolidColorBrush(ToColor(RGB(255,255,255),hov?0.45f:0.25f),&fill);
        auto rr2=D2D1::RoundedRect(D2D1::RectF(fx,fy,fx+fs,fy+fs),r2,r2);
        g_rt->FillRoundedRectangle(rr2,fill);fill->Release();
        if(g_custom[j].bmp){float pad=Scale(8.f);g_rt->DrawBitmap(g_custom[j].bmp,D2D1::RectF(fx+pad,fy+pad,fx+fs-pad,fy+fs-pad),1.f,D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);}
        if(active2){float dr=Scale(5.f),dm=Scale(5.f);D2D1_ELLIPSE dot=D2D1::Ellipse(D2D1::Point2F(fx+dm+dr,fy+dm+dr),dr,dr);ID2D1SolidColorBrush*gb=nullptr;g_rt->CreateSolidColorBrush(ToColor(RGB(52,199,89),1.f),&gb);g_rt->FillEllipse(dot,gb);gb->Release();g_rt->CreateSolidColorBrush(ToColor(RGB(255,255,255),0.7f),&gb);g_rt->DrawEllipse(dot,gb,Scale(1.2f));gb->Release();}
        if(hov){ID2D1SolidColorBrush*brd=nullptr;g_rt->CreateSolidColorBrush(ToColor(RGB(100,140,255),0.65f),&brd);g_rt->DrawRoundedRectangle(rr2,brd,Scale(1.5f));brd->Release();}
    }

    // title bar separator
    ID2D1SolidColorBrush* sep = nullptr;
    g_rt->CreateSolidColorBrush(ToColor(RGB(200,210,230), 0.35f), &sep);
    g_rt->DrawLine(D2D1::Point2F(0.f,(float)title_h),
                   D2D1::Point2F((float)W,(float)title_h), sep, Scale(0.5f));
    sep->Release();

    DrawCloseButton();
    DrawRefreshButton();
    DrawAddButton();
    DrawResetButton();
    DrawRegMenuButton();
    DrawTitleBar();

    HRESULT hr = g_rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        for (auto& b : g_bitmaps) { if (b) { b->Release(); b = nullptr; } }
        for (auto& c : g_custom) { if (c.bmp) { c.bmp->Release(); c.bmp = nullptr; } }
        g_rt->Release(); g_rt = nullptr;
    }
}

// ---- Apply icon (requires admin) ----
static bool SetReg(HKEY hive, const wchar_t* path, const wchar_t* name, const wchar_t* val) {
    if (IsShellIconsKey(path) && IsProtectedShellIconValue(name))
        return false;

    HKEY key;
    if (RegCreateKeyExW(hive, path, 0, nullptr, 0,
            KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    bool ok = RegSetValueExW(key, name, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(val),
        static_cast<DWORD>((wcslen(val)+1)*sizeof(wchar_t))) == ERROR_SUCCESS;
    RegCloseKey(key);
    return ok;
}

static bool ApplyGlobalIconPath(const std::wstring& iconPath) {
    RemoveShortcutOverlayOverride();

    std::wstring value = iconPath + L",0";
    const wchar_t* vp = value.c_str();
    bool ok = SetReg(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\Directory\\DefaultIcon", L"", vp);
    ok = SetReg(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\Folder\\DefaultIcon", L"", vp) && ok;

    const wchar_t* shellIcons = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Icons";
    ok = SetReg(HKEY_LOCAL_MACHINE, shellIcons, L"3", vp) && ok;
    ok = SetReg(HKEY_LOCAL_MACHINE, shellIcons, L"4", vp) && ok;

    if (ok) RefreshShellIcons();
    return ok;
}

static bool ApplyIconData(int idx) {
    const IcoResource& res = g_ico_resources[idx];
    std::wstring path = GetAppliedIconPath();

    HANDLE hf = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;
    DWORD written;
    BOOL wrote = WriteFile(hf, res.data, res.size, &written, nullptr);
    CloseHandle(hf);
    if (!wrote || written != res.size) return false;

    return ApplyGlobalIconPath(path);
}

static bool IsAdmin() {
    BOOL admin = FALSE;
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        TOKEN_ELEVATION elev{};
        DWORD sz = sizeof(elev);
        if (GetTokenInformation(token, TokenElevation, &elev, sz, &sz))
            admin = elev.TokenIsElevated;
        CloseHandle(token);
    }
    return admin != FALSE;
}

// ---- Context menu popup ----
static void DoDeleteIcon(int hit) {
    if (hit < g_ico_count || hit - g_ico_count >= (int)g_custom.size()) return;
    int ci = hit - g_ico_count;
    if (g_custom[ci].bmp) { g_custom[ci].bmp->Release(); g_custom[ci].bmp = nullptr; }
    DeleteFileW(g_custom[ci].path.c_str());
    g_custom.erase(g_custom.begin() + ci);
    if (g_activeIdx == hit) {
        if (!IsAdmin()) {
            wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
            SHELLEXECUTEINFOW sei{}; sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_NOCLOSEPROCESS;
            sei.lpVerb = L"runas";
            sei.lpFile = exe;
            sei.lpParameters = L"reset";
            sei.nShow = SW_HIDE;
            if (ShellExecuteExW(&sei) && sei.hProcess) {
                WaitForSingleObject(sei.hProcess, 10000);
                CloseHandle(sei.hProcess);
            }
        } else {
            ResetDefault();
        }
        SaveApplied(-1);
    }
    else if (g_activeIdx > hit) SaveApplied(g_activeIdx - 1);
    Invalidate();
}

static LRESULT CALLBACK CtxMenuProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    static bool s_hov = false;
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        Gdiplus::Graphics g(hdc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
        int W = rc.right, H = rc.bottom, r = 12;
        Gdiplus::GraphicsPath path;
        path.AddArc(0, 0, r, r, 180, 90);
        path.AddArc(W-r, 0, r, r, 270, 90);
        path.AddArc(W-r, H-r, r, r, 0, 90);
        path.AddArc(0, H-r, r, r, 90, 90);
        path.CloseFigure();
        Gdiplus::Color bgCol(s_hov ? Gdiplus::Color(220,60,60) : Gdiplus::Color(245,245,248));
        Gdiplus::SolidBrush bgBrush(bgCol);
        g.FillPath(&bgBrush, &path);
        Gdiplus::Color bdCol(s_hov ? Gdiplus::Color(200,50,50) : Gdiplus::Color(200,200,210));
        Gdiplus::Pen pen(bdCol, 1.0f);
        g.DrawPath(&pen, &path);
        // text
        Gdiplus::Font font(L"Segoe UI", 9.0f);
        Gdiplus::SolidBrush tc(s_hov ? Gdiplus::Color(255,255,255) : Gdiplus::Color(50,50,60));
        Gdiplus::StringFormat sf;
        sf.SetAlignment(Gdiplus::StringAlignmentCenter);
        sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        Gdiplus::RectF rf(0, 0, (float)W, (float)H);
        g.DrawString(L"Delete", 6, &font, rf, &sf, &tc);
        EndPaint(hwnd, &ps); return 0;
    }
    case WM_MOUSEMOVE: {
        bool h = true;
        if (h != s_hov) { s_hov = h; InvalidateRect(hwnd, nullptr, FALSE); }
        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        s_hov = false; InvalidateRect(hwnd, nullptr, FALSE); return 0;
    case WM_LBUTTONUP:
        DestroyWindow(hwnd);
        DoDeleteIcon(g_ctxTarget);
        return 0;
    case WM_KILLFOCUS:
        DestroyWindow(hwnd); return 0;
    case WM_DESTROY:
        g_ctxMenu = nullptr; return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK ToastProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        Gdiplus::Graphics g(hdc);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
        // text
        Gdiplus::Font font(L"Segoe UI", 10.0f);
        Gdiplus::SolidBrush tc(Gdiplus::Color(200, 30, 40, 60));
        Gdiplus::StringFormat sf;
        sf.SetAlignment(Gdiplus::StringAlignmentCenter);
        sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        Gdiplus::RectF rf(0, 0, (float)rc.right, (float)rc.bottom);
        wchar_t* text = (wchar_t*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (text) g.DrawString(text, -1, &font, rf, &sf, &tc);
        EndPaint(hwnd, &ps); return 0;
    }
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
        DestroyWindow(hwnd); return 0;
    case WM_TIMER:
        DestroyWindow(hwnd); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void ShowToast(const wchar_t* text) {
    static bool registered = false;
    HINSTANCE inst = (HINSTANCE)GetWindowLongPtrW(g_hwnd, GWLP_HINSTANCE);
    if (!registered) {
        WNDCLASSEXW wc{}; wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = ToastProc; wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = L"FipToast";
        RegisterClassExW(&wc); registered = true;
    }
    // measure text
    HDC hdc = GetDC(nullptr);
    HFONT font = CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    HFONT old = (HFONT)SelectObject(hdc, font);
    SIZE sz{}; GetTextExtentPoint32W(hdc, text, (int)wcslen(text), &sz);
    SelectObject(hdc, old); DeleteObject(font); ReleaseDC(nullptr, hdc);

    int W = sz.cx + ScaleInt(24.f), H = sz.cy + ScaleInt(14.f);
    // center below title bar
    RECT wr; GetWindowRect(g_hwnd, &wr);
    int x = wr.left + (wr.right - wr.left - W) / 2;
    int y = wr.top + ScaleInt((float)TITLE_H) + ScaleInt(6.f);

    HWND hw = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"FipToast", nullptr, WS_POPUP,
        x, y, W, H, g_hwnd, nullptr, inst, nullptr);
    SetWindowLongPtrW(hw, GWLP_USERDATA, (LONG_PTR)text);
    ApplySystemBackdrop(hw);
    SetWindowRgn(hw, CreateRoundRectRgn(0, 0, W+1, H+1, 8, 8), TRUE);
    ShowWindow(hw, SW_SHOWNOACTIVATE);
    SetTimer(hw, 1, 2000, nullptr);
}

static void ShowCtxMenu(HINSTANCE inst, int screenX, int screenY, int hit) {
    if (g_ctxMenu) { DestroyWindow(g_ctxMenu); g_ctxMenu = nullptr; }
    g_ctxTarget = hit;
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{}; wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = CtxMenuProc; wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = L"FipCtxMenu";
        RegisterClassExW(&wc); registered = true;
    }
    // Measure text width
    HDC hdc = GetDC(nullptr);
    HFONT font = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    HFONT old = (HFONT)SelectObject(hdc, font);
    SIZE sz{}; GetTextExtentPoint32W(hdc, L"Delete", 6, &sz);
    SelectObject(hdc, old); DeleteObject(font); ReleaseDC(nullptr, hdc);
    int W = sz.cx + 20, H = sz.cy + 10;
    g_ctxMenu = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        L"FipCtxMenu", nullptr, WS_POPUP,
        screenX, screenY, W, H, g_hwnd, nullptr, inst, nullptr);
    ShowWindow(g_ctxMenu, SW_SHOWNOACTIVATE);
    SetWindowRgn(g_ctxMenu, CreateRoundRectRgn(0, 0, W+1, H+1, 12, 12), TRUE);
    SetForegroundWindow(g_ctxMenu);
    SetFocus(g_ctxMenu);
}

// ---- Window proc ----
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NCCALCSIZE:
        if (wp == TRUE) return 0;
        break;
    case WM_CREATE:
        return 0;
    case WM_NCHITTEST: {
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &pt);
        if (HitClose(pt.x, pt.y) || HitRefresh(pt.x, pt.y) ||
            HitAdd(pt.x, pt.y)   || HitReset(pt.x, pt.y)  || HitRegMenu(pt.x, pt.y))
            return HTCLIENT;
        if (pt.y >= 0 && pt.y < ScaleInt((float)TITLE_H))
            return HTCAPTION;
        return HTCLIENT;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        Paint();
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SIZE:
        if (g_rt) g_rt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
        Invalidate();
        return 0;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        const RECT* r = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right-r->left, r->bottom-r->top,
                     SWP_NOACTIVATE|SWP_NOZORDER);
        if (g_rt) { g_rt->Release(); g_rt = nullptr; }
        for (auto& b : g_bitmaps) { if (b) { b->Release(); b = nullptr; } }
        for (auto& c : g_custom) { if (c.bmp) { c.bmp->Release(); c.bmp = nullptr; } }
        Invalidate();
        return 0;
    }
    case WM_DWMCOMPOSITIONCHANGED:
        ApplySystemBackdrop(hwnd);
        Invalidate();
        return 0;
    case WM_MOUSEWHEEL: {
        g_scrollY -= GET_WHEEL_DELTA_WPARAM(wp) / 2;
        g_scrollY = (std::max)(0, (std::min)(g_scrollY, MaxScrollY()));
        Invalidate();
        return 0;
    }
    case WM_MOUSEMOVE: {
        int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
        int hit = HitTest(mx, my);
        bool chov = HitClose(mx, my), rhov = HitRefresh(mx, my);
        bool ahov = HitAdd(mx, my),   rshov = HitReset(mx, my);
        bool reghov = HitRegMenu(mx, my);
        if (hit!=g_hovered||chov!=g_closeHov||rhov!=g_refreshHov||ahov!=g_addHov||rshov!=g_resetHov||reghov!=g_regHov) {
            g_hovered=hit; g_closeHov=chov; g_refreshHov=rhov; g_addHov=ahov; g_resetHov=rshov; g_regHov=reghov;
            Invalidate();
        }
        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_hovered=-1; g_closeHov=false; g_refreshHov=false; g_addHov=false; g_resetHov=false; g_regHov=false;
        Invalidate();
        return 0;
    case WM_LBUTTONUP: {
        int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
        if (HitClose(mx, my))   { DestroyWindow(hwnd); return 0; }
        if (HitRefresh(mx, my)) { RestartExplorer(); RefreshActiveIdx(); Invalidate(); return 0; }
        if (HitAdd(mx, my))     { DoAddIcon(); return 0; }
        if (HitReset(mx, my))   {
            if (!IsAdmin()) {
                wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
                ShellExecuteW(nullptr, L"runas", exe, L"reset", nullptr, SW_SHOWNORMAL);
                PostQuitMessage(0);
            } else { ResetDefault(); SaveApplied(-1); Invalidate(); }
            return 0;
        }
        if (HitRegMenu(mx, my)) {
            if (!IsAdmin()) {
                wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
                SHELLEXECUTEINFOW sei{}; sei.cbSize = sizeof(sei);
                sei.fMask = SEE_MASK_NOCLOSEPROCESS;
                sei.lpVerb = L"runas";
                sei.lpFile = exe;
                sei.lpParameters = g_menuRegistered ? L"--unregister" : L"--register";
                sei.nShow = SW_HIDE;
                if (ShellExecuteExW(&sei) && sei.hProcess) {
                    WaitForSingleObject(sei.hProcess, 10000);
                    CloseHandle(sei.hProcess);
                }
                RefreshMenuRegistered();
                Invalidate();
            } else {
                if (g_menuRegistered) {
                    UnregisterAll();
                    RefreshMenuRegistered();
                    ShowToast(L"Context menu uninstalled.");
                } else {
                    ShowToast(RegisterAll()
                        ? L"Context menu installed."
                        : L"Context menu installation failed.");
                    RefreshMenuRegistered();
                }
                Invalidate();
            }
            return 0;
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
        int hit = HitTest(mx, my);
        if (hit < 0) return 0;
        if (!IsAdmin()) {
            wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
            std::wstring arg;
            if (hit < g_ico_count) {
                wchar_t buf[16]; wsprintfW(buf, L"%d", hit); arg = buf;
            } else {
                wchar_t ibuf[16]; wsprintfW(ibuf, L"|%d|", hit);
                arg = ibuf + g_custom[hit - g_ico_count].path;
            }
            SHELLEXECUTEINFOW sei{}; sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_NOCLOSEPROCESS;
            sei.lpVerb = L"runas"; sei.lpFile = exe;
            sei.lpParameters = arg.c_str(); sei.nShow = SW_HIDE;
            if (ShellExecuteExW(&sei) && sei.hProcess) {
                WaitForSingleObject(sei.hProcess, 10000);
                CloseHandle(sei.hProcess);
            }
            LoadApplied();
            RefreshActiveIdx();
            Invalidate();
        } else {
            bool applied = false;
            if (hit < g_ico_count) {
                applied = ApplyIconData(hit);
            } else {
                int ci = hit - g_ico_count;
                applied = ApplyGlobalIconPath(g_custom[ci].path);
            }
            if (applied) SaveApplied(hit);
            Invalidate();
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
        int hit = HitTest(mx, my);
        if (hit < g_ico_count) return 0;
        POINT pt{ mx, my }; ClientToScreen(hwnd, &pt);
        ShowCtxMenu((HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE), pt.x, pt.y, hit);
        return 0;
    }
    case WM_QUERYENDSESSION: return 0;
    case WM_ENDSESSION:      return 0;
    case WM_DESTROY:
        if (g_rt)      { g_rt->Release();      g_rt      = nullptr; }
        if (g_factory) { g_factory->Release();  g_factory = nullptr; }
        if (g_tfTitle) { g_tfTitle->Release();  g_tfTitle = nullptr; }
        if (g_tfBtn)   { g_tfBtn->Release();    g_tfBtn   = nullptr; }
        if (g_dwrite)  { g_dwrite->Release();   g_dwrite  = nullptr; }
        for (auto& b : g_bitmaps) if (b) b->Release();
        for (auto& c : g_custom) if (c.bmp) c.bmp->Release();
        GdiplusShutdown();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void EnableDpiAwareness() {
    auto user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        auto fn = reinterpret_cast<BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT)>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (fn) { fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); return; }
    }
    SetProcessDPIAware();
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR cmdline, int show_cmd) {
    EnableDpiAwareness();

    // Admin mode: apply icon by index and exit
    if (cmdline && wcscmp(cmdline, L"reset") == 0) {
        ResetDefault();
        SaveApplied(-1);
        return 0;
    }
    if (cmdline && wcscmp(cmdline, L"--register") == 0) {
        return RegisterAll() ? 0 : 1;
    }
    if (cmdline && wcscmp(cmdline, L"--unregister") == 0) {
        UnregisterAll();
        return 0;
    }
    // --cleardir "<folder>" -- clear folder icon set by right-click menu
    if (cmdline && (wcscmp(cmdline, L"--cleardir") == 0 || wcsncmp(cmdline, L"--cleardir ", 11) == 0)) {
        int argc2; wchar_t** argv2 = CommandLineToArgvW(GetCommandLineW(), &argc2);
        bool ok = false;
        if (argv2 && argc2 == 3) {
            const wchar_t* folder = argv2[2];
            ok = ClearFolderIcon(folder);
        }
        if (argv2) LocalFree(argv2);
        return ok ? 0 : 1;
    }
    // --applydir "<folder>" [<index>|<ico>] -- called from right-click menu
    // index = extract from embedded resource; otherwise use file path
    if (cmdline && (wcscmp(cmdline, L"--applydir") == 0 || wcsncmp(cmdline, L"--applydir ", 11) == 0)) {
        int argc2; wchar_t** argv2 = CommandLineToArgvW(GetCommandLineW(), &argc2);
        bool ok = false;
        if (argv2 && argc2 == 4) {
            const wchar_t* folder = argv2[2];
            const wchar_t* arg3   = argv2[3];
            if (arg3[0] >= L'0' && arg3[0] <= L'9') {
                int idx = _wtoi(arg3);
                if (idx >= 0 && idx < g_ico_count) {
                    const IcoResource& res = g_ico_resources[idx];
                    wchar_t tmpDir[MAX_PATH], tmpPath[MAX_PATH];
                    DWORD len = GetTempPathW(MAX_PATH, tmpDir);
                    if (len > 0 && len < MAX_PATH) {
                        wsprintfW(tmpPath, L"%sfip_%d.ico", tmpDir, idx);
                        HANDLE hf = CreateFileW(tmpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
                        if (hf != INVALID_HANDLE_VALUE) {
                            DWORD written;
                            if (WriteFile(hf, res.data, res.size, &written, nullptr) && written == res.size)
                                ok = ApplyFolderIcon(folder, tmpPath);
                            CloseHandle(hf);
                        }
                    }
                }
            } else {
                ok = ApplyFolderIcon(folder, arg3);
            }
        }
        if (argv2) LocalFree(argv2);
        return ok ? 0 : 1;
    }
    if (cmdline && cmdline[0] >= L'0' && cmdline[0] <= L'9') {
        int idx = _wtoi(cmdline);
        if (idx >= 0 && idx < g_ico_count) {
            const IcoResource& res = g_ico_resources[idx];
            std::wstring path = GetAppliedIconPath();
            HANDLE hf = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            bool wroteIcon = false;
            if (hf != INVALID_HANDLE_VALUE) {
                DWORD written;
                wroteIcon = WriteFile(hf, res.data, res.size, &written, nullptr) && written == res.size;
                CloseHandle(hf);
            }
            if (wroteIcon) {
                if (ApplyGlobalIconPath(path)) {
                    SaveApplied(idx);
                }
            }
        }
        return 0;
    }
    if (cmdline && cmdline[0] == L'|') {
        // format: |idx|path
        const wchar_t* p = cmdline + 1;
        int idx = _wtoi(p);
        const wchar_t* pathStart = wcschr(p, L'|');
        std::wstring path = pathStart ? std::wstring(pathStart + 1) : std::wstring(p);
        if (ApplyGlobalIconPath(path))
            SaveApplied(idx);
        return 0;
    }

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    GdiplusInit();
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_factory);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(&g_dwrite));
    if (g_dwrite) {
        g_dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.f, L"", &g_tfTitle);
        g_dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.f, L"", &g_tfBtn);
        if (g_tfTitle) g_tfTitle->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        if (g_tfBtn)   {
            g_tfBtn->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            g_tfBtn->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = instance;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.hIcon         = LoadIconW(instance, L"IDI_ICON1");
    wc.hIconSm       = LoadIconW(instance, L"IDI_ICON1");
    wc.lpszClassName = L"FolderIconPicker";
    RegisterClassExW(&wc);

    g_dpi = []() -> UINT {
        auto user32 = GetModuleHandleW(L"user32.dll");
        if (user32) {
            auto fn = reinterpret_cast<UINT(WINAPI*)()>(GetProcAddress(user32, "GetDpiForSystem"));
            if (fn) return (std::max)(96u, fn());
        }
        return 96u;
    }();

    // Window size: up to 6 cols, show up to 4 rows
    LoadCustomIcons();
    LoadApplied();
    RefreshMenuRegistered();
    int cell = ScaleInt((float)CELL), gap = ScaleInt((float)GAP), margin = ScaleInt((float)MARGIN);
    int title_h = ScaleInt((float)TITLE_H);
    int cols = (std::min)(6, g_ico_count);
    int W = 2*margin + cols*(cell+gap) - gap;
    int H = title_h + 2*margin + (std::min)(4, (g_ico_count+cols-1)/cols) * (cell+gap) - gap;
    int x = (GetSystemMetrics(SM_CXSCREEN) - W) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - H) / 2;

    g_hwnd = CreateWindowExW(WS_EX_APPWINDOW, L"FolderIconPicker", L"Folder Icon Picker",
        WS_POPUP | WS_SYSMENU, x, y, W, H, nullptr, nullptr, instance, nullptr);

    SetWindowPos(g_hwnd, nullptr, x, y, W, H, SWP_NOZORDER | SWP_FRAMECHANGED);
    ApplySystemBackdrop(g_hwnd);
    ShowWindow(g_hwnd, show_cmd == SW_HIDE ? SW_SHOWNORMAL : show_cmd);
    UpdateWindow(g_hwnd);

    MSG msg{};
    while (true) {
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT && msg.hwnd == nullptr) {
                // Only quit if our window is already destroyed
                if (!IsWindow(g_hwnd)) break;
                continue; // ignore system-broadcast WM_QUIT
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        } else {
            WaitMessage();
        }
    }
    return static_cast<int>(msg.wParam);
}
