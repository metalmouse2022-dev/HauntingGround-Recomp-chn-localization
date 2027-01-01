/*
 * 狂城丽影 PC 汉化版极简无黑框启动器 (dist/HauntingGround.exe)
 * 目录结构（根目录仅保留本 exe）：
 *   HauntingGround.exe
 *   app/    (hgboot.exe, 运行库 DLL, hg.ini, 日志)
 *   iso/    (镜像散文件/硬链接)
 *   zh_cn/  (HarmonyOS_Sans_SC_Medium.ttf, dict.tsv)
 *   saves/  (记忆卡存档)
 */
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <stdio.h>

static void set_env_if_unset(const wchar_t *name, const wchar_t *val) {
    wchar_t tmp[4];
    if (GetEnvironmentVariableW(name, tmp, 4) == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND) {
        SetEnvironmentVariableW(name, val);
    }
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmdLine, int nCmdShow) {
    (void)hInst; (void)hPrev; (void)lpCmdLine; (void)nCmdShow;
    wchar_t root[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, root, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return 1;
    wchar_t *s1 = wcsrchr(root, L'\\'), *s2 = wcsrchr(root, L'/');
    wchar_t *sep = s1 > s2 ? s1 : s2;
    if (sep) *sep = L'\0';

    wchar_t app[MAX_PATH], exe[MAX_PATH], iso[MAX_PATH], dict[MAX_PATH], font[MAX_PATH];
    wchar_t ini[MAX_PATH], saves[MAX_PATH], logp[MAX_PATH], cmd[MAX_PATH + 32];
    swprintf(app,   MAX_PATH, L"%s\\app", root);
    swprintf(exe,   MAX_PATH, L"%s\\app\\hgboot.exe", root);
    swprintf(iso,   MAX_PATH, L"%s\\iso", root);
    swprintf(dict,  MAX_PATH, L"%s\\zh_cn\\dict.tsv", root);
    swprintf(font,  MAX_PATH, L"%s\\zh_cn\\HarmonyOS_Sans_SC_Medium.ttf", root);
    swprintf(ini,   MAX_PATH, L"%s\\app\\hg.ini", root);
    swprintf(saves, MAX_PATH, L"%s\\saves", root);
    swprintf(logp,  MAX_PATH, L"%s\\app\\game.log", root);
    swprintf(cmd,   MAX_PATH + 32, L"\"%s\" -q", exe);

    CreateDirectoryW(saves, NULL);

    /* 将 app/ 加入进程 PATH 前缀，确保运行库 DLL 优先从本包加载 */
    wchar_t oldpath[16384] = L"", newpath[16384 + MAX_PATH];
    GetEnvironmentVariableW(L"PATH", oldpath, 16384);
    swprintf(newpath, 16384 + MAX_PATH, L"%s;%s", app, oldpath);
    SetEnvironmentVariableW(L"PATH", newpath);

    set_env_if_unset(L"HG_GAME_DIR", iso);
    set_env_if_unset(L"HG_ZH_DICT", dict);
    set_env_if_unset(L"HG_ZH_FONT", font);
    set_env_if_unset(L"HG_INI", ini);
    set_env_if_unset(L"HG_MEMCARD_DIR", saves);
    set_env_if_unset(L"HG_GSVK", L"1");

    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE hLog = CreateFileW(logp, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    if (hLog != INVALID_HANDLE_VALUE) {
        si.dwFlags |= STARTF_USESTDHANDLES;
        si.hStdOutput = hLog;
        si.hStdError  = hLog;
        si.hStdInput  = GetStdHandle(STD_INPUT_HANDLE);
    }
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, hLog != INVALID_HANDLE_VALUE,
                             CREATE_NO_WINDOW, NULL, app, &si, &pi);
    if (hLog != INVALID_HANDLE_VALUE) CloseHandle(hLog);
    if (!ok) {
        MessageBoxW(NULL, L"无法启动 app\\hgboot.exe，请检查目录完整性。", L"狂城丽影", MB_ICONERROR);
        return 2;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}
