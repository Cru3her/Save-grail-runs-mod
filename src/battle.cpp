// Deck-vs-deck battles between two saved runs, on the game's own battle screen.
// Everything that could leave the PC or persist (network, saves, achievements, coins) is blocked while one runs.
#include "mod.hpp"
#include <fstream>
#include <cstring>
#include <set>
#include <psapi.h>
#include <sstream>

bool Hooks_HookScript(const char* name, void* detour, std::atomic<ScriptFn>& orig);
RValue Hooks_CallScript(const char* name, std::initializer_list<RValue> args);
RValue Hooks_CallScriptV(const char* name, std::vector<RValue> a);
fs::path Data_GameSaveDir();

std::atomic<bool> g_ModBattle{ false };     // a mod battle is set up / running
static bool g_Trace = false;                  // debug: log every watched call

// ------------------------------------------------------------------ watched scripts
struct Watch { const char* name; bool blockInBattle; std::atomic<ScriptFn> orig{ nullptr }; int logged = 0; };
static void Battle_Finish(const char* why);
static void Battle_RestartRequested();
static Watch g_Watch[] = {
	// network / persistence: never allowed during a mod battle
	{ "gml_Script_http_send", true }, { "gml_Script_save_game", true }, { "gml_Script_save_update", true },
	{ "gml_Script_save_main", true }, { "gml_Script_save_main_prog", true }, { "gml_Script_achievement_set", true },
	{ "gml_Script_card_unlock_lore", true }, { "gml_Script_save_check_start", true }, { "gml_Script_save_check_end", true },
	{ "gml_Script_coins_add", true }, { "gml_Script_trophy_rewards_check", true },
	// traced only (installed when debug_trace exists)
	{ "gml_Script_metastate_set", false }, { "gml_Script_gamestate_set", false }, { "gml_Script_card_move", false },
	{ "gml_Script_ghost_reset", false }, { "gml_Script_save_data_paste", false }, { "gml_Script_battle_start", false },
	{ "gml_Script_battle_pre_start", false }, { "gml_Script_transition_start", false }, { "gml_Script_event_start", false },
	{ "gml_Script_events_generate", false }, { "gml_Script_load_game_abort", false }, { "gml_Script_card_add_to_deck", false },
	{ "gml_Script_ghost_deck_set_side", false }, { "gml_Script_battle_end", false }, { "gml_Script_battle_get_ghost_pve", false },
	{ "gml_Script_battle_restart", false }, { "gml_Script_load_game", false }, { "gml_Script_event_new", false }, { "gml_Script_map_generate", false },
};
static constexpr int kWatch = sizeof(g_Watch) / sizeof(g_Watch[0]);

static std::string ArgStr(const RValue& v)
{
	double d;
	switch (RV_Kind(v))
	{
	case K_STRING: return "\"" + GM_ReadStr(v).substr(0, 40) + "\"";
	case K_UNDEF: return "undef";
	case K_OBJECT: { std::string t; GM_Guarded([&] { t = GM_ReadStr(GM_StructGet(v, "tag")); }); return "obj" + (t.empty() || t == "<undefined>" ? "" : "(" + t + ")"); }
	case K_ARRAY: { double n = 0; GM_Num(GM_Builtin("array_length", { v }), n); return "arr[" + std::to_string(static_cast<int>(n)) + "]"; }
	default: if (GM_Num(v, d)) { char b[32]; snprintf(b, sizeof b, "%g", d); return b; } return "k" + std::to_string(RV_Kind(v));
	}
}

template <int I>
static RValue* WatchDetour(void* self, void* other, RValue* result, int argc, RValue** argv)
{
	Watch& w = g_Watch[I];
	bool block = w.blockInBattle && g_ModBattle.load();
	if (g_Trace || (block && w.logged < 3))
	{
		if (block) w.logged++;
		std::string a;
		for (int i = 0; i < argc && i < 6; i++) { if (i) a += ", "; a += ArgStr(*argv[i]); }
		Log("[%s] %s(%s)%s", block ? "blocked" : "trace", w.name + 11, a.c_str(), block ? "" : "");
	}
	if (block) { *result = RV_Undef(); return result; }
	// "Continue" on the result screen of a mod battle: go back to Saved runs instead of continuing a run
	if (g_ModBattle.load() && strcmp(w.name, "gml_Script_battle_end") == 0) { Battle_Finish("continue pressed"); *result = RV_Undef(); return result; }
	// "Watch again": the game would reload your real run from disk to replay it; replay the mod battle instead
	if (g_ModBattle.load() && strcmp(w.name, "gml_Script_battle_restart") == 0) { Battle_RestartRequested(); *result = RV_Undef(); return result; }
	// abandoning / ending the "run" from the pause menu during a mod battle: just leave the battle
	if (g_ModBattle.load() && strcmp(w.name, "gml_Script_gamestate_set") == 0 && argc > 0)
	{
		double st = -1; GM_Num(*argv[0], st);
		if (st == 4 || st == 5 || st == 7) { Battle_Finish("run end requested"); *result = RV_Undef(); return result; }
	}
	// never let a real run be loaded while a mod battle is active (saves are blocked then)
	if (g_ModBattle.load() && strcmp(w.name, "gml_Script_load_game") == 0) { Log("[battle] blocked load_game during a mod battle"); Battle_Finish("a run load was attempted"); *result = RV_Undef(); return result; }
	ScriptFn f = w.orig.load();
	if (!f) { *result = RV_Undef(); return result; }
	return f(self, other, result, argc, argv);
}

