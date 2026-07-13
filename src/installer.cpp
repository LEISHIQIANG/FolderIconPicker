#include <windows.h>
#include <shlwapi.h>
#include <string>
#include <vector>
#include <algorithm>
#include <cwctype>
#include "installer.h"

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "advapi32.lib")

static std::wstring GetExeDir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(NULL, path, MAX_PATH);
    PathRemoveFileSpecW(path);
    return path;
}

static std::wstring GetExePath() {
    wchar_t path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return L"";
    return path;
}

static bool SetRegStr(HKEY hKey, const wchar_t* name, const std::wstring& val) {
    return RegSetValueExW(hKey, name, 0, REG_SZ,
        (const BYTE*)val.c_str(), (DWORD)((val.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

static std::wstring MakeCommandId(const std::wstring& name, size_t index) {
    std::wstring id = L"FolderIconPicker.Item";
    wchar_t n[16];
    wsprintfW(n, L"%03u", (unsigned)index);
    id += n;
    id += L"_";
    for (wchar_t ch : name) {
        if (iswalnum(ch) || ch == L'_' || ch == L'-')
            id += ch;
        else
            id += L'_';
    }
    return id;
}

bool RegisterAll() {
    std::wstring exeDir = GetExeDir();
    std::wstring iconsDir = exeDir + L"\\icons\\";
    std::wstring exePath = GetExePath();
    if (exePath.empty()) return false;

    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW((iconsDir + L"*.ico").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        std::wstring msg = L"icons folder not found:\n" + iconsDir;
        MessageBoxW(NULL, msg.c_str(), L"RegisterAll Error", MB_OK | MB_ICONERROR);
        return false;
    }

    struct MenuIcon { std::wstring label; std::wstring path; };
    std::vector<MenuIcon> icons;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring fname = fd.cFileName;
        std::wstring name = fname.substr(0, fname.size() - 4);
        icons.push_back({ name, iconsDir + fname });
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    std::sort(icons.begin(), icons.end(), [](const MenuIcon& a, const MenuIcon& b) {
        return _wcsicmp(a.label.c_str(), b.label.c_str()) < 0;
    });

    std::vector<std::wstring> subCommands;
    for (size_t i = 0; i < icons.size(); i++) {
        const auto& item = icons[i];
        std::wstring commandId = MakeCommandId(item.label, i + 1);
        std::wstring keyPath = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\CommandStore\\shell\\" + commandId;

        HKEY hKey;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, keyPath.c_str(), 0, NULL,
            REG_OPTION_NON_VOLATILE, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, NULL, &hKey, NULL) != ERROR_SUCCESS)
            return false;
        bool ok = SetRegStr(hKey, NULL, item.label);
        ok = SetRegStr(hKey, L"Icon", item.path) && ok;
        RegCloseKey(hKey);
        if (!ok) return false;

        HKEY hCmd;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, (keyPath + L"\\command").c_str(), 0, NULL,
            REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, NULL, &hCmd, NULL) != ERROR_SUCCESS)
            return false;
        std::wstring cmd = L"\"" + exePath + L"\" --applydir \"%1\" \"" + item.path + L"\"";
        ok = SetRegStr(hCmd, NULL, cmd);
        RegCloseKey(hCmd);
        if (!ok) return false;

        subCommands.push_back(commandId);
    }

    // Register fixed "Clear Icon" command
    std::wstring clearKey = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\CommandStore\\shell\\FolderIconPicker.Clear";
    HKEY hClear;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, clearKey.c_str(), 0, NULL,
        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, NULL, &hClear, NULL) != ERROR_SUCCESS)
        return false;
    bool ok = SetRegStr(hClear, NULL, L"Clear");
    RegCloseKey(hClear);
    if (!ok) return false;
    HKEY hClearCmd;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, (clearKey + L"\\command").c_str(), 0, NULL,
        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, NULL, &hClearCmd, NULL) != ERROR_SUCCESS)
        return false;
    ok = SetRegStr(hClearCmd, NULL, L"\"" + exePath + L"\" --cleardir \"%1\"");
    RegCloseKey(hClearCmd);
    if (!ok) return false;

    std::wstring subCmds = L"FolderIconPicker.Clear";
    for (const auto& commandId : subCommands) {
        subCmds += L";" + commandId;
    }

    HKEY hShell;
    if (RegCreateKeyExW(HKEY_CLASSES_ROOT, L"Directory\\shell\\FolderIconPicker", 0, NULL,
        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, NULL, &hShell, NULL) != ERROR_SUCCESS)
        return false;
    ok = SetRegStr(hShell, L"MUIVerb", L"\x66F4\x6539\x6587\x4EF6\x5939\x56FE\x6807");
    ok = SetRegStr(hShell, L"SubCommands", subCmds) && ok;
    RegDeleteValueW(hShell, NULL);
    RegCloseKey(hShell);
    return ok;
}

void UnregisterAll() {
    // Clean up both current and legacy names
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"Directory\\shell\\FolderIconPicker");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"Directory\\shell\\FolderIconChanger");

    HKEY hStore;
    std::wstring storePath = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\CommandStore\\shell";
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, storePath.c_str(), 0, KEY_READ | KEY_WRITE, &hStore) != ERROR_SUCCESS)
        return;

    wchar_t name[256];
    DWORD nameLen;
    std::vector<std::wstring> toDelete;
    for (DWORD i = 0; ; i++) {
        nameLen = 256;
        if (RegEnumKeyExW(hStore, i, name, &nameLen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (wcsncmp(name, L"FolderIconPicker.", 18) == 0 ||
            wcsncmp(name, L"FolderIconChanger.", 18) == 0)
            toDelete.push_back(name);
    }
    for (auto& k : toDelete)
        RegDeleteTreeW(hStore, k.c_str());
    RegCloseKey(hStore);
}

bool IsContextMenuRegistered() {
    HKEY hKey;
    LONG rc = RegOpenKeyExW(HKEY_CLASSES_ROOT, L"Directory\\shell\\FolderIconPicker",
        0, KEY_QUERY_VALUE, &hKey);
    if (rc == ERROR_SUCCESS) { RegCloseKey(hKey); return true; }
    // Also check legacy name
    rc = RegOpenKeyExW(HKEY_CLASSES_ROOT, L"Directory\\shell\\FolderIconChanger",
        0, KEY_QUERY_VALUE, &hKey);
    if (rc == ERROR_SUCCESS) { RegCloseKey(hKey); return true; }
    return false;
}
