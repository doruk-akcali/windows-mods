// Gaming mode: while on, keys that pull you out of a game are blocked.
// Ctrl+Alt+F12 or the desktop shortcut toggles it, and it turns on by itself
// while a game from Games[] runs; it listens in the
// background from login (--autorun starts it off). Plugged in, it also puts
// G-Helper in its gaming mode. Run it as admin (install-admin-task.ps1) to
// reach admin games and G-Helper from inside them. Built with w64devkit:
//   gcc -std=c99 -Os -municode -mwindows -s -o gaming-mode.exe gaming-mode.c -lgdi32 -lwinmm
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <wchar.h>
#include <stdbool.h>

#define CLASS_NAME L"GamingModeWindow"
#define BANNER_MS  1600
#define WM_APP_TOGGLE (WM_APP + 1)
#define TIMER_GHELPER 2
#define TIMER_GAMES   3
#define GAMES_MS      3000  // How often to look for a game
#define GHELPER_GAP_MS 6000 // G-Helper closed itself when two mode switches came 4 s apart

// Gaming mode turns on by itself while one of these runs, and off when it closes
static const wchar_t *Games[] = {L"Overwatch.exe"};

// G-Helper switches performance mode on Ctrl+Shift+Alt+F19 (its first custom
// mode) and +F20 (its second): gaming mode picks the second while on, the first when off
#define GHELPER_REGULAR VK_F19
#define GHELPER_GAMING  VK_F20

static void Toggle(void);
static void TurnOn(void);
static void TurnOff(bool announce);

static HWND  Window;
static HHOOK Hook;
static bool  Blocked[256];   // Keys whose keydown was blocked, so their keyup is blocked too
static STICKYKEYS StickyOld = {sizeof StickyOld};
static FILTERKEYS FilterOld = {sizeof FilterOld};
static TOGGLEKEYS ToggleOld = {sizeof ToggleOld};
static bool  ShotPeekWasRunning;
static wchar_t ShotPeekPath[MAX_PATH];
static const wchar_t *BannerText;
static bool  SwitchedGHelper;  // We put G-Helper in its gaming mode
static WORD  GHelperKey;       // Waiting to be sent (TIMER_GHELPER)
static int   GHelperWaits;
static ULONGLONG LastGHelper;  // When the last mode key was sent
static bool  GameWasRunning, AutoOn; // AutoOn: turned on by a game starting, not by hand

static bool Down(int vk) { return GetAsyncKeyState(vk) & 0x8000; }

// Which keys gaming mode swallows
static bool ShouldBlock(DWORD vk)
{
	switch (vk) {
	case VK_LWIN: case VK_RWIN:   // Start menu and every Win+ shortcut (Game Bar, Copilot key, snapping...)
	case VK_APPS:                 // Menu key
	case VK_F23:                  // Sent by the Copilot key along with Win+Shift
	case VK_BROWSER_BACK: case VK_BROWSER_FORWARD: case VK_BROWSER_REFRESH: case VK_BROWSER_STOP:
	case VK_BROWSER_SEARCH: case VK_BROWSER_FAVORITES: case VK_BROWSER_HOME:
	case VK_LAUNCH_MAIL: case VK_LAUNCH_MEDIA_SELECT: case VK_LAUNCH_APP1: case VK_LAUNCH_APP2:
	case VK_SLEEP:
		return true;
	}
	bool alt = Down(VK_MENU) && !Down(VK_CONTROL); // Ctrl+Alt is AltGr: leave it alone
	if (alt && (vk == 'S' || vk == VK_SPACE)) return true; // Alt+S, Alt+Space (PowerToys Run)
	return false;
}

static LRESULT CALLBACK KeyboardProc(int code, WPARAM wparam, LPARAM lparam)
{
	if (code == HC_ACTION) {
		KBDLLHOOKSTRUCT *k = (KBDLLHOOKSTRUCT *)lparam;
		DWORD vk = k->vkCode & 0xFF;
		bool up = k->flags & LLKHF_UP;
		if (!up && ShouldBlock(vk)) { Blocked[vk] = true; return 1; }
		if (up && Blocked[vk]) { Blocked[vk] = false; return 1; }
	}
	return CallNextHookEx(NULL, code, wparam, lparam);
}

