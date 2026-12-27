/* FamilyGuyRecomp.exe: the one program players start.
 *
 *     FamilyGuyRecomp.exe                          play; the first time, ask for the disc image and build the game
 *     FamilyGuyRecomp.exe --prepare --game=IMAGE   build without a window, printing progress (for RecompLauncher)
 *     FamilyGuyRecomp.exe --game=IMAGE             play, building from this copy if needed
 *
 * The work is done by setup/prepare.py. Everything it and the game write goes in one folder: $RECOMPLAUNCHER_DATA,
 * or recompdata beside this program. */
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define PATHS 4096
#define TITLE L"Family Guy Video Game!"
static WCHAR s_root[PATHS], s_data[PATHS], s_copy[PATHS];

static int exists(const WCHAR *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
static void say(const WCHAR *text) { MessageBoxW(NULL, text, TITLE, MB_ICONERROR | MB_SETFOREGROUND); }

static int first_word(const WCHAR *path, char *out, int n)
{
    FILE *f = _wfopen(path, L"rb"); int i = 0, c;
    if (!f) return 0;
    while (i < n - 1 && (c = fgetc(f)) > ' ') out[i++] = (char)c;
    out[i] = 0; fclose(f);
    return i;
}

/* The game is there, and built by this version's setup. */
static int built(void)
{
    WCHAR p[PATHS]; char a[128], b[128];
    swprintf(p, PATHS, L"%ls\\setup\\build_id.txt", s_root); if (!first_word(p, a, sizeof a)) return 0;
    swprintf(p, PATHS, L"%ls\\build\\built.txt", s_data); if (!first_word(p, b, sizeof b) || strcmp(a, b)) return 0;
    swprintf(p, PATHS, L"%ls\\game_files\\default.xbe", s_data); if (!exists(p)) return 0;
    swprintf(p, PATHS, L"%ls\\build\\familyguy.exe", s_data);
    return exists(p);
}

/* Whatever this program starts ends with it. */
static HANDLE new_job(void)
{
    HANDLE j = CreateJobObjectW(NULL, NULL); JOBOBJECT_EXTENDED_LIMIT_INFORMATION i;
    memset(&i, 0, sizeof i); i.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (j) SetInformationJobObject(j, JobObjectExtendedLimitInformation, &i, sizeof i);
    return j;
}

static HANDLE start_setup(HANDLE job, HANDLE out)
{
    static WCHAR cmd[3 * PATHS], exe[PATHS]; STARTUPINFOW si; PROCESS_INFORMATION pi; int n;
    swprintf(exe, PATHS, L"%ls\\tools\\python\\python.exe", s_root);
    n = swprintf(cmd, 3 * PATHS, L"\"%ls\" -X utf8 -B \"%ls\\setup\\prepare.py\" \"--data=%ls\"", exe, s_root, s_data);
    if (s_copy[0]) swprintf(cmd + n, 3 * PATHS - n, L" \"--game=%ls\"", s_copy);
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    if (out) {
        SetHandleInformation(out, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = si.hStdError = out;
    }
    if (!CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, s_root, &si, &pi)) return NULL;
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread); CloseHandle(pi.hThread);
    return pi.hProcess;
}

static int prepare_quietly(void)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE), p; DWORD code = 1;
    if (out == INVALID_HANDLE_VALUE) out = NULL;
    if (!(p = start_setup(new_job(), out))) {
        static const char m[] = "The setup's own files are missing. Unpack the whole download again.\n"; DWORD w;
        if (out) WriteFile(out, m, sizeof m - 1, &w, NULL);
        return 1;
    }
    WaitForSingleObject(p, INFINITE); GetExitCodeProcess(p, &code);
    return (int)code;
}

/* ---- the same with a window, for whoever starts this by hand */

static struct { CRITICAL_SECTION lock; HANDLE pipe, process, job; double at; WCHAR step[256], why[2048]; int over, stopped; DWORD code; } s_run;

static DWORD WINAPI reader(void *arg)
{
    char line[2048]; int n = 0; char c; DWORD got; (void)arg;
    while (ReadFile(s_run.pipe, &c, 1, &got, NULL) && got) {
        WCHAR w[2048]; char *text = line; double at;
        if (c != '\n') { if (c != '\r' && n < (int)sizeof line - 1) line[n++] = c; continue; }
        line[n] = 0; n = 0;
        EnterCriticalSection(&s_run.lock);
        if (!strncmp(line, "progress ", 9)) {
            at = strtod(line + 9, &text); while (*text == ' ') text++;
            s_run.at = at; MultiByteToWideChar(CP_UTF8, 0, text, -1, s_run.step, 256);
        } else if (line[0]) {                                           /* the last thing said is the reason */
            if (!strncmp(line, "wrong-input game ", 17)) text = line + 17;
            if (MultiByteToWideChar(CP_UTF8, 0, text, -1, w, 2048)) wcscpy(s_run.why, w);
        }
        LeaveCriticalSection(&s_run.lock);
    }
    WaitForSingleObject(s_run.process, INFINITE); GetExitCodeProcess(s_run.process, &s_run.code);
    s_run.over = 1;
    return 0;
}

