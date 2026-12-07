// net-fallback: when the internet is gone, join the phone's hotspot; go back to
// Wi-Fi when it works again. Only acts on battery or away from home.
// Settings in net-fallback.ini next to the exe (UTF-16):  Hotspot=  Home=
// Built with w64devkit:
//   gcc -std=c99 -Os -Wall -municode -mwindows -s -o net-fallback.exe net-fallback.c -lwinhttp -lwlanapi -lole32 -loleaut32 -lgdi32
// Flags: --status (write status.txt and exit)  --exit (stop the running copy)
//        --dry (log what it would do, change nothing)  --down (pretend the internet is gone)
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <winhttp.h>
#include <wlanapi.h>
#include <netlistmgr.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <wchar.h>

#define CLASS_NAME    L"NetFallbackWindow"
#define WM_APP_BANNER (WM_APP + 1)
#define BANNER_MS     3000
#define CHECK_MS      5000      // Between internet checks
#define FAILS_NEEDED  2         // Failed checks in a row before switching (~10 s)
#define GRACE_MS      30000     // After start or wake: Wi-Fi is still reconnecting
#define RETRY_MIN_MS  (3 * 60 * 1000)   // On the hotspot: first look for Wi-Fi after this...
#define RETRY_MAX_MS  (30 * 60 * 1000)  // ...doubling up to this

static HWND    Window;
static HANDLE  Wake;            // Set to wake the worker early (quit, resume)
static volatile bool Quit, Resumed;
static bool    Dry, SimDown;
static wchar_t Dir[MAX_PATH], Hotspot[128], Home[128];
static const wchar_t *BannerText;

static void Log(const wchar_t *fmt, ...)
{
	wchar_t path[MAX_PATH], line[600], msg[500];
	swprintf(path, MAX_PATH, L"%ls\\net-fallback.log", Dir);
	WIN32_FILE_ATTRIBUTE_DATA a;
	if (GetFileAttributesExW(path, GetFileExInfoStandard, &a) && a.nFileSizeLow > 256 * 1024) {
		wchar_t old[MAX_PATH]; swprintf(old, MAX_PATH, L"%ls.old", path);
		MoveFileExW(path, old, MOVEFILE_REPLACE_EXISTING);
	}
	va_list ap; va_start(ap, fmt); vswprintf(msg, 500, fmt, ap); va_end(ap);
	SYSTEMTIME t; GetLocalTime(&t);
	swprintf(line, 600, L"%04d-%02d-%02d %02d:%02d:%02d %ls%ls\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, Dry ? L"[dry] " : L"", msg);
	char utf8[1800]; int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof utf8, NULL, NULL);
	HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, 0, NULL);
	if (f == INVALID_HANDLE_VALUE) return;
	DWORD w; WriteFile(f, utf8, n > 0 ? n - 1 : 0, &w, NULL);
	CloseHandle(f);
}

// --- Is there internet? -----------------------------------------------------

typedef enum { NET_OK, NET_PORTAL, NET_DOWN } NetState;

// One small request. A reply with the wrong content is a sign-in page (café, hotel):
// that network needs you, not the hotspot, so it doesn't count as down.
static NetState ProbeHost(const wchar_t *host, const wchar_t *path, const char *expect, DWORD expectStatus)
{
	NetState st = NET_DOWN;
	HINTERNET s = WinHttpOpen(L"net-fallback", WINHTTP_ACCESS_TYPE_NO_PROXY, NULL, NULL, 0);
	if (!s) return st;
	WinHttpSetTimeouts(s, 3000, 3000, 3000, 3000);
	HINTERNET c = WinHttpConnect(s, host, 80, 0);
	HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0) : NULL;
	if (r) {
		DWORD off = WINHTTP_DISABLE_REDIRECTS;
		WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off);
		if (WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL)) {
			DWORD status = 0, len = sizeof status, got = 0;
			WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &len, NULL);
			char body[64] = {0};
			WinHttpReadData(r, body, sizeof body - 1, &got);
			bool ok = status == expectStatus && (!expect || strncmp(body, expect, strlen(expect)) == 0);
			st = ok ? NET_OK : NET_PORTAL;
		}
		WinHttpCloseHandle(r);
	}
	if (c) WinHttpCloseHandle(c);
	WinHttpCloseHandle(s);
	return st;
}

// Two hosts, so one of them being blocked or down isn't taken for "no internet"
static NetState Probe(void)
{
	if (SimDown) return NET_DOWN;
	NetState a = ProbeHost(L"www.msftconnecttest.com", L"/connecttest.txt", "Microsoft Connect Test", 200);
	if (a == NET_OK) return a;
	NetState b = ProbeHost(L"www.gstatic.com", L"/generate_204", NULL, 204);
	if (b == NET_OK) return b;
	return (a == NET_PORTAL || b == NET_PORTAL) ? NET_PORTAL : NET_DOWN;
}

