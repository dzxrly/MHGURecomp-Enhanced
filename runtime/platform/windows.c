#include "../log.h"
// Windows host layer (runtime/platform.h).
#include <windows.h>
#include <shlobj.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <timeapi.h>
#include <wchar.h>

#include "../config.h"
#include "../platform.h"
#include "../settings_locale.h"

typedef struct { int mode; bool ask; int language; } InputChoice;

void plat_exit_without_teardown(int status) {
    // The CRT's _exit still calls ExitProcess, which runs DLL detach handlers.
    TerminateProcess(GetCurrentProcess(), (UINT)status);
    _Exit(status);
}

static int input_locale_language(const wchar_t *locale) {
    size_t length = wcscspn(locale, L"-");
    if (length != 2) return -1;
    if (!_wcsnicmp(locale, L"en", 2)) return MENU_LANG_ENGLISH;
    if (!_wcsnicmp(locale, L"es", 2)) return MENU_LANG_SPANISH;
    if (!_wcsnicmp(locale, L"fr", 2)) return MENU_LANG_FRENCH;
    if (!_wcsnicmp(locale, L"de", 2)) return MENU_LANG_GERMAN;
    if (!_wcsnicmp(locale, L"it", 2)) return MENU_LANG_ITALIAN;
    if (_wcsnicmp(locale, L"zh", 2)) return -1;

    // The script subtag takes precedence over the region when both are present.
    if (locale[2] == L'-') {
        const wchar_t *subtag = locale + 3;
        length = wcscspn(subtag, L"-");
        if (length == 4 && !_wcsnicmp(subtag, L"Hant", 4)) return MENU_LANG_CHINESE_TRADITIONAL;
        if (length == 2 && (!_wcsnicmp(subtag, L"TW", 2) || !_wcsnicmp(subtag, L"HK", 2) ||
                            !_wcsnicmp(subtag, L"MO", 2))) return MENU_LANG_CHINESE_TRADITIONAL;
    }
    return MENU_LANG_CHINESE_SIMPLIFIED;
}

static int input_dialog_language(void) {
    ULONG count, length = 0;
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, NULL, &length)) return MENU_LANG_ENGLISH;
    wchar_t *locales = malloc(length * sizeof *locales);
    if (!locales) return MENU_LANG_ENGLISH;
    int language = MENU_LANG_ENGLISH;
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, locales, &length)) {
        for (const wchar_t *locale = locales; *locale; locale += wcslen(locale) + 1) {
            int match = input_locale_language(locale);
            if (match >= 0) {
                language = match;
                break;
            }
        }
    }
    free(locales);
    return language;
}