// Shift x5, holding Right Shift and holding Num Lock open accessibility prompts mid-game
static void AccessibilityShortcuts(bool off)
{
	if (off) {
		SystemParametersInfoW(SPI_GETSTICKYKEYS, sizeof StickyOld, &StickyOld, 0);
		SystemParametersInfoW(SPI_GETFILTERKEYS, sizeof FilterOld, &FilterOld, 0);
		SystemParametersInfoW(SPI_GETTOGGLEKEYS, sizeof ToggleOld, &ToggleOld, 0);
		STICKYKEYS s = StickyOld; FILTERKEYS f = FilterOld; TOGGLEKEYS t = ToggleOld;
		if (!(s.dwFlags & SKF_STICKYKEYSON)) s.dwFlags &= ~(SKF_HOTKEYACTIVE | SKF_CONFIRMHOTKEY);
		if (!(f.dwFlags & FKF_FILTERKEYSON)) f.dwFlags &= ~(FKF_HOTKEYACTIVE | FKF_CONFIRMHOTKEY);
		if (!(t.dwFlags & TKF_TOGGLEKEYSON)) t.dwFlags &= ~(TKF_HOTKEYACTIVE | TKF_CONFIRMHOTKEY);
		// No SPIF_UPDATEINIFILE: only for this sign-in, so a crash can't leave them off for good
		SystemParametersInfoW(SPI_SETSTICKYKEYS, sizeof s, &s, 0);
		SystemParametersInfoW(SPI_SETFILTERKEYS, sizeof f, &f, 0);
		SystemParametersInfoW(SPI_SETTOGGLEKEYS, sizeof t, &t, 0);
	} else {
		SystemParametersInfoW(SPI_SETSTICKYKEYS, sizeof StickyOld, &StickyOld, 0);
		SystemParametersInfoW(SPI_SETFILTERKEYS, sizeof FilterOld, &FilterOld, 0);
		SystemParametersInfoW(SPI_SETTOGGLEKEYS, sizeof ToggleOld, &ToggleOld, 0);
	}
}

// ShotPeek holds F6 system-wide; pause it so the game gets F6
static void PauseShotPeek(void)
{
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	PROCESSENTRY32W e = {sizeof e};
	for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
		if (_wcsicmp(e.szExeFile, L"shotpeek.exe") != 0) continue;
		HANDLE p = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
		if (!p) continue;
		DWORD n = MAX_PATH;
		if (QueryFullProcessImageNameW(p, 0, ShotPeekPath, &n) && TerminateProcess(p, 0)) ShotPeekWasRunning = true;
		CloseHandle(p);
	}
	CloseHandle(snap);
}

static void ResumeShotPeek(void)
{
	if (ShotPeekWasRunning) ShellExecuteW(NULL, L"open", ShotPeekPath, L"--autorun", NULL, SW_SHOWNORMAL);
}

static void SendGHelperKey(WORD vk)
{
	WORD keys[] = {VK_CONTROL, VK_SHIFT, VK_MENU, vk};
	INPUT in[8] = {0};
	for (int i = 0; i < 4; i++) {
		in[i].type = INPUT_KEYBOARD; in[i].ki.wVk = keys[i];
		in[7 - i].type = INPUT_KEYBOARD; in[7 - i].ki.wVk = keys[i]; in[7 - i].ki.dwFlags = KEYEVENTF_KEYUP;
	}
	SendInput(8, in, sizeof *in);
}

// Sent once Ctrl/Alt/Shift are let go (the Ctrl+Alt+F12 that got us here), so
// our key-ups don't cut across keys still held
static void QueueGHelperKey(WORD vk)
{
	GHelperKey = vk; GHelperWaits = 0;
	SetTimer(Window, TIMER_GHELPER, 100, NULL);
}

static bool GameRunning(void)
{
	bool found = false;
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	PROCESSENTRY32W e = {sizeof e};
	for (BOOL ok = Process32FirstW(snap, &e); ok && !found; ok = Process32NextW(snap, &e))
		for (size_t i = 0; i < sizeof Games / sizeof *Games; i++)
			if (_wcsicmp(e.szExeFile, Games[i]) == 0) found = true;
	CloseHandle(snap);
	return found;
}

static bool PluggedIn(void)
{
	SYSTEM_POWER_STATUS p;
	return GetSystemPowerStatus(&p) && p.ACLineStatus == 1;
}