static bool Needed(const Watch& w)
{
	if (w.blockInBattle || g_Trace) return true;
	for (auto n : { "gml_Script_battle_end", "gml_Script_battle_restart", "gml_Script_load_game", "gml_Script_gamestate_set" })
		if (strcmp(w.name, n) == 0) return true;
	return false;
}

template <int... Is>
static void InstallAll(std::integer_sequence<int, Is...>)
{
	((Needed(g_Watch[Is]) ? (void)Hooks_HookScript(g_Watch[Is].name, reinterpret_cast<void*>(&WatchDetour<Is>), g_Watch[Is].orig) : (void)0), ...);
}

void Battle_InstallHooks()
{
	std::error_code ec;
	g_Trace = GRM_DEBUG_FILE("debug_trace");
	InstallAll(std::make_integer_sequence<int, kWatch>{});
}

// ------------------------------------------------------------------ building the two sides
RValue Hooks_MakeCard(const json& saved);
json SaveShape(const json& j, int kind);
#define CALL Hooks_CallScript

static RValue GmInst() { RValue i{}; i.ptr = GM_Self(); i.kind = K_OBJECT; return i; }
static RValue GmGet(const char* k) { return GM_Builtin("variable_instance_get", { GmInst(), GM_Str(k) }); }
static void GmSet(const char* k, const RValue& v) { GM_Builtin("variable_instance_set", { GmInst(), GM_Str(k), v }); }
static RValue Parse(const json& j) { return GM_Builtin("json_parse", { GM_Str(j.dump().c_str()) }); }
static RValue NewArray() { return GM_Builtin("json_parse", { GM_Str("[]") }); }

// Fill a Ghost (the game's player/opponent object) with a saved run: stats, every card, every trait.
// Mirrors what the game's own load_game does for the player when you continue a run.
static bool FillGhost(RValue g, const json& player, const json& deck, const json& traits, int side)
{
	json p = SaveShape(player, 2);
	bool ok = GM_Guarded([&] { CALL("save_data_paste", { g, Parse(p), RV_Undef() }); });
	GM_Guarded([&] { CALL("ghost_reset", { g, RV_Undef() }); });
	RValue darr = NewArray(), tarr = NewArray();
	int i = 0;
	for (auto& c : deck)
	{
		RValue card = Hooks_MakeCard(c);
		if (RV_Kind(card) != K_OBJECT) continue;
		GM_Builtin("array_push", { darr, card });
		i++;
	}
	for (auto& t : traits)
	{
		if (!t.is_object() || !t.contains("type")) continue;
		RValue tr = RV_Undef();
		GM_Guarded([&] { tr = CALL("trait_new", { RV_Real(t["type"].get<double>()), RV_Real(t.value("level", 0.0)) }); });
		if (RV_Kind(tr) != K_OBJECT) continue;
		GM_Guarded([&] { CALL("save_data_paste", { tr, Parse(SaveShape(t, 1)), RV_Undef() }); });
		GM_Builtin("array_push", { tarr, tr });
	}
	GM_Builtin("variable_struct_set", { g, GM_Str("deck"), darr });
	GM_Builtin("variable_struct_set", { g, GM_Str("traits"), tarr });
	GM_Builtin("variable_struct_set", { g, GM_Str("side"), RV_Real(side) });
	GM_Builtin("variable_struct_set", { g, GM_Str("is_player"), RV_Real(side == 0 ? 1 : 0) });
	if (side == 1)
	{
		// battle_pre_start calls ghost.deck_spawn(ghost) to build an opponent's deck; ours is already built,
		// so point it at a harmless script (re-applying the deck's side)
		GM_Guarded([&] {
			RValue scr = GM_Builtin("asset_get_index", { GM_Str("ghost_deck_set_side") });
			RValue m = GM_Builtin("method", { RV_Undef(), scr });
			GM_Builtin("variable_struct_set", { g, GM_Str("deck_spawn"), m });
		});
		GM_Guarded([&] { CALL("ghost_reset", { g, RV_Undef() }); });
		GM_Guarded([&] { CALL("ghost_deck_set_side", { g }); });   // sets every card's side to 1 (the top)
	}
	else
	{
		GM_Guarded([&] { CALL("ghost_reset", { g, RV_Undef() }); });
		// the bottom deck: every card belongs to side 0, so cards that add cards (Multitool...) add them here
		GM_Guarded([&] {
			double n = 0; GM_Num(GM_Builtin("array_length", { darr }), n);
			for (int k = 0; k < static_cast<int>(n); k++)
				GM_Builtin("variable_struct_set", { GM_Builtin("array_get", { darr, RV_Real(k) }), GM_Str("side"), RV_Real(0) });
		});
	}
	Log("[battle] side %d: %d cards, %zu traits (paste %s)", side, i, traits.size(), ok ? "ok" : "failed");
	return i > 0;
}

