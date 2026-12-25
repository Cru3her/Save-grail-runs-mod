// Grail Runs mod - shared declarations
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
#include <map>
#include <mutex>
#include <atomic>
#include <filesystem>
#include <functional>
#include "nlohmann/json.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

// developer test switches (empty files named debug_* in GrailRunsMod); compiled out of public builds
#ifdef GRM_PUBLIC
#define GRM_DEBUG_FILE(name) false
#else
#define GRM_DEBUG_FILE(name) std::filesystem::exists(g_ModDir / (name))
#endif
bool Assets_Ensure();
#define GRM_VERSION "1.9.3"

// ---------------------------------------------------------------- GameMaker runtime types
struct RValue
{
	union { double real; int64_t i64; int32_t i32; void* ptr; };
	uint32_t flags;
	uint32_t kind;
};
static_assert(sizeof(RValue) == 16, "RValue must be 16 bytes");

enum : uint32_t { K_REAL = 0, K_STRING = 1, K_ARRAY = 2, K_PTR = 3, K_VEC3 = 4, K_UNDEF = 5, K_OBJECT = 6,
                  K_INT32 = 7, K_VEC4 = 8, K_MATRIX = 9, K_INT64 = 10, K_ACCESSOR = 11, K_NULL = 12, K_BOOL = 13,
                  K_ITERATOR = 14, K_REF = 15 };
static constexpr uint32_t KIND_MASK = 0x00FFFFFF;

struct RefString { const char* thing; int32_t refcount; int32_t size; };

using ScriptFn  = RValue* (*)(void* self, void* other, RValue* result, int argc, RValue** argv);
using EventFn   = void (*)(void* self, void* other);
using BuiltinFn = void (*)(RValue* result, void* self, void* other, int argc, RValue* argv);

inline RValue RV_Undef() { RValue r{}; r.kind = K_UNDEF; return r; }
inline RValue RV_Real(double v) { RValue r{}; r.real = v; r.kind = K_REAL; return r; }
inline uint32_t RV_Kind(const RValue& r) { return r.kind & KIND_MASK; }

// ---------------------------------------------------------------- logging / paths
void Log(const char* fmt, ...);
extern fs::path g_ModDir;      // <game>\GrailRunsMod
extern fs::path g_AssetDir;    // <game>\GrailRunsMod\assets
extern fs::path g_RunsDir;     // Documents\GrailRuns\saved
extern fs::path g_DataDir;     // Documents\GrailRuns
extern fs::path g_GameDir;     // folder with grail.exe

// ---------------------------------------------------------------- gm.cpp
bool GM_Init();                                     // script map + builtins
void* GM_FindScript(const std::string& name);       // address of compiled gml function or nullptr
bool GM_HasBuiltins();
RValue GM_Builtin(const char* name, std::initializer_list<RValue> args);
RValue GM_Str(const char* s);                       // persistent fake string RValue
std::string GM_ReadStr(const RValue& v);            // "" if not a string
bool GM_Num(const RValue& v, double& out);
RValue GM_StructGet(const RValue& obj, const char* name);
bool GM_DeepCopy(const RValue& v, RValue& out, int budget);   // plain data only, never via text
bool GM_TreeFits(const RValue& v, int budget, int* used = nullptr);   // small enough to copy through json_stringify?
bool GM_IsStructLike(const RValue& v);
json GM_Dump(const RValue& v, int maxDepth, int maxNodes);
void GM_SetSelf(void* self, void* other);
void* GM_Self();
void* GM_Other();
// crash guard: runs fn; returns false if an access violation happened inside
bool GM_Guarded(const std::function<void()>& fn);

