// Gaming mode: while it runs, keys that pull you out of a game are blocked.
// Start it again (the desktop shortcut) to turn it off. Built with w64devkit:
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

static HWND  Window;
static HHOOK Hook;
static bool  Blocked[256];   // Keys whose keydown was blocked, so their keyup is blocked too
static STICKYKEYS StickyOld = {sizeof StickyOld};
static FILTERKEYS FilterOld = {sizeof FilterOld};
static TOGGLEKEYS ToggleOld = {sizeof ToggleOld};
static bool  ShotPeekWasRunning;
static wchar_t ShotPeekPath[MAX_PATH];
static const wchar_t *BannerText;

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
		DestroyWindow(hwnd);
		if (hwnd != Window && !Hook) PostQuitMessage(0); // The "off" banner was the last thing to show
		return 0;
	case WM_CLOSE: // A second start asks this one to turn off
		if (hwnd == Window) {
			if (!Hook) return 0; // Already turning off
			SetWindowTextW(Window, L""); // A start from now on turns it on again
			UnhookWindowsHookEx(Hook); Hook = NULL;
			AccessibilityShortcuts(false);
			ResumeShotPeek();
			Beep(880, 90); Beep(560, 120); // Falling = off
			ShowBanner(L"Gaming mode off");
			return 0;
		}
		break;
	}
	return DefWindowProcW(hwnd, msg, wparam, lparam);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR args, int show)
{
	(void)prev; (void)args; (void)show;
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

	HWND running = FindWindowW(CLASS_NAME, L"Gaming mode");
	if (running) { PostMessageW(running, WM_CLOSE, 0, 0); return 0; } // Toggle off

	WNDCLASSW wc = {0};
	wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = CLASS_NAME;
	wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
	RegisterClassW(&wc);
	Window = CreateWindowExW(WS_EX_TOOLWINDOW, CLASS_NAME, L"Gaming mode", WS_POPUP, 0, 0, 0, 0, NULL, NULL, inst, NULL);

	SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS); // The hook must answer at once, even under game load
	Hook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardProc, NULL, 0);
	AccessibilityShortcuts(true);
	PauseShotPeek();
	Beep(560, 90); Beep(880, 120); // Rising = on
	ShowBanner(L"Gaming mode on");

	for (MSG m; GetMessageW(&m, NULL, 0, 0) > 0;) { TranslateMessage(&m); DispatchMessageW(&m); }
	if (Hook) { UnhookWindowsHookEx(Hook); AccessibilityShortcuts(false); ResumeShotPeek(); }
	return 0;
}