static json LoadArchiveSave(const fs::path& f)
{
	std::ifstream rf(f); std::string txt((std::istreambuf_iterator<char>(rf)), {});
	if (txt.rfind("\xEF\xBB\xBF", 0) == 0) txt = txt.substr(3);
	json d = json::parse(txt, nullptr, false); if (d.is_discarded()) return json();
	json rs = d["raw_save"]; if (rs.is_string()) rs = json::parse(rs.get<std::string>(), nullptr, false);
	return rs;
}

// debug: dump every oGameManager variable (shallow) to compare before/after a battle
static void DumpGm(const char* file)
{
	std::error_code ec;
	if (!GRM_DEBUG_FILE("debug_gmdiff")) return;
	GM_Guarded([&] {
		RValue in = GM_Builtin("variable_instance_get_names", { GmInst() });
		double l2 = 0; GM_Num(GM_Builtin("array_length", { in }), l2);
		json gmv = json::object();
		for (int i = 0; i < (int)l2; i++)
		{
			std::string k = GM_ReadStr(GM_Builtin("array_get", { in, RV_Real(i) }));
			if (k.empty()) continue;
			gmv[k] = GM_Dump(GmGet(k.c_str()), 2, 3000);
		}
		std::ofstream(g_ModDir / file) << gmv.dump(1);
	});
}

// ------------------------------------------------------------------ the battle itself
enum BattlePhase { BP_NONE, BP_RUNNING, BP_FINISHING };
static std::atomic<int> g_Phase{ BP_NONE };
static uint64_t g_FinishFrame = 0;
static uint64_t g_SideCheckFrame = 0;
static double g_PrevMetastate = 0;
static RValue g_TutorialSetting{};
static std::atomic<bool> g_WantBrowser{ false };
static std::string g_LastResult;
static std::mutex g_ResultLock;

bool Battle_Active() { return g_ModBattle.load(); }
bool Battle_TakeReopenBrowser() { return g_WantBrowser.exchange(false); }
std::string Battle_LastResult() { std::lock_guard<std::mutex> lk(g_ResultLock); return g_LastResult; }

static void SetAlias(RValue g, const std::string& alias)
{
	if (!alias.empty()) GM_Builtin("variable_struct_set", { g, GM_Str("alias"), GM_Str(alias.c_str()) });
}

static json g_LastA, g_LastB;
static std::atomic<bool> g_Restart{ false };
static void Battle_RestartRequested() { g_Restart = true; }

// Run state a battle changes. It is put back exactly as it was afterwards, so the main menu sees the same
// game it saw before the battle (no stray "current run", battle screen state, tutorial queue...).
static const char* kRestoreVars[] = {
	"player", "battle_ghost", "gamestate", "gamestate_event", "gamestate_next", "gamestate_prev", "gamestate_s", "gamestate_var",
	"cards", "deck", "discard", "events", "events_cur", "event_last", "event_last_prev", "map_events", "map_event_connections",
	"battle_state", "battle_turn", "battle_pre_turn", "battle_skip", "battle_paused", "battle_is_forfeit", "battle_is_tie", "battle_is_replay",
	"battle_replay_done", "battle_resolve", "battle_resolve_queue", "battle_resolve_list", "battle_resolve_count", "battle_resolve_wait",
	"battle_card_draw_wait", "battle_time", "battle_end_val1", "battle_end_val2", "battle_log", "battle_log_height", "battle_log_lines",
	"battle_shuffle_queued", "battle_shuffled_effects", "battle_last_wrath_hit", "battle_total_damage", "battle_visual_poison_val",
	"battle_visual_burn_val", "battle_visual_damage_val", "battle_visual_wrath_val",
	"battle_stats_applied", "battle_stats_applied_self", "battle_stats_cards", "battle_stats_damage", "battle_stats_damage_self",
	"battle_stats_deenergize", "battle_stats_energize", "battle_stats_energy_gained", "battle_stats_energy_used", "battle_stats_not_played",
	"battle_stats_played", "battle_stats_played_echo", "battle_stats_trait_triggers", "battle_stats_traits", "battle_stats_maxhp_gain",
	"battle_stats_regen_total", "battle_stats_crit_triggers", "battle_stats_discard", "battle_stats_blessing", "battle_stats_blessing_absorbed",
	"card_seen", "game_cards_discovered", "hero_portrait_current", "seed", "game_progress",
	"save_local", "shuffle_sickness_val", "metastate_prev", "tut", "tut_queue", "tut_showed", "tutorial_current", "tutorial_show", "hero_games", "play_hero", "settings_tutorial_disabled",
};
static RValue g_Snapshot{};   // kept on the game manager too, so the game's garbage collector keeps the old values alive