// ---------------------------------------------------------------- hooks.cpp
bool Hooks_Install();
void Battle_Step(uint64_t frame);
void Battle_InstallHooks();
void Battle_Request(const json& A, const json& B);   // A plays at the bottom, B is the opponent; each {player, deck, traits, label}
bool Battle_Active();
bool Battle_TakeReopenBrowser();
std::string Battle_LastResult();                     // "A", "B" or "draw" for the last mod battle
extern std::atomic<uint64_t> g_Frame;
extern std::atomic<uint64_t> g_EndScreenFrame;     // last frame the run-end screen was drawn
extern std::atomic<uint64_t> g_MenuFrame;          // last frame the main menu was drawn
extern std::atomic<bool> g_BlockGameInput;         // our modal is open: game clicks disabled
extern std::atomic<uint64_t> g_DiagStartMs;         // after the Saved runs screen closes: log what the game does for a while
extern std::atomic<int> g_DiagPassed, g_DiagSwallowed; // input messages given to / kept from the game
extern std::atomic<bool> g_OverOurWidget;          // cursor over one of our buttons
struct GameRect { float x, y, w, h; };
std::vector<GameRect> Hooks_MenuRects();           // game's own clickable rects on the menu
void Hooks_QueueOnGameThread(std::function<void()> fn);
void UI_PlaySound(const char* name, bool once = false);   // play one of the game's sounds (any thread)
bool GetPlayerLive(json& out);
std::string GetRunResult(std::string& ending);   // "Victory" / "Failure" / "" if unknown
void Cards_Request(const std::string& key, const json& deck);   // compute real card values with the game
bool Cards_Get(const std::string& key, std::vector<json>& out);
json RenderLiveDeck();
bool FindBuiltinPublic(const char* name);
void Cards_RequestRun(const std::string& key, const json& player, const json& deck, const json& traits);
bool Cards_GetRun(const std::string& key, json& out);                               // game thread, run-end screen                      // dump get_player(0) (game thread only)

// ---------------------------------------------------------------- names.cpp
struct Names
{
	std::map<int, std::string> cards, traits, enchants, stickers;
};
void Names_Load();
void Names_Save();
Names Names_Get();
void Names_SetCard(int type, const std::string& key);
void Names_SetTrait(int type, const std::string& key);
void Names_SetEnchant(int id, const std::string& key);
void Names_SetSticker(int id, const std::string& key);

// localization (english) from the game's tsv
void Loc_Load();
std::string Loc(const std::string& key, const std::string& fallback = "");
std::string Loc_Clean(const std::string& text);
std::string Loc_FindKey(const std::string& prefix, const std::string& camel);

// ---------------------------------------------------------------- savecache.cpp
void SaveCache_Start();
bool SaveCache_Get(json& out, std::string& when);    // latest decoded save.sav of the current run
bool DecodeGrailSave(const std::string& text, std::string& out);

// ---------------------------------------------------------------- runs.cpp
struct SavedRun
{
	fs::path dir;
	json data;
	std::string id;
};
bool Runs_SaveCurrent(std::string& message);        // game thread
std::vector<SavedRun> Runs_List();
void Runs_Prewarm();                                     // read them ahead of time on a background thread
bool Runs_Delete(const SavedRun& r);
bool Runs_Rename(SavedRun& r, const std::string& name);   // empty name = default
void Runs_ImportArchive();                         // Documents\\GrailRuns\\runs (Run Archive script) -> saved runs
extern std::atomic<bool> g_ScreenshotRequested;
extern fs::path g_ScreenshotTarget;

// ---------------------------------------------------------------- overlay.cpp / ui.cpp
bool Overlay_Install();
HWND Overlay_GameWindow();
void UI_Frame(float clientW, float clientH);        // called inside ImGui frame
bool UI_WantsInput();                               // modal open

struct Tex { void* srv = nullptr; int w = 0, h = 0; };
Tex Tex_Get(const std::string& relPath);            // relative to assets dir, cached
Tex Tex_GetAbs(const fs::path& absPath);
bool Tex_IsLoaded(const fs::path& absPath);
struct ImFont;
extern ImFont* g_FontTitle;
extern ImFont* g_FontBody;