// --- Which networks are we on? ----------------------------------------------
// Windows hides Wi-Fi names and scan results from apps while Location is off, so
// this asks the Network List instead (names like "WiFi 34F" or "WiFi 34F 2").

static int ConnectedNames(wchar_t names[][128], int max)
{
	int n = 0;
	INetworkListManager *m = NULL;
	if (FAILED(CoCreateInstance(&CLSID_NetworkListManager, NULL, CLSCTX_ALL, &IID_INetworkListManager, (void **)&m))) return 0;
	IEnumNetworks *e = NULL;
	if (SUCCEEDED(INetworkListManager_GetNetworks(m, NLM_ENUM_NETWORK_CONNECTED, &e)) && e) {
		INetwork *net; ULONG got;
		while (n < max && IEnumNetworks_Next(e, 1, &net, &got) == S_OK && got == 1) {
			BSTR name = NULL;
			if (SUCCEEDED(INetwork_GetName(net, &name)) && name) { wcsncpy(names[n], name, 127); names[n][127] = 0; n++; SysFreeString(name); }
			INetwork_Release(net);
		}
		IEnumNetworks_Release(e);
	}
	INetworkListManager_Release(m);
	return n;
}

// "WiFi 34F" matches the network names "WiFi 34F" and "WiFi 34F 2"
static bool NameIs(const wchar_t *name, const wchar_t *profile)
{
	size_t len = wcslen(profile);
	if (!len || wcsncmp(name, profile, len) != 0) return false;
	const wchar_t *rest = name + len;
	if (!*rest) return true;
	if (*rest++ != L' ' || !*rest) return false;
	for (; *rest; rest++) if (*rest < L'0' || *rest > L'9') return false;
	return true;
}

static bool OnNetwork(const wchar_t *profile, wchar_t *other, int otherLen)
{
	wchar_t names[8][128]; int n = ConnectedNames(names, 8);
	bool found = false;
	for (int i = 0; i < n; i++) {
		if (NameIs(names[i], profile)) found = true;
		else if (other && !*other) { wcsncpy(other, names[i], otherLen - 1); other[otherLen - 1] = 0; }
	}
	return found;
}

static bool OnBattery(void)
{
	SYSTEM_POWER_STATUS p;
	return GetSystemPowerStatus(&p) && p.ACLineStatus == 0;
}

// --- Wi-Fi actions ----------------------------------------------------------

static bool WlanOpen(HANDLE *h, GUID *iface)
{
	DWORD ver; PWLAN_INTERFACE_INFO_LIST list = NULL;
	if (WlanOpenHandle(2, NULL, &ver, h) != ERROR_SUCCESS) return false;
	bool ok = WlanEnumInterfaces(*h, NULL, &list) == ERROR_SUCCESS && list && list->dwNumberOfItems > 0;
	if (ok) *iface = list->InterfaceInfo[0].InterfaceGuid;
	if (list) WlanFreeMemory(list);
	if (!ok) WlanCloseHandle(*h, NULL);
	return ok;
}

static bool HasProfile(const wchar_t *profile)
{
	HANDLE h; GUID iface; bool found = false;
	if (!WlanOpen(&h, &iface)) return false;
	PWLAN_PROFILE_INFO_LIST list = NULL;
	if (WlanGetProfileList(h, &iface, NULL, &list) == ERROR_SUCCESS && list) {
		for (DWORD i = 0; i < list->dwNumberOfItems; i++) if (wcscmp(list->ProfileInfo[i].strProfileName, profile) == 0) found = true;
		WlanFreeMemory(list);
	}
	WlanCloseHandle(h, NULL);
	return found;
}

static DWORD Join(const wchar_t *profile)
{
	Log(L"connecting to \"%ls\"", profile);
	if (Dry) return ERROR_SUCCESS;
	HANDLE h; GUID iface;
	if (!WlanOpen(&h, &iface)) return ERROR_NOT_FOUND;
	WlanScan(h, &iface, NULL, NULL, NULL); // The phone may have stopped advertising; look again first
	Sleep(3000);
	WLAN_CONNECTION_PARAMETERS p = {0};
	p.wlanConnectionMode = wlan_connection_mode_profile;
	p.strProfile = profile;
	p.dot11BssType = dot11_BSS_type_infrastructure;
	DWORD err = WlanConnect(h, &iface, &p, NULL);
	WlanCloseHandle(h, NULL);
	if (err != ERROR_SUCCESS) Log(L"connect failed, error %lu", err);
	return err;
}