// Variables too big to copy quickly are kept by reference instead (the battle replaces them with new objects
// rather than changing them in place). Right after a real run the run's map/events/deck graph is large and shares
// parts all over; copying it through text could take minutes, which froze the game when a battle started
// straight after saving a run. So every copy is size-checked cheaply and the whole snapshot has a time limit.
static std::set<std::string> g_KeptAsIs;

static RValue CloneData(const RValue& v, const char* name, uint64_t deadline)
{
	int k = RV_Kind(v);
	if (k != K_ARRAY && k != K_OBJECT) return v;
	if (g_KeptAsIs.count(name)) return v;
	if (GetTickCount64() > deadline) { g_KeptAsIs.insert(name); return v; }
	RValue c = RV_Undef();
	bool copied = false;
	bool ok = GM_Guarded([&] { copied = GM_DeepCopy(v, c, 4000); });
	if (ok && copied) return c;
	// not plain data, or too big to copy quickly.
	// The battle's own records (battle_log, battle_stats_...) are added to in place by every battle; keeping
	// the same object would let them grow battle after battle. The menu doesn't need them: start them empty.
	if (strcmp(name, "battle_log") == 0 || strncmp(name, "battle_stats", 12) == 0)
	{
		RValue e = RV_Undef();
		GM_Guarded([&] { e = k == K_ARRAY ? GM_Builtin("array_create", { RV_Real(0) }) : GM_Builtin("json_parse", { GM_Str("{}") }); });
		if (RV_Kind(e) == k) return e;
	}
	g_KeptAsIs.insert(name);
	return v;
}

static void SnapshotState()
{
	uint64_t t0 = GetTickCount64(), deadline = t0 + 400;
	g_KeptAsIs.clear();
	GM_Guarded([&] {
		RValue snap = GM_Builtin("json_parse", { GM_Str("{}") });
		int n = 0;
		for (auto name : kRestoreVars)
		{
			double ex = 0; GM_Num(GM_Builtin("variable_instance_exists", { GmInst(), GM_Str(name) }), ex);
			if (!ex) continue;
			GM_Builtin("variable_struct_set", { snap, GM_Str(name), CloneData(GmGet(name), name, deadline) });
			n++;
		}
		GmSet("__grm_snapshot", snap);
		g_Snapshot = snap;
		std::string kept;
		for (auto& k : g_KeptAsIs) kept += (kept.empty() ? "" : ", ") + k;
		PROCESS_MEMORY_COUNTERS pmc{ sizeof pmc }; GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc);
		Log("[battle] remembered %d game variables in %llu ms (game memory %llu MB)%s%s", n, (unsigned long long)(GetTickCount64() - t0),
			(unsigned long long)(pmc.WorkingSetSize >> 20), kept.empty() ? "" : "; kept as is: ", kept.c_str());
	});
}

static void RestoreState()
{
	uint64_t t0 = GetTickCount64(), deadline = t0 + 400;
	GM_Guarded([&] {
		RValue snap = GmGet("__grm_snapshot");
		if (RV_Kind(snap) != K_OBJECT) return;
		int n = 0;
		for (auto name : kRestoreVars)
		{
			double ex = 0; GM_Num(GM_Builtin("variable_struct_exists", { snap, GM_Str(name) }), ex);
			if (!ex) continue;
			RValue sv = CloneData(GM_Builtin("variable_struct_get", { snap, GM_Str(name) }), name, deadline);
			GmSet(name, sv);
			if (g_Trace) Log("[battle] restore %s = %s (now %s)", name, ArgStr(sv).c_str(), ArgStr(GmGet(name)).c_str());
			n++;
		}
		Log("[battle] restored %d game variables in %llu ms", n, (unsigned long long)(GetTickCount64() - t0));
	});
}

