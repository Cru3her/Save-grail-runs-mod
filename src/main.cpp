// Grail Runs mod - entry point (loaded by the game through a version.dll proxy)
#include "mod.hpp"
#include <shlobj.h>
#include <psapi.h>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <thread>
#include <chrono>

fs::path g_ModDir, g_AssetDir, g_RunsDir, g_DataDir, g_GameDir;
static std::mutex g_LogLock;

void Log(const char* fmt, ...)
{
	char buf[2048];
	va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
	std::lock_guard<std::mutex> lk(g_LogLock);
	FILE* f = _wfopen((g_ModDir / L"log.txt").c_str(), L"a");
	if (!f) return;
	time_t t = time(nullptr); tm lt{}; localtime_s(&lt, &t);
	fprintf(f, "%02d:%02d:%02d %s\n", lt.tm_hour, lt.tm_min, lt.tm_sec, buf);
	fclose(f);
}

static BOOL CALLBACK FindMain(HWND h, LPARAM lp)
{
	DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
	if (pid == GetCurrentProcessId() && IsWindowVisible(h) && GetWindow(h, GW_OWNER) == nullptr) { *reinterpret_cast<HWND*>(lp) = h; return FALSE; }
	return TRUE;
}

extern std::atomic<uint64_t> g_Frame;
extern std::atomic<DWORD> g_GameThreadId;
std::string GM_NameForAddress(const void* addr);
std::string GM_StackNote();

// If the game stops advancing frames, write down where its main thread is stuck (for bug reports).
// If the game stops advancing frames, write down where its main thread is stuck (for bug reports).
// While the game thread is suspended nothing here may allocate memory or take a lock (the game thread
// might be holding the heap lock): copy the raw stack into a fixed buffer, resume, then look at it.
static uintptr_t g_WdStack[4096];

// A game stuck in a message box (GameMaker's error dialog) behind its own full-screen window looks frozen.
// Find any other visible window of this process, write its text to the log and bring it to the front.
static bool g_DlgFound = false;
static BOOL CALLBACK DlgChildText(HWND c, LPARAM p)
{
	wchar_t t[1024]; int n = InternalGetWindowText(c, t, 1024);   // never sends a message (the owner may be hung)
	if (n > 0) { char u[3072]; WideCharToMultiByte(CP_UTF8, 0, t, -1, u, sizeof u, nullptr, nullptr); auto* s = reinterpret_cast<std::string*>(p); *s += " | "; *s += u; }
	return TRUE;
}
static BOOL CALLBACK DlgFind(HWND h, LPARAM p)
{
	DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
	if (pid != GetCurrentProcessId() || !IsWindowVisible(h) || h == reinterpret_cast<HWND>(p)) return TRUE;
	wchar_t cls[64] = {}; GetClassNameW(h, cls, 64);
	if (wcscmp(cls, L"IME") == 0 || wcscmp(cls, L"MSCTFIME UI") == 0) return TRUE;
	std::string text; wchar_t t[512]; int n = InternalGetWindowText(h, t, 512);
	if (n > 0) { char u[1536]; WideCharToMultiByte(CP_UTF8, 0, t, -1, u, sizeof u, nullptr, nullptr); text = u; }
	EnumChildWindows(h, DlgChildText, reinterpret_cast<LPARAM>(&text));
	char c8[128]; WideCharToMultiByte(CP_UTF8, 0, cls, -1, c8, sizeof c8, nullptr, nullptr);
	Log("[watchdog] window open: class %s: %s", c8, text.c_str());
	g_DlgFound = true;
	// asynchronous: a window whose thread is stuck must not stall the watchdog too
	SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE);
	return TRUE;
}
extern HWND Overlay_GameWindow();
static void ShowDialogs()
{
	HWND game = Overlay_GameWindow();
	g_DlgFound = false;
	EnumWindows(DlgFind, reinterpret_cast<LPARAM>(game));
	if (g_DlgFound && game) ShowWindowAsync(game, SW_MINIMIZE);   // get the game out of the way of its own dialog
}
static DWORD WINAPI WatchdogThread(LPVOID)
{
	uint64_t last = 0; int still = 0, reports = 0;
	for (;;)
	{
		Sleep(500);
		uint64_t f = g_Frame.load();
		if (f == 0 || f != last)
		{
			if (reports) Log("[watchdog] game running again (frame %llu)", (unsigned long long)f);
			last = f; still = 0; reports = 0; continue;
		}
		++still;
		// report after 6 s, then every 10 s while it stays stuck (shows whether it is busy or truly stuck)
		if (still < 12 || (still - 12) % 20 != 0 || reports >= 6) continue;
		reports++;
		// let the mouse leave the game window so the PC stays usable even if the game is stuck
		ClipCursor(nullptr);
		DWORD tid = g_GameThreadId.load();
		HANDLE th = tid ? OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, tid) : nullptr;
		CONTEXT ctx{}; ctx.ContextFlags = CONTEXT_FULL;
		int words = 0; bool got = false;
		if (th && SuspendThread(th) != (DWORD)-1)
		{
			got = GetThreadContext(th, &ctx) != FALSE;
			if (got)
			{
				// ReadProcessMemory copies without touching the heap and fails safely at the stack's end
				SIZE_T n = 0;
				for (words = 0; words < 4096; words += 256)
					if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(ctx.Rsp + words * 8), g_WdStack + words, 256 * 8, &n)) break;
			}
			ResumeThread(th);
		}
		if (th) CloseHandle(th);
		std::string where;
		if (got)
		{
			HMODULE exe = GetModuleHandleW(nullptr);
			auto rel = [&](uintptr_t a) { char b[48]; snprintf(b, sizeof b, "exe+%llx", (unsigned long long)(a - reinterpret_cast<uintptr_t>(exe))); return std::string(b); };
			where += "rip=" + rel(ctx.Rip) + " " + GM_NameForAddress(reinterpret_cast<void*>(ctx.Rip));
			// return addresses inside the game's code, innermost first
			MODULEINFO mi{}; GetModuleInformation(GetCurrentProcess(), exe, &mi, sizeof mi);
			uintptr_t lo = reinterpret_cast<uintptr_t>(exe), hi = lo + mi.SizeOfImage;
			int found = 0;
			for (int i = 0; i < words && found < 40; i++)
			{
				uintptr_t v = g_WdStack[i];
				if (v <= lo || v >= hi) continue;
				std::string n = GM_NameForAddress(reinterpret_cast<void*>(v));
				where += " | " + rel(v) + (n.empty() ? "" : " " + n);
				found++;
			}
		}
		PROCESS_MEMORY_COUNTERS pmc{ sizeof pmc }; GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc);
		Log("[watchdog] game not responding at frame %llu (%d s, memory %llu MB): %s  GML stack: %s", (unsigned long long)f, still / 2,
			(unsigned long long)(pmc.WorkingSetSize >> 20), where.c_str(), GM_StackNote().c_str());
		if (reports == 1) ShowDialogs();
	}
}