// Leave the hotspot: Windows then joins the best known Wi-Fi in range by itself
static void Leave(void)
{
	if (Dry) return;
	HANDLE h; GUID iface;
	if (!WlanOpen(&h, &iface)) return;
	WlanDisconnect(h, &iface, NULL);
	WlanCloseHandle(h, NULL);
}

static bool WaitOnNetwork(const wchar_t *profile, int seconds)
{
	for (int i = 0; i < seconds && !Quit; i++) {
		if (OnNetwork(profile, NULL, 0)) return true;
		Sleep(1000);
	}
	return false;
}

static void Banner(const wchar_t *text) { PostMessageW(Window, WM_APP_BANNER, 0, (LPARAM)text); }

// --- The watcher ------------------------------------------------------------

static DWORD WINAPI Worker(LPVOID unused)
{
	(void)unused;
	CoInitializeEx(NULL, COINIT_MULTITHREADED);
	int fails = 0, attempts = 0;
	bool ours = false;            // We put the laptop on the hotspot (not Doruk by hand)
	bool lastKnown = false, lastHome = false; // The last network seen since start or wake
	bool toldHome = false;
	ULONGLONG graceUntil = GetTickCount64() + GRACE_MS, retryAt = 0, nextJoin = 0;
	DWORD backoff = RETRY_MIN_MS;
	Log(L"started: hotspot \"%ls\", home \"%ls\"", Hotspot, Home);

	while (!Quit) {
		WaitForSingleObject(Wake, ours ? CHECK_MS * 3 : CHECK_MS);
		if (Quit) break;
		ULONGLONG now = GetTickCount64();
		if (Resumed) { // The laptop may have moved while asleep
			Resumed = false; lastKnown = false; fails = 0;
			graceUntil = now + GRACE_MS;
			Log(L"woke up");
			continue;
		}

		wchar_t other[128] = L"";
		bool onHotspot = OnNetwork(Hotspot, other, 128);
		if (*other) { lastKnown = true; lastHome = NameIs(other, Home); }
		if (ours && !onHotspot) { ours = false; Log(L"no longer on the hotspot"); }
		if (onHotspot && !ours) { fails = 0; continue; } // Doruk's own choice: leave it alone

		if (!ours) {
			NetState st = Probe();
			if (st != NET_DOWN) { if (fails >= FAILS_NEEDED) Log(L"internet is back"); fails = 0; attempts = 0; toldHome = false; continue; }
			if (now < graceUntil || ++fails < FAILS_NEEDED) continue;

			// The condition: on battery OR not at home. A plugged-in laptop doesn't move, so
			// "at home" = the last network it was on (since start or wake) was the home one.
			bool battery = OnBattery(), home = lastKnown && lastHome;
			if (!battery && home) {
				if (!toldHome) { toldHome = true; Log(L"no internet, but plugged in at home: not switching"); }
				continue;
			}
			if (now < nextJoin) continue;
			if (attempts == 0) Log(L"no internet (%ls, %ls): switching to the hotspot", battery ? L"on battery" : L"plugged in", home ? L"at home" : L"not at home");
			attempts++;
			Join(Hotspot);
			if (Dry || WaitOnNetwork(Hotspot, 20)) {
				ours = !Dry; attempts = 0; fails = 0;
				backoff = RETRY_MIN_MS; retryAt = GetTickCount64() + backoff;
				Log(L"on the hotspot");
				Banner(L"No internet: now on the iPhone hotspot");
				if (Dry) nextJoin = GetTickCount64() + 60000;
			} else {
				if (attempts == 1) Banner(L"No internet, and the iPhone hotspot isn't reachable");
				Log(L"hotspot not reachable (try %d)", attempts);
				nextJoin = GetTickCount64() + (attempts < 6 ? 10000 : 30000);
			}
		} else if (now >= retryAt) {
			// On the hotspot: is Wi-Fi back? Step off it for a moment and let Windows try
			Log(L"checking whether Wi-Fi works again");
			Leave();
			bool back = false; wchar_t wifi[128] = L"";
			for (int i = 0; i < 12 && !Quit && !back; i++) {
				Sleep(1000);
				*wifi = 0;
				if (!OnNetwork(Hotspot, wifi, 128) && *wifi && Probe() == NET_OK) back = true;
			}
			if (back) {
				ours = false; fails = 0;
				Log(L"back on \"%ls\"", wifi);
				Banner(L"Wi-Fi works again: left the hotspot");
			} else {
				Join(Hotspot);
				if (WaitOnNetwork(Hotspot, 20)) {
					backoff = backoff * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : backoff * 2;
					retryAt = GetTickCount64() + backoff;
					Log(L"Wi-Fi still not working; next check in %lu min", backoff / 60000);
				} else {
					ours = false; fails = FAILS_NEEDED; attempts = 1; nextJoin = GetTickCount64() + 10000;
					Log(L"could not get back on the hotspot");
				}
			}
		}
	}
	CoUninitialize();
	return 0;
}