// Runs on the game thread. side A = bottom (the "player"), side B = top (the opponent).
static bool Battle_Begin(const json& A, const json& B, bool restart = false)
{
	if (!restart && g_Phase.load() != BP_NONE) return false;
	g_LastA = A; g_LastB = B;
	bool ok = false;
	if (!restart) { DumpGm("gm_before.json"); SnapshotState(); }
	g_ModBattle = true;           // from here on nothing is saved or sent anywhere
	for (auto& w : g_Watch) w.logged = 0;
	g_Phase = BP_RUNNING;
	Log("[battle] starting: %s vs %s", A.value("label", "?").c_str(), B.value("label", "?").c_str());
	GM_Guarded([&] {
		// no first-run tutorial popups in the middle of a mod battle
		if (!restart) g_TutorialSetting = GmGet("settings_tutorial_disabled");
		// the screen we came from (the main menu is 0; 1 is the start-up "Loading..." screen, which waits for a
		// Steam login that already happened - going back there left the game stuck on "Loading...")
		if (!restart) { double ms = 0; GM_Num(GmGet("metastate"), ms); g_PrevMetastate = ms; }
		GmSet("settings_tutorial_disabled", RV_Real(1));
		// a fresh in-memory run (never saved) gives the battle screen everything it expects
		CALL("metastate_set", { RV_Real(2) });
		RValue player = GmGet("player");
		if (RV_Kind(player) != K_OBJECT) { Log("[battle] no player object after metastate_set"); return; }
		if (!FillGhost(player, A["player"], A["deck"], A["traits"], 0)) return;
		SetAlias(player, A.value("label", ""));
		RValue ctor = GM_Builtin("variable_global_get", { GM_Str("Ghost") });
		RValue opp = GM_Builtin("@@NewGMLObject@@", { ctor });
		if (RV_Kind(opp) != K_OBJECT) { Log("[battle] could not create the opponent"); return; }
		if (!FillGhost(opp, B["player"], B["deck"], B["traits"], 1)) return;
		SetAlias(opp, B.value("label", ""));
		GmSet("battle_ghost", opp);
		// a battle event carrying the opponent, then straight to the battle state
		RValue ev = CALL("event_new", { RV_Real(1) });
		GM_Builtin("variable_struct_set", { ev, GM_Str("ghost"), opp });
		GM_Builtin("variable_struct_set", { ev, GM_Str("started"), RV_Real(1) });
		GmSet("gamestate_event", ev);
		CALL("gamestate_set", { RV_Real(3), ev, RV_Real(1) });
		// the battle plays the cards in gm.cards: exactly both decks
		RValue all = NewArray();
		for (RValue gh : { player, opp })
		{
			RValue d = GM_StructGet(gh, "deck"); double n = 0; GM_Num(GM_Builtin("array_length", { d }), n);
			for (int i = 0; i < static_cast<int>(n); i++) GM_Builtin("array_push", { all, GM_Builtin("array_get", { d, RV_Real(i) }) });
		}
		GmSet("cards", all);
		ok = true;
	});
	if (!ok) { Log("[battle] setup failed, going back"); Battle_Finish("setup failed"); }
	return ok;
}

// Leave the battle: back to the main menu, reload progression from disk (nothing was written during the battle),
// then lift the save/network block a little later so nothing queued during the battle slips through.
static void Battle_Finish(const char* why)
{
	if (g_Phase.load() == BP_FINISHING || g_Phase.load() == BP_NONE) return;
	g_Phase = BP_FINISHING;
	Log("[battle] finishing (%s)", why);
	{
		std::string res;
		GM_Guarded([&] {
			double hpA = 0, hpB = 0;
			GM_Num(GM_StructGet(GmGet("player"), "hp"), hpA);
			GM_Num(GM_StructGet(GmGet("battle_ghost"), "hp"), hpB);
			double forfeit = 0, tie = 0;
			GM_Num(GmGet("battle_is_forfeit"), forfeit); GM_Num(GmGet("battle_is_tie"), tie);
			if (forfeit) res = "B";                       // the bottom deck gave up
			else if (tie) res = "draw";
			else res = hpA > 0 && hpB <= 0 ? "A" : hpB > 0 && hpA <= 0 ? "B" : hpA > hpB ? "A" : hpB > hpA ? "B" : "draw";
		});
		std::lock_guard<std::mutex> lk(g_ResultLock); g_LastResult = res;
	}
	double back = g_PrevMetastate;
	if (back < 0 || back == 2) back = 0;
	Log("[battle] back to screen %g", back);
	GM_Guarded([&] { CALL("metastate_set", { RV_Real(back) }); });
	RestoreState();
	g_FinishFrame = 0;   // set on the next step
	g_WantBrowser = true;
}