static INT_PTR CALLBACK input_dialog(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_INITDIALOG) {
        static const struct { int id; const char *text; } labels[] = {
            {0, "MHGURecomp - Input"},
            {104, "Choose controls for this session"},
            {101, "Controller"},
            {102, "Keyboard and mouse"},
            {103, "Don't ask again"},
            {IDOK, "Start"},
            {IDCANCEL, "Cancel"},
        };
        InputChoice *choice = (InputChoice *)l;
        SetWindowLongPtrW(window, DWLP_USER, l);
        for (size_t i = 0; i < sizeof labels / sizeof *labels; ++i) {
            HWND control = labels[i].id ? GetDlgItem(window, labels[i].id) : window;
            const char *text = settings_text(choice->language, labels[i].text);
            wchar_t title[128];
            if (MultiByteToWideChar(CP_UTF8, 0, text, -1, title, sizeof title / sizeof *title))
                SetWindowTextW(control, title);
        }
        CheckRadioButton(window, 101, 102, choice->mode == 1 ? 102 : 101);
        return TRUE;
    }
    if (message == WM_COMMAND && (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL)) {
        if (LOWORD(w) == IDOK) {
            InputChoice *choice = (InputChoice *)GetWindowLongPtrW(window, DWLP_USER);
            choice->mode = IsDlgButtonChecked(window, 102) == BST_CHECKED ? 1 : 0;
            choice->ask = IsDlgButtonChecked(window, 103) != BST_CHECKED;
        }
        EndDialog(window, LOWORD(w)); return TRUE;
    }
    if (message == WM_CLOSE) { EndDialog(window, IDCANCEL); return TRUE; }
    return FALSE;
}
static WORD *dialog_text(WORD *p, const wchar_t *text) {
    do { *p++ = *text; } while (*text++);
    return p;
}
static WORD *dialog_control(WORD *p, DWORD style, short x, short y, short width, short height, WORD id, WORD kind) {
    p = (WORD *)(((uintptr_t)p + 3) & ~(uintptr_t)3);
    DLGITEMTEMPLATE *item = (DLGITEMTEMPLATE *)p;
    *item = (DLGITEMTEMPLATE){.style = WS_CHILD | WS_VISIBLE | style, .x=x, .y=y, .cx=width, .cy=height, .id=id};
    p = (WORD *)(item + 1); *p++ = 0xffff; *p++ = kind;
    *p++ = 0; *p++ = 0; return p;  // title (set in WM_INITDIALOG), creation data
}
bool plat_choose_input(int *mode, bool *ask_again) {
    union { DWORD aligned; WORD data[2048]; } storage = {0};
    DLGTEMPLATE *dialog = (DLGTEMPLATE *)storage.data;
    *dialog = (DLGTEMPLATE){.style=WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER,
                           .cdit=6, .cx=282, .cy=154};
    WORD *p = (WORD *)(dialog + 1); *p++ = 0; *p++ = 0;
    *p++ = 0; *p++ = 10;
    p = dialog_text(p, L"Segoe UI");
    p = dialog_control(p, SS_LEFT, 14, 12, 252, 24, 104, 0x82);
    p = dialog_control(p, BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 18, 43, 245, 16, 101, 0x80);
    p = dialog_control(p, BS_AUTORADIOBUTTON | WS_TABSTOP, 18, 67, 245, 16, 102, 0x80);
    p = dialog_control(p, BS_AUTOCHECKBOX | WS_TABSTOP | WS_GROUP, 18, 96, 245, 16, 103, 0x80);
    p = dialog_control(p, BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP, 128, 126, 64, 18, IDOK, 0x80);
    dialog_control(p, BS_PUSHBUTTON | WS_TABSTOP, 202, 126, 64, 18, IDCANCEL, 0x80);
    InputChoice choice = {*mode, true, input_dialog_language()};
    INT_PTR result = DialogBoxIndirectParamW(GetModuleHandleW(NULL), dialog, NULL, input_dialog, (LPARAM)&choice);
    if (result == -1) { plat_error_box("Cannot open the input selection dialog."); return false; }
    if (result != IDOK) return false;
    *mode = choice.mode; *ask_again = choice.ask; return true;
}

// ---- dedicated GPU on hybrid laptops
// NVIDIA Optimus and AMD switchable-graphics drivers read these from the exe at start: without them an unknown exe is
// put on the integrated GPU, and Optimus can leave the NVIDIA GPU out of the Vulkan device list entirely, so neither
// pick_device's discrete-first rule nor Windows' Graphics settings get to choose it. (MHGU_GPU still picks any listed one.)
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;

// ---- guest address space
// The 4 GB window is reserved up front; pages are committed on their first touch by the exception handler below
// (64 KB at a time), so only memory the game uses is backed.
static uint64_t g_lo, g_hi;
#define COMMIT_CHUNK 0x10000ull

static bool lazy_commit(uint64_t a) {
    if (a < g_lo || a >= g_hi) return false;
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_RESERVE) return false;
    uint64_t base = a & ~(COMMIT_CHUNK - 1);
    return VirtualAlloc((void *)(uintptr_t)base, COMMIT_CHUNK, MEM_COMMIT, PAGE_READWRITE) != NULL;
}

void (*plat_touch_hook)(uint64_t guest_addr, int write);