static HRESULT CALLBACK on_dialog(HWND w, UINT msg, WPARAM wp, LPARAM lp, LONG_PTR ref)
{
    static WCHAR shown[256]; (void)lp; (void)ref;
    if (msg == TDN_CREATED) { shown[0] = 0; SendMessageW(w, TDM_SET_PROGRESS_BAR_RANGE, 0, MAKELPARAM(0, 1000)); }
    if (msg == TDN_TIMER) {
        EnterCriticalSection(&s_run.lock);
        SendMessageW(w, TDM_SET_PROGRESS_BAR_POS, (WPARAM)(s_run.at * 1000), 0);
        if (wcscmp(shown, s_run.step)) { wcscpy(shown, s_run.step); SendMessageW(w, TDM_SET_ELEMENT_TEXT, TDE_CONTENT, (LPARAM)shown); }
        LeaveCriticalSection(&s_run.lock);
        if (s_run.over) SendMessageW(w, TDM_CLICK_BUTTON, IDCANCEL, 0);
    }
    if (msg == TDN_BUTTON_CLICKED && wp == IDCANCEL && !s_run.over) s_run.stopped = 1;
    return S_OK;
}

/* 1: built. 0: it failed, and s_run.why says why. -1: the player stopped it. */
static int prepare_in_window(void)
{
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE }; HANDLE in, out, t; TASKDIALOGCONFIG d;
    memset(&s_run, 0, sizeof s_run); InitializeCriticalSection(&s_run.lock);
    wcscpy(s_run.step, L"Starting"); wcscpy(s_run.why, L"The setup stopped without saying why.");
    if (!CreatePipe(&in, &out, &sa, 0)) return 0;
    SetHandleInformation(in, HANDLE_FLAG_INHERIT, 0);
    s_run.pipe = in; s_run.job = new_job(); s_run.process = start_setup(s_run.job, out); CloseHandle(out);
    if (!s_run.process) { wcscpy(s_run.why, L"The setup's own files are missing. Unpack the whole download again."); return 0; }
    t = CreateThread(NULL, 0, reader, NULL, 0, NULL);
    memset(&d, 0, sizeof d); d.cbSize = sizeof d; d.pszWindowTitle = TITLE;
    d.dwFlags = TDF_SHOW_PROGRESS_BAR | TDF_CALLBACK_TIMER | TDF_CAN_BE_MINIMIZED | TDF_ALLOW_DIALOG_CANCELLATION;
    d.dwCommonButtons = TDCBF_CANCEL_BUTTON; d.pszMainInstruction = L"Getting the game ready";
    d.pszContent = L"Starting"; d.pszFooter = L"This happens once, and again after some updates. It takes a few minutes.";
    d.pfCallback = on_dialog;
    TaskDialogIndirect(&d, NULL, NULL, NULL);
    CloseHandle(s_run.job);                                             /* stops it, if it was still going */
    WaitForSingleObject(t, 10000); CloseHandle(t); CloseHandle(in); CloseHandle(s_run.process);
    return s_run.stopped ? -1 : s_run.code == 0;
}

static int choose_copy(void)
{
    static const TASKDIALOG_BUTTON b[] = { { 100, L"Choose the disc image" } }; TASKDIALOGCONFIG d; OPENFILENAMEW o; int hit = 0;
    memset(&d, 0, sizeof d); d.cbSize = sizeof d; d.pszWindowTitle = TITLE; d.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION;
    d.pszMainInstruction = L"This needs your own copy of the game";
    d.pszContent = L"Choose the disc image (.iso) you made from your Xbox disc, USA/Europe version. If you have the disc's files in a folder "
                   L"instead, choose the default.xbe in it.\n\nThe game is then built from it on this PC, which takes a few minutes and about 4 GB.";
    d.cButtons = 1; d.pButtons = b; d.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    if (FAILED(TaskDialogIndirect(&d, &hit, NULL, NULL)) || hit != 100) return 0;
    memset(&o, 0, sizeof o); o.lStructSize = sizeof o; s_copy[0] = 0; o.lpstrFile = s_copy; o.nMaxFile = PATHS;
    o.lpstrFilter = L"Xbox disc image or default.xbe\0*.iso;*.xiso;default.xbe\0All files\0*.*\0";
    o.lpstrTitle = L"Your copy of Family Guy Video Game!"; o.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_EXPLORER;
    return GetOpenFileNameW(&o);
}