// A small banner at the bottom right, like Claude Game Mode's
static void ShowBanner(const wchar_t *text)
{
	BannerText = text;
	HDC screen = GetDC(NULL);
	int dpi = GetDeviceCaps(screen, LOGPIXELSX);
	ReleaseDC(NULL, screen);
	int w = MulDiv(250, dpi, 96), h = MulDiv(54, dpi, 96), m = MulDiv(24, dpi, 96);
	RECT work; SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
	HWND b = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, CLASS_NAME, NULL, WS_POPUP,
	                         work.right - w - m, work.bottom - h - m, w, h, NULL, NULL, GetModuleHandleW(NULL), NULL);
	HRGN r = CreateRoundRectRgn(0, 0, w + 1, h + 1, MulDiv(16, dpi, 96), MulDiv(16, dpi, 96));
	SetWindowRgn(b, r, FALSE);
	ShowWindow(b, SW_SHOWNOACTIVATE);
	SetTimer(b, 1, BANNER_MS, NULL);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	switch (msg) {
	case WM_PAINT: {
		PAINTSTRUCT ps; HDC dc = BeginPaint(hwnd, &ps);
		RECT rc; GetClientRect(hwnd, &rc);
		HBRUSH bg = CreateSolidBrush(RGB(32, 30, 28)); FillRect(dc, &rc, bg); DeleteObject(bg);
		int dpi = GetDeviceCaps(dc, LOGPIXELSY);
		HFONT f = CreateFontW(-MulDiv(11, dpi, 72), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
		HGDIOBJ old = SelectObject(dc, f);
		SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(240, 238, 230));
		DrawTextW(dc, BannerText, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
		SelectObject(dc, old); DeleteObject(f);
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_TIMER:
		if (hwnd == Window) {
			if (wparam == TIMER_GAMES) {
				// Only on the game starting or closing, so a toggle by hand in between stands
				bool running = GameRunning();
				if (running && !GameWasRunning && !Hook) { TurnOn(); AutoOn = true; }
				if (!running && GameWasRunning && Hook && AutoOn) TurnOff(true);
				if (!running) AutoOn = false;
				GameWasRunning = running;
				return 0;
			}
			if (wparam != TIMER_GHELPER) return 0;
			bool held = Down(VK_CONTROL) || Down(VK_MENU) || Down(VK_SHIFT);
			if (held && ++GHelperWaits < 30) return 0; // Up to 3 s
			if (GetTickCount64() - LastGHelper < GHELPER_GAP_MS) return 0;
			KillTimer(hwnd, TIMER_GHELPER);
			LastGHelper = GetTickCount64();
			SendGHelperKey(GHelperKey);
			return 0;
		}
		DestroyWindow(hwnd); // A banner's time is up
		return 0;
	case WM_DESTROY:
		if (hwnd == Window) PostQuitMessage(0);
		return 0;
	case WM_HOTKEY:      // Ctrl+Alt+F12
	case WM_APP_TOGGLE:  // The desktop shortcut, started while this runs
		if (hwnd == Window) { Toggle(); return 0; }
		break;
	case WM_ENDSESSION:  // Signing out / shutting down: leave everything as it was
		if (wparam && Hook) TurnOff(false);
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static void TurnOn(void)
{
	Hook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardProc, NULL, 0);
	AccessibilityShortcuts(true);
	PauseShotPeek();
	if (PluggedIn()) { SwitchedGHelper = true; QueueGHelperKey(GHELPER_GAMING); } // On battery the GPU is off anyway
	Beep(560, 90); Beep(880, 120); // Rising = on
	ShowBanner(L"Gaming mode on");
}

static void TurnOff(bool announce)
{
	UnhookWindowsHookEx(Hook); Hook = NULL;
	AccessibilityShortcuts(false);
	ResumeShotPeek();
	ShotPeekWasRunning = false;
	if (SwitchedGHelper) {
		SwitchedGHelper = false;
		if (announce) QueueGHelperKey(GHELPER_REGULAR);
		else SendGHelperKey(GHELPER_REGULAR); // Signing out: no time to wait
	}
	if (announce) {
		Beep(880, 90); Beep(560, 120); // Falling = off
		ShowBanner(L"Gaming mode off");
	}
}

static void Toggle(void) { AutoOn = false; if (Hook) TurnOff(true); else TurnOn(); }

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR args, int show)
{
	(void)prev; (void)show;
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	bool autorun = args && wcsstr(args, L"--autorun");

	// Already listening: the shortcut just toggles that copy
	HWND running = FindWindowW(CLASS_NAME, L"Gaming mode");
	if (running) {
		if (!autorun) PostMessageW(running, WM_APP_TOGGLE, 0, 0);
		return 0;
	}

	WNDCLASSW wc = {0};
	wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = CLASS_NAME;
	wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
	RegisterClassW(&wc);
	Window = CreateWindowExW(WS_EX_TOOLWINDOW, CLASS_NAME, L"Gaming mode", WS_POPUP, 0, 0, 0, 0, NULL, NULL, inst, NULL);
	ChangeWindowMessageFilterEx(Window, WM_APP_TOGGLE, MSGFLT_ALLOW, NULL); // Run as admin, the (non-admin) shortcut must still reach us
	SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS); // The hook must answer at once, even under game load
	RegisterHotKey(Window, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_F12);

	if (!autorun) TurnOn(); // Started by the shortcut: that's a request to turn it on
	SetTimer(Window, TIMER_GAMES, GAMES_MS, NULL);

	for (MSG m; GetMessageW(&m, NULL, 0, 0) > 0;) { TranslateMessage(&m); DispatchMessageW(&m); }
	if (Hook) TurnOff(false);
	return 0;
}