static LONG CALLBACK vectored_handler(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || er->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    uint64_t fa = er->ExceptionInformation[1];
    if (lazy_commit(fa)) {
        if (plat_touch_hook) plat_touch_hook(fa - g_lo, er->ExceptionInformation[0] == 1);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// The window keeps write tracking (MEM_WRITE_WATCH): the renderer re-uploads only textures / buffers whose pages the
// CPU wrote (plat_written_pages). Refused: no tracking, the renderer checks contents instead.
static bool g_write_watch;

bool plat_reserve_guest(uint64_t base, uint64_t size) {
    // (MHGU_NO_WRITE_WATCH=1: none, as on Linux - the renderer's content checks, for tests)
    void *p = getenv("MHGU_NO_WRITE_WATCH") ? NULL
            : VirtualAlloc((void *)(uintptr_t)base, size, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE);
    if (p == (void *)(uintptr_t)base) g_write_watch = true;
    else p = VirtualAlloc((void *)(uintptr_t)base, size, MEM_RESERVE, PAGE_READWRITE);
    if (p != (void *)(uintptr_t)base) return false;
    g_lo = base;
    g_hi = base + size;
    // A guard after the window: G2H keeps an address inside it, but a length or a step from there can run up to 4 GB
    // past its end; reserved and never committed (outside g_lo..g_hi, so the handler leaves it alone), any access there
    // faults, where something else of ours could otherwise have been mapped. Not having it is not fatal.
    if (VirtualAlloc((void *)(uintptr_t)(base + size), PLAT_GUEST_GUARD, MEM_RESERVE, PAGE_NOACCESS) != (void *)(uintptr_t)(base + size))
        rt_log("[plat] no guard reserved after the guest window (%lu)\n", GetLastError());
    AddVectoredExceptionHandler(1, vectored_handler);
    return true;
}

void plat_commit(uint64_t addr, uint64_t size) {
    if (!size) return;
    uint64_t a = addr & ~0xFFFull, e = (addr + size + 0xFFF) & ~0xFFFull;
    if (!VirtualAlloc((void *)(uintptr_t)a, e - a, MEM_COMMIT, PAGE_READWRITE))
        rt_log("[plat] commit %llx+%llx failed (%lu)\n", (unsigned long long)addr, (unsigned long long)size,
                GetLastError());
}

int plat_written_pages(uint64_t addr, uint64_t size, uint64_t *pages, int max, uint64_t *page) {
    if (!g_write_watch || addr < g_lo || addr + size > g_hi || max <= 0) return -1;
    ULONG_PTR n = (ULONG_PTR)max;
    DWORD gran = 4096;
    if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, (void *)(uintptr_t)addr, (SIZE_T)size, (PVOID *)pages, &n, &gran) != 0) return -1;
    *page = gran;
    if (n >= (ULONG_PTR)max) ResetWriteWatch((void *)(uintptr_t)addr, (SIZE_T)size);  // (more than fit: caller takes all)
    return (int)n;
}

bool plat_committed(uint64_t addr, uint64_t *end) {
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery((void *)(uintptr_t)addr, &mi, sizeof mi)) { *end = addr + 0x1000; return false; }
    *end = (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize;
    return mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
}

int plat_protect(uint64_t addr, uint64_t size, int prot) {
    DWORD p = prot == PLAT_PROT_NONE ? PAGE_NOACCESS : prot == PLAT_PROT_READ ? PAGE_READONLY : PAGE_READWRITE, old;
    if (addr >= g_lo && addr < g_hi) plat_commit(addr, size);
    return VirtualProtect((void *)(uintptr_t)addr, size, p, &old) ? 0 : -1;
}

// ---- time
static LARGE_INTEGER qpf;

uint64_t plat_now_ns(void) {
    if (!qpf.QuadPart) QueryPerformanceFrequency(&qpf);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    // (no 128-bit division, __udivti3 is slow and this is called all the time; the same result)
    uint64_t c = (uint64_t)t.QuadPart, f = (uint64_t)qpf.QuadPart;
    if (f == 10000000) return c * 100;  // (the usual frequency)
    return c / f * 1000000000u + c % f * 1000000000u / f;
}

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x2
#endif

void plat_sleep_until_ns(uint64_t t) {
    static __thread HANDLE timer;
    if (!timer) {
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
    }
    for (;;) {
        uint64_t now = plat_now_ns();
        if (now >= t) return;
        uint64_t left = t - now;
        if (left < 200000) { YieldProcessor(); continue; }
        LARGE_INTEGER due = {.QuadPart = -(LONGLONG)((left - 100000) / 100)};
        if (!timer || !SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) { Sleep(1); continue; }
        WaitForSingleObject(timer, INFINITE);
    }
}

// ---- process
void plat_init(void) {
    _fmode = _O_BINARY;
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    SetConsoleOutputCP(CP_UTF8);
    timeBeginPeriod(1);
}

unsigned long plat_process_id(void) { return GetCurrentProcessId(); }
bool plat_wait_process(unsigned long pid) {
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!process) return GetLastError() == ERROR_INVALID_PARAMETER;
    DWORD result = WaitForSingleObject(process, 30000);
    CloseHandle(process);
    return result == WAIT_OBJECT_0;
}