/* ---- the game */

static int play(void)
{
    WCHAR exe[PATHS]; STARTUPINFOW si; PROCESS_INFORMATION pi; HANDLE job = new_job(), port, last; DWORD msg, code = 0; ULONG_PTR key; OVERLAPPED *who;
    JOBOBJECT_ASSOCIATE_COMPLETION_PORT ap;
    swprintf(exe, PATHS, L"%ls\\build\\familyguy.exe", s_data);
    SetEnvironmentVariableW(L"FG_HOME", L"1");                          /* all it reads and writes is in the folder it starts in */
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    if (!CreateProcessW(exe, NULL, NULL, NULL, FALSE, CREATE_SUSPENDED, NULL, s_data, &si, &pi)) {
        WCHAR t[256]; swprintf(t, 256, L"The game could not be started (Windows error %lu). A virus scanner may have stopped it.", GetLastError()); say(t);
        return 1;
    }
    /* Changing some settings restarts the game: a new process takes over. Wait until none is left. */
    port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1); ap.CompletionKey = NULL; ap.CompletionPort = port;
    SetInformationJobObject(job, JobObjectAssociateCompletionPortInformation, &ap, sizeof ap);
    AllowSetForegroundWindow(pi.dwProcessId);
    if (!AssignProcessToJobObject(job, pi.hProcess)) { ResumeThread(pi.hThread); WaitForSingleObject(pi.hProcess, INFINITE); GetExitCodeProcess(pi.hProcess, &code); return (int)code; }
    ResumeThread(pi.hThread); CloseHandle(pi.hThread); last = pi.hProcess;
    while (GetQueuedCompletionStatus(port, &msg, &key, &who, INFINITE) && msg != JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO)
        if (msg == JOB_OBJECT_MSG_NEW_PROCESS && (DWORD)(ULONG_PTR)who != GetProcessId(last)) {
            HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)(ULONG_PTR)who);
            if (h) { CloseHandle(last); last = h; }
        }
    GetExitCodeProcess(last, &code);
    return (int)code;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR line, int show)
{
    int n, i, quiet = 0, r; WCHAR **a = CommandLineToArgvW(GetCommandLineW(), &n), *s, kept[PATHS]; (void)inst; (void)prev; (void)line; (void)show;
    GetModuleFileNameW(NULL, s_root, PATHS); if ((s = wcsrchr(s_root, L'\\'))) *s = 0;
    if (!GetEnvironmentVariableW(L"RECOMPLAUNCHER_DATA", s_data, PATHS)) swprintf(s_data, PATHS, L"%ls\\recompdata", s_root);
    for (i = 1; i < n; i++) {
        if (!wcscmp(a[i], L"--prepare")) quiet = 1;
        else if (!wcsncmp(a[i], L"--game=", 7)) GetFullPathNameW(a[i] + 7, PATHS, s_copy, NULL);
        else if (!wcscmp(a[i], L"--game") && i + 1 < n) GetFullPathNameW(a[++i], PATHS, s_copy, NULL);
        else if (!wcsncmp(a[i], L"--data=", 7)) GetFullPathNameW(a[i] + 7, PATHS, s_data, NULL);
    }
    for (s = s_data + wcslen(s_data); s > s_data + 3 && (s[-1] == L'\\' || s[-1] == L'/'); ) *--s = 0;   /* "x\" would swallow the quote after it */
    for (s = s_copy + wcslen(s_copy); s > s_copy + 3 && (s[-1] == L'\\' || s[-1] == L'/'); ) *--s = 0;
    if (!CreateDirectoryW(s_data, NULL) && GetLastError() != ERROR_ALREADY_EXISTS && !quiet) {
        say(L"This folder can't be written to. Move the whole FamilyGuyRecomp folder somewhere else, like Documents or another drive, then start it again.");
        return 1;
    }
    if (quiet) return prepare_quietly();
    SetProcessDPIAware();
    while (!built()) {
        swprintf(kept, PATHS, L"%ls\\game_files\\default.xbe", s_data);
        if (!s_copy[0] && !exists(kept) && !choose_copy()) return 0;
        r = prepare_in_window(); s_copy[0] = 0;
        if (r < 0) return 0;
        if (r > 0) break;
        if (s_run.code == 2 || !exists(kept)) { say(s_run.why); continue; }   /* another copy may do */
        say(s_run.why); return 1;
    }
    return play();
}