static std::mutex g_ReqLock;
static json g_ReqA, g_ReqB;
static bool g_ReqPending = false;

void Battle_Request(const json& A, const json& B)
{
	std::lock_guard<std::mutex> lk(g_ReqLock);
	g_ReqA = A; g_ReqB = B; g_ReqPending = true;
}

void Battle_Step(uint64_t frame)
{
	std::error_code ec;
	if (frame == 100 && GRM_DEBUG_FILE("varnames.txt"))
	{
		// debug: map YYC variable slots to names
		std::ifstream nf(g_ModDir / "varnames.txt"); std::string n; json out = json::object();
		while (std::getline(nf, n)) { double h = -1; if (GM_Guarded([&] { GM_Num(GM_Builtin("variable_get_hash", { GM_Str(n.c_str()) }), h); }) && h >= 0) out[std::to_string(static_cast<long long>(h))] = n; }
		std::ofstream(g_ModDir / "varhash.json") << out.dump(0);
		std::ofstream sf(g_ModDir / "slots.bin", std::ios::binary);
		sf.write(reinterpret_cast<const char*>(0x14173a000), 0x20000);
	}
	// debug: pretend the Steam login finished so the full main menu shows in the test setup
	if (GRM_DEBUG_FILE("debug_fakelogin") && frame > 60 && frame % 30 == 0)
	{
		GM_Guarded([&] {
			for (auto k : { "logged_on", "user_created", "steam_connect_check_done", "save_verified", "log_on_attempted" }) GmSet(k, RV_Real(1));
			GmSet("http_error_failed", RV_Real(0));
			GmSet("http_outstanding", NewArray());
			GM_Builtin("variable_global_set", { GM_Str("save_verified"), RV_Real(1) });
		});
	}
	if (frame == 200 && GRM_DEBUG_FILE("debug_msgbox")) MessageBoxW(nullptr, L"ERROR in action number 1\ntest error text", L"Grail test", MB_OK);
	if (frame == 200 && GRM_DEBUG_FILE("debug_hang")) { void* volatile p = nullptr; for (int i = 0; i < 1200; i++) { p = malloc(64); free(p); Sleep(10); } }
	// debug: a battle where side A comes from a live read of the game (like runs saved with "Save run")
	if (frame == 140 && GRM_DEBUG_FILE("debug_livetest"))
	{
		std::ifstream lf(g_ModDir / "debug_livetest"); std::string a, b; std::getline(lf, a); std::getline(lf, b);
		json A = LoadArchiveSave(g_DataDir / "runs" / a), B = LoadArchiveSave(g_DataDir / "runs" / b);
		json L;
		GM_Guarded([&] {
			RValue ctor = GM_Builtin("variable_global_get", { GM_Str("Ghost") });
			RValue g = GM_Builtin("@@NewGMLObject@@", { ctor });
			FillGhost(g, A["player"], A["deck"], A["traits"], 0);
			L = GM_Dump(g, 6, 200000);
		});
		json LA; LA["player"] = L; LA["deck"] = L["deck"]; LA["traits"] = L["traits"]; LA["label"] = "Live A"; B["label"] = "Deck B";
		Log("[livetest] live dump has %zu fields, %zu cards, %zu traits", L.size(), L["deck"].size(), L["traits"].size());
		Battle_Begin(LA, B);
	}
	// debug: jump to the real main menu (the test setup has no Steam login, so it sits on "Loading...")
	if (frame == 120 && GRM_DEBUG_FILE("debug_menu0")) GM_Guarded([&] { CALL("metastate_set", { RV_Real(0) }); });
	// debug: make one run variable a huge shared graph (like the state right after a real run) to test snapshots
	if (frame == 110 && GRM_DEBUG_FILE("debug_bigstate"))
		GM_Guarded([&] {
			RValue node = GM_Builtin("json_parse", { GM_Str("{\"leaf\":1}") });
			for (int i = 0; i < 26; i++)
			{
				RValue up = GM_Builtin("json_parse", { GM_Str("{}") });
				GM_Builtin("variable_struct_set", { up, GM_Str("a"), node });
				GM_Builtin("variable_struct_set", { up, GM_Str("b"), node });
				node = up;
			}
			GmSet("map_events", node);
			{ RValue holder = GM_Builtin("json_parse", { GM_Str("{}") }); GM_Builtin("variable_struct_set", { holder, GM_Str("gm"), GmInst() }); GM_Builtin("variable_struct_set", { holder, GM_Str("me"), holder }); GmSet("event_last_prev", holder); }
			Log("[debug] map_events is now a shared graph worth 2^26 parts as text");
		});
	// debug: let the game draw one card into a picture (debug_drawcard: card type, then up to 15 extra args as numbers)
	if (frame == 150 && GRM_DEBUG_FILE("debug_drawcard"))
	{
		std::ifstream df(g_ModDir / "debug_drawcard"); std::string line;
		int n = 0;
		while (std::getline(df, line))
		{
			if (line.empty() || line[0] == '#') continue;
			std::istringstream is(line); int type = 0; is >> type;
			std::vector<double> extra; double x; while (is >> x) extra.push_back(x);
			GM_Guarded([&] {
				json saved = { { "type", type }, { "level", 1 } };
				RValue card = Hooks_MakeCard(saved);
				RValue surf = GM_Builtin("surface_create", { RV_Real(600), RV_Real(800) });
				GM_Builtin("surface_set_target", { surf });
				GM_Builtin("draw_clear_alpha", { RV_Real(0), RV_Real(0) });
				std::vector<RValue> args{ card };
				for (double e : extra) args.push_back(e == -999 ? RV_Undef() : RV_Real(e));
				bool ok = GM_Guarded([&] { Hooks_CallScriptV("draw_card", args); });
				for (int k = 0; k < 6; k++)
				{
					double t = -1; GM_Num(GM_Builtin("surface_get_target", {}), t);
					if (t < 0) break;
					GM_Builtin("surface_reset_target", {});
				}
				std::string name = "grm_drawcard_" + std::to_string(n) + ".png";
				GM_Builtin("surface_save", { surf, GM_Str(name.c_str()) });
				{
					RValue fin = GmGet("card_surf_final");
					double ex = 0; GM_Num(GM_Builtin("surface_exists", { fin }), ex);
					double w = 0, h = 0; GM_Num(GmGet("card_surf_w"), w); GM_Num(GmGet("card_surf_h"), h);
					Log("[debug] card_surf_final exists=%g size %gx%g scale=%s", ex, w, h, ArgStr(GmGet("card_surf_scale")).c_str());
					if (ex) { std::string fn = "grm_cardsurf_" + std::to_string(n) + ".png"; GM_Builtin("surface_save", { fin, GM_Str(fn.c_str()) });
						std::error_code e3; fs::rename(Data_GameSaveDir() / fn, g_ModDir / fn, e3); }
				}
				GM_Builtin("surface_free", { surf });
				std::error_code ec2; fs::rename(Data_GameSaveDir() / name, g_ModDir / name, ec2);
				Log("[debug] drawcard %d: %s -> %s", n, line.c_str(), ok ? "drawn" : "error");
			});
			n++;
		}
	}
	// debug: start a battle between two archive runs listed in debug_battletest
	if (frame == 140 && GRM_DEBUG_FILE("debug_battletest"))
	{
		std::ifstream lf(g_ModDir / "debug_battletest"); std::string a, b; std::getline(lf, a); std::getline(lf, b);
		json A = LoadArchiveSave(g_DataDir / "runs" / a), B = LoadArchiveSave(g_DataDir / "runs" / b);
		A["label"] = "Deck A"; B["label"] = "Deck B";
		Battle_Begin(A, B);
	}
	{
		json A, B; bool go = false;
		// a rematch can be asked for while the last battle is still being cleaned up: wait for that to finish
		{ std::lock_guard<std::mutex> lk(g_ReqLock); if (g_ReqPending && g_Phase.load() == BP_NONE) { A = g_ReqA; B = g_ReqB; g_ReqPending = false; go = true; } }
		if (go && Battle_Begin(A, B)) g_SideCheckFrame = frame + 90;
	}
	if (g_Restart.exchange(false) && g_Phase.load() == BP_RUNNING) { json A = g_LastA, B = g_LastB; Battle_Begin(A, B, true); }
	int ph = g_Phase.load();
	if (ph == BP_RUNNING && g_SideCheckFrame && frame >= g_SideCheckFrame)
	{
		// once the battle screen is up: which side does each deck's cards say they are on (should be 0 / 1)
		g_SideCheckFrame = 0;
		std::string o;
		GM_Guarded([&] {
			for (const char* who : { "player", "battle_ghost" })
			{
				RValue d = GM_StructGet(GmGet(who), "deck"); double n = 0; GM_Num(GM_Builtin("array_length", { d }), n);
				int c0 = 0, c1 = 0, other = 0;
				for (int i = 0; i < static_cast<int>(n); i++)
				{
					double sd = -1; GM_Num(GM_StructGet(GM_Builtin("array_get", { d, RV_Real(i) }), "side"), sd);
					(sd == 0 ? c0 : sd == 1 ? c1 : other)++;
				}
				char b[96]; snprintf(b, sizeof b, "%s: %d on side 0, %d on side 1, %d other; ", who, c0, c1, other); o += b;
			}
		});
		Log("[battle] card sides - %s", o.c_str());
	}
	// after the Saved runs screen closes: for ~16 s write down what the game is doing, plus two screenshots,
	// so a menu that does not come back can be diagnosed from the log
	if (uint64_t t0 = g_DiagStartMs.load())
	{
		static uint64_t nextLog = 0, lastT0 = 0; static int shots = 0;
		uint64_t now = GetTickCount64();
		if (t0 != lastT0) { lastT0 = t0; nextLog = 0; shots = 0; }
		if (now > t0 + 16000) g_DiagStartMs = 0;
		else if (now >= nextLog)
		{
			nextLog = now + 1000;
			std::string o;
			GM_Guarded([&] {
				for (auto k : { "metastate", "metastate_next", "gamestate", "transition_is_on", "transition_state", "transition_type", "loading_save",
					"main_save_loaded", "pause", "fade_in", "tutorial_show", "tutorial_current", "trophy_reward", "battle_go_to_rewards" })
				{
					double ex = 0; GM_Num(GM_Builtin("variable_instance_exists", { GmInst(), GM_Str(k) }), ex);
					if (!ex) continue;
					std::string v = ArgStr(GmGet(k)); if (v.size() > 40) v = v.substr(0, 40);
					o += std::string(k) + "=" + v + " ";
				}
			});
			HWND gw = Overlay_GameWindow(); POINT cp{}; GetCursorPos(&cp); RECT clip{}; GetClipCursor(&clip);
			CURSORINFO ci{ sizeof ci }; GetCursorInfo(&ci);
			Log("[diag] +%llus frame %llu | %s| fg=%s capture=%p cursor=(%ld,%ld)%s clip=(%ld,%ld,%ld,%ld) input passed=%d kept=%d block=%d over=%d",
				(unsigned long long)((now - t0) / 1000), (unsigned long long)frame, o.c_str(), GetForegroundWindow() == gw ? "game" : "other",
				(void*)GetCapture(), cp.x, cp.y, (ci.flags & CURSOR_SHOWING) ? " shown" : " hidden", clip.left, clip.top, clip.right, clip.bottom,
				g_DiagPassed.load(), g_DiagSwallowed.load(), (int)g_BlockGameInput.load(), (int)g_OverOurWidget.load());
		}
#ifndef GRM_PUBLIC
		if ((shots == 0 && now > t0 + 3000) || (shots == 1 && now > t0 + 12000))
		{
			if (!g_ScreenshotRequested.load())
			{
				shots++;
				g_ScreenshotTarget = g_ModDir / (shots == 1 ? "after_close_1.png" : "after_close_2.png");
				g_ScreenshotRequested = true;
			}
		}
#endif
	}
	if (ph == BP_RUNNING)
	{
		// left the battle some other way (pause menu, forfeit to menu...): clean up the same way
		double ms = -1; GM_Guarded([&] { GM_Num(GmGet("metastate"), ms); });
		if (ms >= 0 && ms != 2) Battle_Finish("left the game screen");
	}
	else if (ph == BP_FINISHING)
	{
		if (!g_FinishFrame) g_FinishFrame = frame;
		if (frame > g_FinishFrame + 90)
		{
			// once more, in case the game touched any of it while leaving the battle screen
			RestoreState();
			GM_Guarded([&] { GmSet("__grm_snapshot", RV_Real(-4)); });
			g_ModBattle = false;
			g_Phase = BP_NONE;
			DumpGm("gm_after.json");
			Log("[battle] done, saves and network back to normal");
		}
	}
	if (frame % 120 == 0 && GRM_DEBUG_FILE("debug_gmdiff"))
	{
		std::string c; GM_Guarded([&] { c = ArgStr(GmGet("cards")) + " metastate=" + ArgStr(GmGet("metastate")) + " gamestate=" + ArgStr(GmGet("gamestate")); });
		Log("[watch] cards=%s", c.c_str());
	}
	if (g_ModBattle && g_Trace && frame % 120 == 0)
	{
		std::string o;
		for (auto k : { "metastate", "gamestate", "battle_state", "battle_turn" }) { std::string v; GM_Guarded([&] { v = ArgStr(GmGet(k)); }); o += std::string(k) + "=" + v + " "; }
		Log("[state] %s", o.c_str());
	}
}