bool plat_exe_path(char *buf, size_t size) {
    DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)size);
    return n > 0 && n < size;
}

bool plat_lock_file(const char *path) {
    // No sharing or inheritance. Windows closes this handle on process exit.
    return CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL) != INVALID_HANDLE_VALUE;
}

// Started on its own (no game folder given): run in the executable's folder (MHGU_HOME: in that folder instead, created
// if missing - the settings, caches, mods and log there, the build folder untouched); a console window that is ours
// alone (a double-click in Explorer, a shortcut) goes away, the log goes to log.txt and fatal errors show a message box.
static bool g_own_log;

void plat_standalone(void) {
    char exe[MAX_PATH];
    const char *home = getenv("MHGU_HOME");
    if (home && *home) {
        CreateDirectoryA(home, NULL);
        SetCurrentDirectoryA(home);
    } else if (plat_exe_path(exe, sizeof exe)) {
        char *s = strrchr(exe, '\\');
        if (s) { *s = 0; SetCurrentDirectoryA(exe); }
    }
    DWORD ids[2];
    if (GetConsoleProcessList(ids, 2) == 1) {  // (from a terminal the terminal shares it: keep logging there)
        FreeConsole();
        if (freopen("log.txt", "w", stderr)) { setvbuf(stderr, NULL, _IONBF, 0); g_own_log = true; }
    }
}

static bool narrow_folder(const wchar_t *dir, char *buf, size_t size) {
    BOOL lossy = FALSE;
    bool utf8 = GetACP() == CP_UTF8;
    DWORD flags = utf8 ? WC_ERR_INVALID_CHARS : WC_NO_BEST_FIT_CHARS;
    BOOL *used_default = utf8 ? NULL : &lossy;
    int len = WideCharToMultiByte(CP_ACP, flags, dir, -1, buf, (int)size, NULL, used_default);
    if (len > 0 && !lossy) return true;
    wchar_t short_path[MAX_PATH];
    DWORD n = GetShortPathNameW(dir, short_path, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    len = WideCharToMultiByte(CP_ACP, flags, short_path, -1, buf, (int)size, NULL, used_default);
    return len > 0 && !lossy;
}

bool plat_use_folder(const char *utf8, char *buf, size_t size) {
    wchar_t input[MAX_PATH], dir[MAX_PATH];
    if (!*utf8 || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, input, MAX_PATH)) return false;
    // Reject network and device paths before any directory access. Mapped drive letters still work.
    for (wchar_t *p = input; *p; p++) if (*p == L'/') *p = L'\\';
    if (input[0] == L'\\' && (input[1] == L'\\' || (input[1] == L'?' && input[2] == L'?'))) {
        rt_log("[plat] %s: a network or device path, not used (a mapped drive letter is)\n", utf8);
        return false;
    }
    DWORD n = GetFullPathNameW(input, MAX_PATH, dir, NULL);
    if (!n || n >= MAX_PATH) return false;
    SHCreateDirectoryExW(NULL, dir, NULL);
    DWORD attr = GetFileAttributesW(dir);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && narrow_folder(dir, buf, size);
}

// %APPDATA%\MHGURecomp (Roaming). The runtime opens files with the narrow (ANSI code page) functions, so a path the
// code page can't spell (a user name in another script) is handed out in its 8.3 short form instead.
bool plat_user_dir(char *buf, size_t size) {
    PWSTR base = NULL;
    if (SHGetKnownFolderPath(&FOLDERID_RoamingAppData, KF_FLAG_CREATE, NULL, &base) != S_OK) {
        CoTaskMemFree(base);
        return false;
    }
    wchar_t dir[MAX_PATH];
    int n = _snwprintf(dir, MAX_PATH, L"%ls\\MHGURecomp", base);
    CoTaskMemFree(base);
    if (n < 0 || n >= MAX_PATH) return false;
    CreateDirectoryW(dir, NULL);
    if (GetFileAttributesW(dir) == INVALID_FILE_ATTRIBUTES) return false;
    return narrow_folder(dir, buf, size);
}

const char *plat_utf8_path(const char *path, char *buf, size_t size) {
    wchar_t w[1024];
    int n = MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, path, -1, w, 1024);
    if (!n || !WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, (int)size, NULL, NULL)) snprintf(buf, size, "%s", path);
    return buf;
}