// --- Window, banner, start-up -----------------------------------------------

static void ShowBanner(const wchar_t *text)
{
	BannerText = text;
	HDC screen = GetDC(NULL);
	int dpi = GetDeviceCaps(screen, LOGPIXELSX);
	ReleaseDC(NULL, screen);
	int w = MulDiv(380, dpi, 96), h = MulDiv(54, dpi, 96), m = MulDiv(24, dpi, 96);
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
		if (BannerText) DrawTextW(dc, BannerText, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
		SelectObject(dc, old); DeleteObject(f);
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_TIMER: // A banner's time is up
		DestroyWindow(hwnd);
		return 0;
	case WM_APP_BANNER:
		if (hwnd == Window) { ShowBanner((const wchar_t *)lparam); return 0; }
		break;
	case WM_POWERBROADCAST:
		if (hwnd == Window && (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND)) { Resumed = true; SetEvent(Wake); }
		return TRUE;
	case WM_CLOSE:
		if (hwnd == Window) { PostQuitMessage(0); return 0; }
		break;
	}
	return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static void WriteStatus(void)
{
	CoInitializeEx(NULL, COINIT_MULTITHREADED);
	wchar_t names[8][128]; int n = ConnectedNames(names, 8);
	wchar_t text[2000]; int len = 0;
	NetState st = Probe();
	bool battery = OnBattery(), home = false;
	len += swprintf(text + len, 2000 - len, L"internet: %ls\r\npower: %ls\r\n", st == NET_OK ? L"ok" : st == NET_PORTAL ? L"sign-in page" : L"down", battery ? L"battery" : L"plugged in");
	for (int i = 0; i < n; i++) {
		bool h = NameIs(names[i], Home), p = NameIs(names[i], Hotspot);
		home |= h;
		len += swprintf(text + len, 2000 - len, L"connected: \"%ls\"%ls%ls\r\n", names[i], h ? L" (home)" : L"", p ? L" (hotspot)" : L"");
	}
	len += swprintf(text + len, 2000 - len, L"hotspot profile \"%ls\": %ls\r\nhome profile \"%ls\": %ls\r\n", Hotspot, HasProfile(Hotspot) ? L"saved" : L"NOT SAVED", Home, HasProfile(Home) ? L"saved" : L"NOT SAVED");
	len += swprintf(text + len, 2000 - len, L"would switch if the internet dropped now: %ls\r\n", (battery || !home) ? L"yes" : L"no (plugged in at home)");
	wchar_t path[MAX_PATH]; swprintf(path, MAX_PATH, L"%ls\\status.txt", Dir);
	char utf8[6000]; int bytes = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof utf8, NULL, NULL);
	HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
	if (f != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(f, utf8, bytes > 0 ? bytes - 1 : 0, &w, NULL); CloseHandle(f); }
	CoUninitialize();
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR args, int show)
{
	(void)prev; (void)show;
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	GetModuleFileNameW(NULL, Dir, MAX_PATH);
	*wcsrchr(Dir, L'\\') = 0;
	wchar_t ini[MAX_PATH]; swprintf(ini, MAX_PATH, L"%ls\\net-fallback.ini", Dir);
	GetPrivateProfileStringW(L"net-fallback", L"Hotspot", L"", Hotspot, 128, ini);
	GetPrivateProfileStringW(L"net-fallback", L"Home", L"", Home, 128, ini);
	Dry = wcsstr(args, L"--dry"); SimDown = wcsstr(args, L"--down");

	if (wcsstr(args, L"--status")) { WriteStatus(); return 0; }
	HWND running = FindWindowW(CLASS_NAME, L"net-fallback");
	if (wcsstr(args, L"--exit")) { if (running) PostMessageW(running, WM_CLOSE, 0, 0); return 0; }
	if (running) return 0;
	if (!*Hotspot) { Log(L"no Hotspot= in net-fallback.ini: nothing to do"); return 1; }

	WNDCLASSW wc = {0};
	wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = CLASS_NAME;
	wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
	RegisterClassW(&wc);
	Window = CreateWindowExW(WS_EX_TOOLWINDOW, CLASS_NAME, L"net-fallback", WS_POPUP, 0, 0, 0, 0, NULL, NULL, inst, NULL);
	Wake = CreateEventW(NULL, FALSE, FALSE, NULL);
	HANDLE worker = CreateThread(NULL, 0, Worker, NULL, 0, NULL);

	for (MSG m; GetMessageW(&m, NULL, 0, 0) > 0;) { TranslateMessage(&m); DispatchMessageW(&m); }
	Quit = true; SetEvent(Wake);
	WaitForSingleObject(worker, 5000);
	Log(L"stopped");
	return 0;
}