// Everything the mod relies on in the game's code. If a Grail update renamed or removed any of it, the mod stays off
// rather than calling into something it does not understand.
static bool GameLooksCompatible()
{
	static const char* need[] = {
		"gml_Object_oGameManager_Step_0", "gml_Script_battle_end", "gml_Script_battle_restart", "gml_Script_can_click",
		"gml_Script_card_get_name", "gml_Script_card_get_value", "gml_Script_card_info_get", "gml_Script_card_new",
		"gml_Script_card_reset", "gml_Script_event_new", "gml_Script_gamestate_set", "gml_Script_get_player",
		"gml_Script_ghost_deck_set_side", "gml_Script_ghost_reset", "gml_Script_http_send", "gml_Script_load_game",
		"gml_Script_loc_get", "gml_Script_menu_draw", "gml_Script_metastate_set", "gml_Script_mouse_on",
		"gml_Script_save_check_end", "gml_Script_save_check_start", "gml_Script_save_data_paste", "gml_Script_save_game",
		"gml_Script_save_main", "gml_Script_save_main_prog", "gml_Script_save_update", "gml_Script_trait_get_name",
		"gml_Script_trait_new", "gml_Script_achievement_set", "gml_Script_coins_add", "gml_Script_trophy_rewards_check",
		"gml_Script_card_unlock_lore", "gml_Script_sound",
	};
	bool ok = true;
	for (auto n : need) if (!GM_FindScript(n)) { Log("[compat] the game no longer has %s", n); ok = false; }
	std::error_code ec;
	auto exeSize = fs::file_size(g_GameDir / "grail.exe", ec);
	if (exeSize != 26036736ull)
		Log("[compat] this is a different Grail build than the mod was made for (v1.5.0). If anything misbehaves, "
			"create an empty file named \"disabled\" in the GrailRunsMod folder and wait for an updated mod.");
	return ok;
}

static DWORD WINAPI InitThread(LPVOID)
{
	Log("==== Grail Runs mod %s starting ====", GRM_VERSION);
	HWND wnd = nullptr;
	for (int i = 0; i < 1200 && !wnd; i++) { EnumWindows(FindMain, reinterpret_cast<LPARAM>(&wnd)); if (!wnd) Sleep(100); }
	if (!wnd) { Log("game window never appeared - mod idle"); return 0; }
	Sleep(1500);
	std::error_code ec;
	fs::create_directories(g_RunsDir, ec);
	Names_Load();
	Loc_Load();
	if (!GM_Init()) { Log("GML function map failed - mod disabled"); return 0; }
	if (!GameLooksCompatible()) { Log("this Grail version does not match the mod - mod switched off"); return 0; }
	if (!Hooks_Install()) { Log("required hooks missing (game updated?) - mod disabled"); return 0; }
	SaveCache_Start();
	Runs_Prewarm();
	Assets_Ensure();
	if (!Overlay_Install()) Log("overlay unavailable - buttons will not show");
	Log("init complete");
	if (HANDLE w = CreateThread(nullptr, 0, WatchdogThread, nullptr, 0, nullptr)) CloseHandle(w);
	return 0;
}

void Mod_Start(HMODULE self)
{
	wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
	fs::path exePath(exe);
	std::wstring name = exePath.filename().wstring();
	for (auto& c : name) c = towlower(c);
	if (name != L"grail.exe") return;
	g_GameDir = exePath.parent_path();
	g_ModDir = g_GameDir / L"GrailRunsMod";
	g_AssetDir = g_ModDir / L"assets";
	PWSTR docs = nullptr;
	if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs))) { g_DataDir = fs::path(docs) / L"GrailRuns"; CoTaskMemFree(docs); }
	else g_DataDir = g_ModDir / L"data";
	g_RunsDir = g_DataDir / L"saved";
	std::error_code ec;
	fs::create_directories(g_ModDir, ec);
	fs::create_directories(g_DataDir, ec);
	(void)self;
	if (fs::exists(g_ModDir / L"disabled", ec)) return;
	HANDLE t = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
	if (t) CloseHandle(t);
}