bool plat_plain_entry(const char *path, bool dir) {
    DWORD a = GetFileAttributesA(path);  // (a symlink or junction is a reparse point; GetFileAttributes doesn't follow it)
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    return dir ? (a & FILE_ATTRIBUTE_DIRECTORY) != 0 : !(a & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE));
}

static int count_files(const char *dir, int depth) {
    char pat[MAX_PATH * 2];
    if (depth > 32 || snprintf(pat, sizeof pat, "%s\\*", dir) >= (int)sizeof pat) return 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileExA(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do {
        if (fd.cFileName[0] == '.') continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { n++; continue; }
        char sub[MAX_PATH * 2];
        if (snprintf(sub, sizeof sub, "%s\\%s", dir, fd.cFileName) < (int)sizeof sub) n += count_files(sub, depth + 1);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}
int plat_count_files(const char *dir) { return count_files(dir, 0); }

// (the time as stat gives it: UTC seconds since 1970, from 100 ns ticks since 1601)
static int64_t unix_secs(LARGE_INTEGER t) { return (int64_t)(((uint64_t)t.QuadPart - 116444736000000000ull) / 10000000ull); }

bool plat_file_stamp(const char *path, uint64_t *size, int64_t *mtime, int64_t *change) {
    // (FILE_READ_ATTRIBUTES only: no data read, which Defender doesn't scan)
    HANDLE h = CreateFileA(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    FILE_BASIC_INFO b;
    FILE_STANDARD_INFO s;
    bool ok = GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b) &&
              GetFileInformationByHandleEx(h, FileStandardInfo, &s, sizeof s);
    CloseHandle(h);
    if (!ok) return false;
    *size = (uint64_t)s.EndOfFile.QuadPart, *mtime = unix_secs(b.LastWriteTime), *change = b.ChangeTime.QuadPart;
    return true;
}

// The folder's listing through its handle (FileFullDirectoryInfo): what FindFirstFile gives, and ChangeTime as well.
// Names as the narrow (ANSI) file functions give and take them, as FindFirstFileA's were.
bool plat_list_dir(const char *dir, PlatListFn fn, void *arg) {
    HANDLE h = CreateFileA(dir, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    enum { BUF = 64 << 10 };
    uint8_t *buf = malloc(BUF);
    bool any = false;
    while (buf && GetFileInformationByHandleEx(h, FileFullDirectoryInfo, buf, BUF)) {
        any = true;
        for (const FILE_FULL_DIR_INFO *e = (const FILE_FULL_DIR_INFO *)buf;;
             e = (const FILE_FULL_DIR_INFO *)((const uint8_t *)e + e->NextEntryOffset)) {
            char n[MAX_PATH * 2];
            int len = WideCharToMultiByte(CP_ACP, 0, e->FileName, (int)(e->FileNameLength / 2), n, sizeof n - 1, NULL,
                                          NULL);
            if (len > 0 && (n[len] = 0, strcmp(n, ".") && strcmp(n, ".."))) {
                if (e->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {  // (a link or junction: what it points at)
                    char p[MAX_PATH * 2];
                    struct stat st;
                    uint64_t size;
                    int64_t mtime, change;
                    if (snprintf(p, sizeof p, "%s\\%s", dir, n) < (int)sizeof p && stat(p, &st) == 0) {
                        int kind = S_ISDIR(st.st_mode) ? PLAT_ENT_DIR : S_ISREG(st.st_mode) ? PLAT_ENT_FILE : PLAT_ENT_OTHER;
                        if (kind != PLAT_ENT_FILE) fn(n, kind, 0, 0, 0, arg);
                        else if (plat_file_stamp(p, &size, &mtime, &change)) fn(n, kind, size, mtime, change, arg);
                    }
                } else if (e->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    fn(n, PLAT_ENT_DIR, 0, 0, 0, arg);
                } else {
                    fn(n, PLAT_ENT_FILE, (uint64_t)e->EndOfFile.QuadPart, unix_secs(e->LastWriteTime),
                       e->ChangeTime.QuadPart, arg);
                }
            }
            if (!e->NextEntryOffset) break;
        }
    }
    // (an empty folder still lists "." and "..": no entries at all is a folder that couldn't be read)
    bool ok = buf && (any || GetLastError() == ERROR_NO_MORE_FILES);
    free(buf);
    CloseHandle(h);
    return ok;
}

void plat_error_box(const char *msg) { MessageBoxA(NULL, msg, "MHGU Recomp", MB_OK | MB_ICONERROR); }

void plat_fatal_notice(void) {
    if (g_own_log)
        plat_error_box("The game stopped because of an error. The details are in log.txt, next to mhgurecomp.exe.");
}

// ---- diagnostics
const char *plat_symbol(uint64_t pc, uint64_t *offset) {
    static __thread char name[MAX_PATH];
    HMODULE m;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)(uintptr_t)pc, &m))
        return NULL;
    if (m == GetModuleHandleA(NULL)) return NULL;
    char path[MAX_PATH];
    if (!GetModuleFileNameA(m, path, sizeof path)) return NULL;
    const char *b = strrchr(path, '\\');
    snprintf(name, sizeof name, "%s", b ? b + 1 : path);
    if (offset) *offset = pc - (uint64_t)(uintptr_t)m;
    return name;
}

const char *rt_host_fn_name(uint64_t pc, uint64_t *offset);  // runtime/dispatch.c

void plat_print_backtrace(void) {
    void *bt[64];
    USHORT n = RtlCaptureStackBackTrace(0, 64, bt, NULL);
    uint64_t exe = (uint64_t)(uintptr_t)GetModuleHandleA(NULL);
    for (int i = 0; i < n; i++) {
        uint64_t pc = (uint64_t)(uintptr_t)bt[i], off = 0;
        const char *s = rt_host_fn_name(pc, &off);
        if (!s) s = plat_symbol(pc, &off);
        if (s) rt_log("  #%-2d %016llx %s+%llx\n", i, (unsigned long long)pc, s, (unsigned long long)off);
        else rt_log("  #%-2d %016llx mhgurecomp+%llx\n", i, (unsigned long long)pc,
                     (unsigned long long)(pc - exe));
    }
}

static LONG WINAPI unhandled_filter(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    uint64_t fa = er->NumberParameters >= 2 ? er->ExceptionInformation[1] : 0;
    char what[48];
    snprintf(what, sizeof what, "exception %08lx", er->ExceptionCode);
    uint64_t lr = 0;
    MEMORY_BASIC_INFORMATION mi;
    if (VirtualQuery((void *)(uintptr_t)ep->ContextRecord->Rsp, &mi, sizeof mi) && mi.State == MEM_COMMIT)
        lr = *(uint64_t *)(uintptr_t)ep->ContextRecord->Rsp;
    rt_fault_report(what, fa, ep->ContextRecord->Rip, lr);
}

void plat_crash_handler_install(void) {
    ULONG guarantee = 64 << 10;
    SetThreadStackGuarantee(&guarantee);
    static bool installed;
    if (installed) return;
    installed = true;
    SetUnhandledExceptionFilter(unhandled_filter);
}

// ---- POSIX shims (win_compat.h)
static ssize_t prw(int fd, void *buf, size_t n, off_t off, bool write) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    size_t done = 0;
    while (done < n) {
        OVERLAPPED ov = {0};
        uint64_t o = (uint64_t)off + done;
        ov.Offset = (DWORD)o;
        ov.OffsetHigh = (DWORD)(o >> 32);
        DWORD chunk = n - done > 0x40000000 ? 0x40000000 : (DWORD)(n - done), got = 0;
        BOOL ok = write ? WriteFile(h, (const char *)buf + done, chunk, &got, &ov)
                        : ReadFile(h, (char *)buf + done, chunk, &got, &ov);
        if (!ok) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            return done ? (ssize_t)done : -1;
        }
        if (!got) break;
        done += got;
    }
    return (ssize_t)done;
}
ssize_t pread(int fd, void *buf, size_t n, off_t off) { return prw(fd, buf, n, off, false); }
ssize_t pwrite(int fd, const void *buf, size_t n, off_t off) { return prw(fd, (void *)buf, n, off, true); }

bool plat_memory_status(uint64_t *ram, uint64_t *ram_free, uint64_t *commit_free) {
    MEMORYSTATUSEX m = {.dwLength = sizeof m};
    if (!GlobalMemoryStatusEx(&m)) return false;
    *ram = m.ullTotalPhys, *ram_free = m.ullAvailPhys, *commit_free = m.ullAvailPageFile;
    return true;
}
