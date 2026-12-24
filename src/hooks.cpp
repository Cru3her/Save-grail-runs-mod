// Targeted hooks on Grail's compiled GML functions
#include "mod.hpp"
#include <immintrin.h>
#include <fstream>
#include <thread>
#include "safetyhook.hpp"
#include "stb_image_write.h"

std::atomic<uint64_t> g_Frame{ 0 };
std::atomic<DWORD> g_GameThreadId{ 0 };
std::atomic<uint64_t> g_EndScreenFrame{ 0 };
std::atomic<uint64_t> g_MenuFrame{ 0 };
std::atomic<bool> g_BlockGameInput{ false };
std::atomic<bool> g_OverOurWidget{ false };

static std::vector<safetyhook::InlineHook> g_Hooks;

template <typename T>
static T WaitOrig(std::atomic<T>& o)
{
	T f = o.load(std::memory_order_acquire);
	while (!f) { _mm_pause(); f = o.load(std::memory_order_acquire); }
	return f;
}

static std::atomic<ScriptFn> o_loc_get{ nullptr }, o_card_get_name{ nullptr }, o_trait_get_name{ nullptr },
	o_sticker_tt{ nullptr }, o_mouse_on{ nullptr }, o_can_click{ nullptr }, o_menu_draw{ nullptr },
	o_deck_view{ nullptr }, o_stars{ nullptr };
static std::atomic<uint64_t> g_DeckViewFrame{ 0 }, g_StarsFrame{ 0 };
static std::atomic<ScriptFn> o_get_player{ nullptr };
static RValue g_FakePlayer{};          // while rebuilding a saved run, get_player() returns this
static bool g_UseFakePlayer = false;
static std::atomic<bool> g_SawScreenshotLabel{ false };
static std::atomic<EventFn> o_gm_step{ nullptr };

// ---------------------------------------------------------------- harvest contexts (game thread)
struct Ctx { std::vector<std::string> keys; };
static std::vector<Ctx*> g_Ctx;

static RValue* SetBoolResult(RValue* result, bool v)
{
	result->real = v ? 1.0 : 0.0; result->flags = 0; result->kind = K_BOOL;
	return result;
}

static RValue* D_loc_get(void* self, void* other, RValue* result, int argc, RValue** argv)
{
	if (argc >= 1 && argv && argv[0] && RV_Kind(*argv[0]) == K_STRING)
	{
		std::string key = GM_ReadStr(*argv[0]);
		if (key == "label_screenshot") { g_EndScreenFrame = g_Frame.load(); g_SawScreenshotLabel = true; }
		if (!g_Ctx.empty()) g_Ctx.back()->keys.push_back(key);
	}
	return WaitOrig(o_loc_get)(self, other, result, argc, argv);
}

static bool StartsEnds(const std::string& s, const char* pre, const char* suf, std::string& mid)
{
	size_t lp = strlen(pre), ls = strlen(suf);
	if (s.size() <= lp + ls || s.compare(0, lp, pre) != 0 || s.compare(s.size() - ls, ls, suf) != 0) return false;
	mid = s.substr(lp, s.size() - lp - ls);
	return true;
}

static RValue* D_card_get_name(void* self, void* other, RValue* result, int argc, RValue** argv)
{
	Ctx c; g_Ctx.push_back(&c);
	RValue* r = WaitOrig(o_card_get_name)(self, other, result, argc, argv);
	g_Ctx.pop_back();
	if (argc >= 1 && argv && argv[0] && RV_Kind(*argv[0]) == K_OBJECT && !c.keys.empty())
	{
		RValue card = *argv[0];
		GM_Guarded([&] {
			double type = -1, ench = -1;
			GM_Num(GM_StructGet(card, "type"), type);
			GM_Num(GM_StructGet(card, "enchantment"), ench);
			for (auto& k : c.keys)
			{
				std::string mid;
				if (type >= 0 && StartsEnds(k, "card_", "_name", mid)) { Names_SetCard(static_cast<int>(type), mid); break; }
			}
			for (auto& k : c.keys)
			{
				std::string mid;
				if (ench >= 0 && StartsEnds(k, "enchant_", "_card_name", mid)) { Names_SetEnchant(static_cast<int>(ench), mid); break; }
			}
		});
	}
	return r;
}

static RValue* D_trait_get_name(void* self, void* other, RValue* result, int argc, RValue** argv)
{
	Ctx c; g_Ctx.push_back(&c);
	RValue* r = WaitOrig(o_trait_get_name)(self, other, result, argc, argv);
	g_Ctx.pop_back();
	if (argc >= 1 && argv && argv[0] && !c.keys.empty())
	{
		RValue t = *argv[0];
		GM_Guarded([&] {
			double type = -1;
			if (RV_Kind(t) == K_OBJECT) GM_Num(GM_StructGet(t, "type"), type);
			else GM_Num(t, type);
			for (auto& k : c.keys)
			{
				std::string mid;
				if (type >= 0 && StartsEnds(k, "trait_", "_name", mid)) { Names_SetTrait(static_cast<int>(type), mid); break; }
			}
		});
	}
	return r;
}

static RValue* D_sticker_tt(void* self, void* other, RValue* result, int argc, RValue** argv)
{
	Ctx c; g_Ctx.push_back(&c);
	RValue* r = WaitOrig(o_sticker_tt)(self, other, result, argc, argv);
	g_Ctx.pop_back();
	std::vector<std::string> keys;
	for (auto& k : c.keys) { std::string mid; if (StartsEnds(k, "sticker_", "_name", mid)) keys.push_back(mid); }
	if (argc >= 1 && argv && argv[0] && keys.size() == 1)
	{
		RValue a = *argv[0];
		GM_Guarded([&] {
			double id = -1;
			if (GM_Num(a, id)) { Names_SetSticker(static_cast<int>(id), keys[0]); return; }
			if (RV_Kind(a) == K_OBJECT)
			{
				RValue st = GM_StructGet(a, "stickers");
				if (RV_Kind(st) == K_ARRAY)
				{
					double len = 0; GM_Num(GM_Builtin("array_length", { st }), len);
					if (len == 1 && GM_Num(GM_Builtin("array_get", { st, RV_Real(0) }), id))
						Names_SetSticker(static_cast<int>(id), keys[0]);
				}
			}
		});
	}
	return r;
}

// ---------------------------------------------------------------- input blocking + menu tracking
static std::mutex g_RectLock;
static std::vector<GameRect> g_MenuRectsCur, g_MenuRectsLast;
static uint64_t g_RectFrame = 0;

std::vector<GameRect> Hooks_MenuRects()
{
	std::lock_guard<std::mutex> lk(g_RectLock);
	return g_MenuRectsLast;
}

static RValue* D_mouse_on(void* self, void* other, RValue* result, int argc, RValue** argv)
{
	uint64_t f = g_Frame.load();
	if (g_MenuFrame.load() + 1 >= f && argc >= 4 && argv)
	{
		double x, y, w, h;
		if (GM_Num(*argv[0], x) && GM_Num(*argv[1], y) && GM_Num(*argv[2], w) && GM_Num(*argv[3], h))
		{
			std::lock_guard<std::mutex> lk(g_RectLock);
			if (g_RectFrame != f) { g_MenuRectsLast = g_MenuRectsCur; g_MenuRectsCur.clear(); g_RectFrame = f; }
			if (g_MenuRectsCur.size() < 64) g_MenuRectsCur.push_back({ (float)x, (float)y, (float)w, (float)h });
		}
	}
	if (g_BlockGameInput.load() || g_OverOurWidget.load()) return SetBoolResult(result, false);
	return WaitOrig(o_mouse_on)(self, other, result, argc, argv);
}

static RValue* D_can_click(void* self, void* other, RValue* result, int argc, RValue** argv)
{
	if (g_BlockGameInput.load() || g_OverOurWidget.load()) return SetBoolResult(result, false);
	return WaitOrig(o_can_click)(self, other, result, argc, argv);
}

static RValue* D_deck_view(void* self, void* other, RValue* result, int argc, RValue** argv)
{
	uint64_t f = g_Frame.load();
	g_DeckViewFrame = f;
	// fallback end-screen signal (deck view on the starry night background), used only if the
	// "Take screenshot" label lookup is never seen
	if (!g_SawScreenshotLabel.load() && g_StarsFrame.load() + 1 >= f && g_StarsFrame.load() > 0) g_EndScreenFrame = f;
	return WaitOrig(o_deck_view)(self, other, result, argc, argv);
}

static RValue* D_stars(void* self, void* other, RValue* result, int argc, RValue** argv)
{
	g_StarsFrame = g_Frame.load();
	return WaitOrig(o_stars)(self, other, result, argc, argv);
}

static const char* g_ProbeName = nullptr;
static RValue* D_get_player(void* self, void* other, RValue* result, int argc, RValue** argv)
{
	if (g_ProbeName)
	{
		double a = -999; if (argc > 0) GM_Num(*argv[0], a);
		Log("[getplayer] during %s argc=%d arg0=%g kind=%d", g_ProbeName, argc, a, argc > 0 ? RV_Kind(*argv[0]) : -1);
	}
	if (g_UseFakePlayer) { *result = g_FakePlayer; return result; }
	return WaitOrig(o_get_player)(self, other, result, argc, argv);
}

static std::atomic<ScriptFn> o_sound{ nullptr }, o_sound_once{ nullptr };
static bool g_LogSounds = false;
static void LogSound(const char* which, int argc, RValue** argv)
{
	if (!g_LogSounds || argc < 1) return;
	std::string nm; double idx = -1; GM_Num(*argv[0], idx);
	GM_Guarded([&] { nm = GM_ReadStr(GM_Builtin("audio_get_name", { *argv[0] })); });
	std::string rest;
	for (int i = 1; i < argc; i++) { double d = 0; if (GM_Num(*argv[i], d)) rest += " " + std::to_string(d); else rest += " k" + std::to_string(RV_Kind(*argv[i])); }
	Log("[sound] %s(%g=%s%s)", which, idx, nm.c_str(), rest.c_str());
}
static RValue* D_sound(void* self, void* other, RValue* result, int argc, RValue** argv)
{ LogSound("sound", argc, argv); return WaitOrig(o_sound)(self, other, result, argc, argv); }
static RValue* D_sound_once(void* self, void* other, RValue* result, int argc, RValue** argv)
{ LogSound("sound_once", argc, argv); return WaitOrig(o_sound_once)(self, other, result, argc, argv); }

static RValue* D_menu_draw(void* self, void* other, RValue* result, int argc, RValue** argv)
{
	g_MenuFrame = g_Frame.load();
	return WaitOrig(o_menu_draw)(self, other, result, argc, argv);
}

// ---------------------------------------------------------------- game-thread task queue (runs in oGameManager Step)
static std::mutex g_TaskLock;
static std::vector<std::function<void()>> g_Tasks;

void Hooks_QueueOnGameThread(std::function<void()> fn)
{
	std::lock_guard<std::mutex> lk(g_TaskLock);
	g_Tasks.push_back(std::move(fn));
}

static void SelfTest()
{
	if (!GM_HasBuiltins()) { Log("[selftest] no builtin table"); return; }
	bool ok = GM_Guarded([] {
		RValue s = GM_Builtin("json_parse", { GM_Str("{\"type\":7,\"name\":\"probe\",\"list\":[1,2,3]}") });
		double t = -1; GM_Num(GM_StructGet(s, "type"), t);
		std::string n = GM_ReadStr(GM_StructGet(s, "name"));
		json d = GM_Dump(s, 4, 100);
		Log("[selftest] json_parse kind=%u type=%g name=%s dump=%s", RV_Kind(s), t, n.c_str(), d.dump().c_str());
	});
	Log("[selftest] %s", ok ? "completed" : "FAULTED");
}

// Read the game's own lookup tables (oGameManager): card_obj / trait_obj hold the constructor
// for every card / trait type, enchant_tag / sticker_term hold the localization keys.
static void LearnAllNames()
{
	bool ok = GM_Guarded([] {
		RValue inst{}; inst.ptr = GM_Self(); inst.kind = K_OBJECT;
		auto arr = [&](const char* name) { return GM_Builtin("variable_instance_get", { inst, GM_Str(name) }); };
		auto len = [](const RValue& a) { double l = 0; if (RV_Kind(a) == K_ARRAY) GM_Num(GM_Builtin("array_length", { a }), l); return (int)l; };
		auto at = [](const RValue& a, int i) { return GM_Builtin("array_get", { a, RV_Real(i) }); };
		int cards = 0, traits = 0, ench = 0, stick = 0;
		RValue co = arr("card_obj");
		for (int i = 0; i < len(co); i++)
		{
			std::string sn = GM_ReadStr(GM_Builtin("script_get_name", { at(co, i) }));
			if (sn.rfind("Card", 0) != 0) continue;
			std::string key = Loc_FindKey("card_", sn.substr(4));
			if (key.empty()) { std::string k2 = Loc_FindKey("card_card_", sn.substr(4)); if (!k2.empty()) key = "card_" + k2; }
			if (!key.empty()) { Names_SetCard(i, key); cards++; }
			else Log("[names] no localization for card %d %s", i, sn.c_str());
		}
		RValue to = arr("trait_obj");
		for (int i = 0; i < len(to); i++)
		{
			std::string sn = GM_ReadStr(GM_Builtin("script_get_name", { at(to, i) }));
			if (sn.rfind("Trait", 0) != 0) continue;
			std::string key = Loc_FindKey("trait_", sn.substr(5));
			if (!key.empty()) { Names_SetTrait(i, key); traits++; }
		}
		RValue et = arr("enchant_tag");
		for (int i = 0; i < len(et); i++)
		{
			std::string t = GM_ReadStr(at(et, i));
			if (t.rfind("enchant_", 0) == 0 && t != "enchant_none") { Names_SetEnchant(i, t.substr(8)); ench++; }
		}
		RValue st = arr("sticker_term");
		for (int i = 0; i < len(st); i++)
		{
			std::string t = GM_ReadStr(at(st, i));
			if (t.rfind("sticker_", 0) == 0) { Names_SetSticker(i, t.substr(8)); stick++; }
		}
		Log("[names] learned from game tables: %d cards, %d traits, %d enchants, %d stickers", cards, traits, ench, stick);
	});
	if (!ok) Log("[names] reading game tables faulted");
	Names_Save();
}

static RValue CallScript(const char* name, std::initializer_list<RValue> args)
{
	RValue res = RV_Undef();
	auto fn = reinterpret_cast<ScriptFn>(GM_FindScript(std::string("gml_Script_") + name));
	if (!fn) { Log("[script] %s missing", name); return res; }
	std::vector<RValue> a(args);
	std::vector<RValue*> p; for (auto& x : a) p.push_back(&x);
	RValue* r = fn(GM_Self(), GM_Other(), &res, (int)p.size(), p.data());
	return r ? *r : res;
}

// Build a real card with the game's own code (card_new(type, level)), apply the saved permanent
// changes, then read back what the game computes: cost, values, crit, multiplay, info template.
// Every call used here was verified against this game version.
// Read what the game computes for a live card object.
static void ReadCard(const RValue& c, json& out)
{
	double v;
	json vals = json::array();
	for (int i = 0; i < 11; i++)
	{
		v = 0; bool got = false;
		GM_Guarded([&] { got = GM_Num(CallScript("card_get_value", { RV_Real(i), c }), v); });
		vals.push_back(got ? json(v) : json(nullptr));
	}
	out["values"] = vals;
	GM_Guarded([&] { RValue t = GM_StructGet(c, "tag"); if (RV_Kind(t) == K_STRING) out["tag"] = GM_ReadStr(t); });
	GM_Guarded([&] { RValue sp = GM_StructGet(c, "spr"); std::string n = GM_ReadStr(GM_Builtin("sprite_get_name", { sp })); if (!n.empty() && n != "<undefined>") out["sprite"] = n; });
	v = -1; GM_Guarded([&] { if (GM_Num(CallScript("card_cost", { c }), v)) out["cost"] = v; });
	if (!out.contains("cost")) GM_Guarded([&] { if (GM_Num(GM_StructGet(c, "cost"), v)) out["cost"] = v; });
	v = 0; GM_Guarded([&] { if (GM_Num(CallScript("card_get_crit", { c }), v)) out["crit"] = v; });
	v = 0; GM_Guarded([&] { if (GM_Num(CallScript("card_get_multiplay", { c }), v)) out["multiplay"] = v; });
	GM_Guarded([&] { for (auto k : { "amount1", "amount2", "amount3", "amount4", "rarity", "level", "type" }) { double x = 0; if (GM_Num(GM_StructGet(c, k), x)) out[k] = x; } });
	GM_Guarded([&] {
		json fields = json::object();
		RValue names = GM_Builtin("variable_struct_get_names", { c });
		double n = 0; GM_Num(GM_Builtin("array_length", { names }), n);
		for (int i = 0; i < static_cast<int>(n); i++)
		{
			std::string k = GM_ReadStr(GM_Builtin("array_get", { names, RV_Real(i) }));
			if (k.empty()) continue;
			RValue fv = GM_StructGet(c, k.c_str());
			double x; if ((RV_Kind(fv) == K_REAL || RV_Kind(fv) == 7 || RV_Kind(fv) == 10) && GM_Num(fv, x)) fields[k] = x;
		}
		out["fields"] = fields;
	});
	std::string info;
	if (!GM_Guarded([&] { info = GM_ReadStr(CallScript("card_info_get", { c })); }) || info.empty())
		GM_Guarded([&] { info = GM_ReadStr(GM_StructGet(c, "info")); });
	out["info"] = info;
}

// Build a real card with the game's own code (card_new(type, level)), apply the saved permanent
// changes, then read back what the game computes. Every call used here was verified against this
// game version; GML errors inside are caught and the game keeps running.
static json RenderCard(const json& saved)
{
	json out = json::object();
	if (!saved.is_object() || !saved.contains("type") || !saved["type"].is_number()) return out;
	double type = saved["type"].get<double>();
	double level = saved.value("level", 1.0);
	RValue c = RV_Undef();
	if (!GM_Guarded([&] { c = CallScript("card_new", { RV_Real(type), RV_Real(level) }); }) || RV_Kind(c) != K_OBJECT) return out;
	GM_Guarded([&] {
		auto setNum = [&](const char* k) {
			if (saved.contains(k) && saved[k].is_number()) GM_Builtin("variable_struct_set", { c, GM_Str(k), RV_Real(saved[k].get<double>()) }); };
		auto setJson = [&](const char* k) {
			if (!saved.contains(k) || !saved[k].is_array()) return;
			RValue arr = GM_Builtin("json_parse", { GM_Str(saved[k].dump().c_str()) });
			if (RV_Kind(arr) == K_ARRAY) GM_Builtin("variable_struct_set", { c, GM_Str(k), arr }); };
		for (auto k : { "enchantment", "enchantment_original", "crit_add_perm", "multiplay_perm", "cost_perm", "alt" }) setNum(k);
		for (auto k : { "value_add_perm", "stickers" }) setJson(k);
	});
	GM_Guarded([&] { CallScript("card_info_update", { c }); });
	ReadCard(c, out);
	out["level"] = level;
	return out;
}

// At the run-end screen: read the player's real cards (all trait bonuses included).
json RenderLiveDeck()
{
	json out = json::array();
	auto fn = reinterpret_cast<ScriptFn>(GM_FindScript("gml_Script_get_player"));
	if (!fn || !GM_Self()) return out;
	RValue player = RV_Undef();
	GM_Guarded([&] {
		RValue res = RV_Undef(), a0 = RV_Real(0);
		RValue* argv[1] = { &a0 };
		RValue* r = fn(GM_Self(), GM_Other(), &res, 1, argv);
		if (r) player = *r;
	});
	if (RV_Kind(player) != K_OBJECT) return out;
	RValue deck = RV_Undef();
	GM_Guarded([&] { deck = GM_StructGet(player, "deck"); });
	if (RV_Kind(deck) != K_ARRAY) return out;
	double len = 0;
	GM_Guarded([&] { GM_Num(GM_Builtin("array_length", { deck }), len); });
	for (int i = 0; i < static_cast<int>(len); i++)
	{
		RValue c = RV_Undef();
		GM_Guarded([&] { c = GM_Builtin("array_get", { deck, RV_Real(i) }); });
		json o = json::object();
		if (RV_Kind(c) == K_OBJECT) ReadCard(c, o);
		out.push_back(o);
	}
	return out;
}

// Reduce a card / trait / player read live from the game (which includes functions, sprites, nested UI
// structs...) to the fields the game itself writes to its save file. Pasting anything else onto a fresh
// object would overwrite its methods with plain text.
static const char* kCardSaveKeys[] = { "type", "level", "alt", "cost_perm", "crit_add_perm", "crit_index", "effect_applied", "enchantment",
	"enchantment_original", "is_foil", "multiplay_perm", "stickers", "uid_num", "value_add_perm" };
static const char* kTraitSaveKeys[] = { "type", "level" };
static const char* kPlayerSaveKeys[] = { "alias", "card_back", "coins", "ghost_id", "hero", "hud", "is_player", "mana_recovery", "max_traits",
	"maxhp", "maxmana", "maxmana_base", "name", "portrait", "portrait_frame", "rank", "regen_perm", "type", "value_add_perm", "wrath_perm" };

static bool PlainData(const json& v)
{
	if (v.is_string()) { const std::string& s = v.get_ref<const std::string&>(); return !(s.size() > 2 && s.front() == '<' && s.back() == '>'); }
	if (v.is_object()) return false;
	if (v.is_array()) { for (auto& x : v) if (!PlainData(x)) return false; }
	return true;
}

json SaveShape(const json& j, int kind)   // kind: 0 card, 1 trait, 2 player
{
	json out = json::object();
	if (!j.is_object()) return out;
	{ static int raw = -1; if (raw < 0) { std::error_code ec; raw = GRM_DEBUG_FILE("debug_noshape") ? 1 : 0; }
	  if (raw) { json r = j; r.erase("deck"); r.erase("traits"); return r; } }
	auto take = [&](const char* k) { if (j.contains(k) && PlainData(j[k])) out[k] = j[k]; };
	if (kind == 0) for (auto k : kCardSaveKeys) take(k);
	else if (kind == 1) for (auto k : kTraitSaveKeys) take(k);
	else
	{
		for (auto k : kPlayerSaveKeys) take(k);
		// plus anything else the game's own save whitelist names
		if (j.contains("whitelist") && j["whitelist"].is_array())
			for (auto& w : j["whitelist"]) if (w.is_string() && w != "deck" && w != "traits") take(w.get<std::string>().c_str());
	}
	return out;
}

// the way the game itself loads a saved card (load_game): card_new(type) -> save_data_paste(card, saved) -> card_reset(card)
static RValue MakeCardFaithful(const json& saved)
{
	RValue c = RV_Undef();
	if (!saved.is_object() || !saved.contains("type") || !saved["type"].is_number()) return c;
	double type = saved["type"].get<double>();
	if (!GM_Guarded([&] { c = CallScript("card_new", { RV_Real(type) }); }) || RV_Kind(c) != K_OBJECT) return RV_Undef();
	RValue src = GM_Builtin("json_parse", { GM_Str(saved.dump().c_str()) });
	bool p = GM_Guarded([&] { CallScript("save_data_paste", { c, src, RV_Undef() }); });
	bool r = GM_Guarded([&] { CallScript("card_reset", { c }); });
	if (!p || !r) { Log("[faithful] type %g paste=%d reset=%d, using manual build", type, p, r); return RV_Undef(); }
	return c;
}

// fallback: build at the saved level and copy the permanent changes by hand
static RValue MakeCardManual(const json& saved)
{
	RValue c = RV_Undef();
	double type = saved["type"].get<double>(), level = saved.value("level", 1.0);
	if (!GM_Guarded([&] { c = CallScript("card_new", { RV_Real(type), RV_Real(level) }); }) || RV_Kind(c) != K_OBJECT) return RV_Undef();
	GM_Guarded([&] {
		auto setNum = [&](const char* k) {
			if (saved.contains(k) && saved[k].is_number()) GM_Builtin("variable_struct_set", { c, GM_Str(k), RV_Real(saved[k].get<double>()) }); };
		auto setJson = [&](const char* k) {
			if (!saved.contains(k) || !saved[k].is_array()) return;
			RValue arr = GM_Builtin("json_parse", { GM_Str(saved[k].dump().c_str()) });
			if (RV_Kind(arr) == K_ARRAY) GM_Builtin("variable_struct_set", { c, GM_Str(k), arr }); };
		for (auto k : { "enchantment", "enchantment_original", "crit_add_perm", "multiplay_perm", "cost_perm", "alt" }) setNum(k);
		for (auto k : { "value_add_perm", "stickers" }) setJson(k);
	});
	return c;
}

static RValue MakeCard(const json& savedIn)
{
	json saved = SaveShape(savedIn, 0);
	if (!saved.is_object() || !saved.contains("type") || !saved["type"].is_number()) return RV_Undef();
	RValue c = MakeCardFaithful(saved);
	if (RV_Kind(c) != K_OBJECT) c = MakeCardManual(saved);
	return c;
}

RValue Hooks_MakeCard(const json& saved) { return MakeCard(saved); }

static json CardProbe(const RValue& c)
{
	json o;
	auto num = [&](const char* k) { double v = 0; RValue r = GM_StructGet(c, k); if (GM_Num(r, v)) o[k] = v; };
	for (auto k : { "level", "enchantment", "cost", "cost_perm", "cost_temp", "cost_enchant_reduction", "maxhp1", "multiplay_base" }) GM_Guarded([&] { num(k); });
	GM_Guarded([&] { o["tag"] = GM_ReadStr(GM_StructGet(c, "tag")); });
	for (auto sc : { "card_cost", "card_mana_add", "card_mana" }) { double v = -99; bool ok = GM_Guarded([&] { GM_Num(CallScript(sc, { c }), v); }); o[sc] = ok ? json(v) : json("fault"); }
	json vals = json::object();
	static const char* tags[] = { "dmg","burn","poi","heal","shld","en","crit","bleed","regen","shock","wrath" };
	for (int i = 0; i < 11; i++) { double v = 0; GM_Guarded([&] { GM_Num(CallScript("card_get_value", { RV_Real(i), c }), v); }); if (v) vals[tags[i]] = v; }
	o["values"] = vals;
	GM_Guarded([&] { CallScript("card_info_update", { c }); });
	GM_Guarded([&] { o["info"] = GM_ReadStr(CallScript("card_info_get", { c })); });
	return o;
}

// Rebuild a saved run inside the game: real cards, real traits and a stand-in player that owns them,
// then read the numbers the game shows (trait bonuses included). Falls back per value to the card's own number.
static RValue GmInstH() { RValue i{}; i.ptr = GM_Self(); i.kind = K_OBJECT; return i; }

// card_new() registers every new card in the game's global card list (gm.cards). Cards we build only to read
// their numbers must not stay there, so the list is put back to its previous length afterwards.
struct CardListGuard
{
	double before = -1;
	CardListGuard() { GM_Guarded([&] { GM_Num(GM_Builtin("array_length", { GM_Builtin("variable_instance_get", { GmInstH(), GM_Str("cards") }) }), before); }); }
	~CardListGuard()
	{
		if (before < 0) return;
		GM_Guarded([&] {
			RValue arr = GM_Builtin("variable_instance_get", { GmInstH(), GM_Str("cards") });
			double now = 0; GM_Num(GM_Builtin("array_length", { arr }), now);
			if (now > before) GM_Builtin("array_resize", { arr, RV_Real(before) });
		});
	}
};


// ---------------------------------------------------------------- card pictures drawn by the game itself
// The game's draw_card renders a card into its own surface (gm.card_surf_final) before placing it on screen.
// Calling it on a rebuilt card and reading that surface back gives the card exactly as the game shows it.
static RValue g_CardTarget;   // small throwaway target for the final on-screen step
struct CardPicture { fs::path file; int w = 0, h = 0; std::vector<uint8_t> px; };
static bool DrawCardPicture(const RValue& card, CardPicture& out)
{
	bool ok = false;
	GM_Guarded([&] {
		double ex = 0;
		if (RV_Kind(g_CardTarget) == K_REAL) GM_Num(GM_Builtin("surface_exists", { g_CardTarget }), ex);
		if (!ex) g_CardTarget = GM_Builtin("surface_create", { RV_Real(64), RV_Real(64) });
		GM_Builtin("surface_set_target", { g_CardTarget });
		GM_Guarded([&] { CallScript("draw_card", { card, RV_Real(32), RV_Real(32) }); });
		for (int k = 0; k < 6; k++)
		{
			double t = -1; GM_Num(GM_Builtin("surface_get_target", {}), t);
			if (t < 0) break;
			GM_Builtin("surface_reset_target", {});
		}
		RValue inst{}; inst.ptr = GM_Self(); inst.kind = K_OBJECT;
		RValue fin = GM_Builtin("variable_instance_get", { inst, GM_Str("card_surf_final") });
		double fe = 0; GM_Num(GM_Builtin("surface_exists", { fin }), fe);
		if (!fe) return;
		double w = 0, h = 0;
		GM_Num(GM_Builtin("surface_get_width", { fin }), w); GM_Num(GM_Builtin("surface_get_height", { fin }), h);
		if (w < 16 || h < 16 || w > 4096 || h > 4096) return;
		int W = static_cast<int>(w), H = static_cast<int>(h);
		RValue buf = GM_Builtin("buffer_create", { RV_Real(W * H * 4.0), RV_Real(0), RV_Real(1) });
		GM_Builtin("buffer_get_surface", { buf, fin, RV_Real(0) });
		RValue addr = GM_Builtin("buffer_get_address", { buf });
		const uint8_t* px = static_cast<const uint8_t*>(addr.ptr);
		if (px)
		{
			// the card sits in the middle of its surface; keep a fixed frame so every card comes out the same size
			int x0 = W * 12 / 100, x1 = W * 88 / 100, y0 = H * 5 / 100, y1 = H * 885 / 1000;
			int cw = x1 - x0, ch = y1 - y0;
			std::vector<uint8_t> img(static_cast<size_t>(cw) * ch * 4);
			for (int y = 0; y < ch; y++)
				for (int x = 0; x < cw; x++)
				{
					const uint8_t* s = px + (static_cast<size_t>(y + y0) * W + (x + x0)) * 4;
					uint8_t* d = &img[(static_cast<size_t>(y) * cw + x) * 4];
					memcpy(d, s, 4);   // surface memory is RGBA
				}
			out.w = cw; out.h = ch; out.px = std::move(img);
			ok = true;
		}
		GM_Builtin("buffer_delete", { buf });
	});
	return ok;
}

// Saving a picture as PNG is the slow part, so it happens on a worker thread, away from the game.
static bool SaveCardPicture(const CardPicture& p)
{
	std::error_code ec; fs::create_directories(p.file.parent_path(), ec);
	fs::path tmp = p.file; tmp += ".tmp";
	if (!stbi_write_png(tmp.string().c_str(), p.w, p.h, 4, p.px.data(), p.w * 4)) return false;
	fs::rename(tmp, p.file, ec);
	return !ec;
}
static fs::path PicturePath(const std::string& picKey, size_t i) { return g_ModDir / "cache" / "cards" / (picKey + "_" + std::to_string(i) + ".png"); }

// pics receives the pictures that still have to be saved
json RenderRun(const json& player, const json& deck, const json& traits, const std::string& picKey, std::vector<CardPicture>* pics = nullptr)
{
	CardListGuard keepCardList;
	json out; out["cards"] = json::array(); out["traits"] = json::array();
	std::vector<RValue> cards, trs;
	for (auto& c : deck) cards.push_back(MakeCard(c));
	for (auto& t : traits)
	{
		RValue tr = RV_Undef();
		if (t.is_object() && t.contains("type"))
			GM_Guarded([&] { tr = CallScript("trait_new", { RV_Real(t["type"].get<double>()), RV_Real(t.value("level", 0.0)) }); });
		trs.push_back(tr);
	}
	// baseline: each card on its own
	std::vector<json> base;
	for (auto& c : cards) { json o = json::object(); if (RV_Kind(c) == K_OBJECT) { GM_Guarded([&] { CallScript("card_info_update", { c }); }); ReadCard(c, o); if (o.contains("cost")) o["cost_base"] = o["cost"]; } base.push_back(o); }
	// stand-in player: a real Ghost made by the game's own constructor, with the saved fields copied on
	bool havePlayer = false;
	GM_Guarded([&] {
		RValue ctor = GM_Builtin("variable_global_get", { GM_Str("Ghost") });
		RValue fp = GM_Builtin("@@NewGMLObject@@", { ctor });
		if (RV_Kind(fp) != K_OBJECT) return;
		GM_Guarded([&] { CallScript("ghost_reset", { fp }); });
		json pshape = SaveShape(player, 2);
		for (auto& [k, v] : pshape.items())
			{
				if (k == "deck" || k == "traits" || k == "player" || k == "name") continue;
				if (v.is_number() || v.is_boolean()) GM_Builtin("variable_struct_set", { fp, GM_Str(k.c_str()), RV_Real(v.is_boolean() ? (v.get<bool>() ? 1 : 0) : v.get<double>()) });
				else if (v.is_string()) GM_Builtin("variable_struct_set", { fp, GM_Str(k.c_str()), GM_Str(v.get<std::string>().c_str()) });
				else if (v.is_array()) { RValue a = GM_Builtin("json_parse", { GM_Str(v.dump().c_str()) }); if (RV_Kind(a) == K_ARRAY) GM_Builtin("variable_struct_set", { fp, GM_Str(k.c_str()), a }); }
			}
		RValue darr = GM_Builtin("json_parse", { GM_Str("[]") });
		for (auto& c : cards) if (RV_Kind(c) == K_OBJECT) GM_Builtin("array_push", { darr, c });
		RValue tarr = GM_Builtin("json_parse", { GM_Str("[]") });
		for (auto& t : trs) if (RV_Kind(t) == K_OBJECT) GM_Builtin("array_push", { tarr, t });
		GM_Builtin("variable_struct_set", { fp, GM_Str("deck"), darr });
		GM_Builtin("variable_struct_set", { fp, GM_Str("traits"), tarr });
		GM_Builtin("variable_struct_set", { fp, GM_Str("deck_size"), RV_Real(static_cast<double>(cards.size())) });
		// start-of-battle state: full health etc. (traits that scale with current health then match a battle start)
		GM_Guarded([&] { CallScript("ghost_reset", { fp, RV_Undef() }); });
		g_FakePlayer = fp;
		havePlayer = true;
	});
	if (havePlayer && GRM_DEBUG_FILE("debug_getplayer") && cards.size() > 4)
	{
		g_UseFakePlayer = true;
		g_ProbeName = "card_cost(prototype)"; GM_Guarded([&] { CallScript("card_cost", { cards[4] }); });
		g_ProbeName = "card_get_value(9,shockbinders)"; GM_Guarded([&] { CallScript("card_get_value", { RV_Real(9), cards[1] }); });
		g_ProbeName = nullptr;
		g_UseFakePlayer = false;
	}
	if (havePlayer && GRM_DEBUG_FILE("debug_variants") && cards.size() > 1)
	{
		RValue inst{}; inst.ptr = GM_Self(); inst.kind = K_OBJECT;
		RValue darr = GM_StructGet(g_FakePlayer, "deck");
		auto val = [&](const char* tag) {
			double v = -1; g_UseFakePlayer = true;
			GM_Guarded([&] { CallScript("card_info_update", { cards[1] }); });
			bool ok = GM_Guarded([&] { GM_Num(CallScript("card_get_value", { RV_Real(9), cards[1] }), v); });
			for (int a : { -1, 0, 1 })
			{
				double l = -2;
				GM_Guarded([&] { RValue r = a < 0 ? CallScript("player_cards", {}) : CallScript("player_cards", { RV_Real(a) }); if (RV_Kind(r) == K_ARRAY) GM_Num(GM_Builtin("array_length", { r }), l); else l = -100 - RV_Kind(r); });
				double n = -2;
				GM_Guarded([&] { GM_Num(a < 0 ? CallScript("player_cards_count", {}) : CallScript("player_cards_count", { RV_Real(a) }), n); });
				Log("[variants]   player_cards(%d) len=%g  count=%g", a, l, n);
			}
			g_UseFakePlayer = false;
			Log("[variants] %s: shock=%g ok=%d", tag, v, ok);
		};
		val("fake player only");
		for (auto var : { "deck", "cards", "discard" })
		{
			RValue old = GM_Builtin("variable_instance_get", { inst, GM_Str(var) });
			GM_Builtin("variable_instance_set", { inst, GM_Str(var), darr });
			val((std::string("gm.") + var + "=deck").c_str());
			RValue pair = GM_Builtin("json_parse", { GM_Str("[]") });
			GM_Builtin("array_push", { pair, darr });
			GM_Builtin("array_push", { pair, GM_Builtin("json_parse", { GM_Str("[]") }) });
			GM_Builtin("variable_instance_set", { inst, GM_Str(var), pair });
			val((std::string("gm.") + var + "=[deck,[]]").c_str());
			GM_Builtin("variable_instance_set", { inst, GM_Str(var), old });
		}
	}
	for (size_t i = 0; i < cards.size(); i++)
	{
		json o = base[i];
		if (havePlayer && RV_Kind(cards[i]) == K_OBJECT)
		{
			g_UseFakePlayer = true;
			json w = json::object();
			GM_Guarded([&] { CallScript("card_info_update", { cards[i] }); });
			ReadCard(cards[i], w);
			g_UseFakePlayer = false;
			// take the trait-aware number wherever the game computed one
			if (w.contains("values") && o.contains("values"))
				for (size_t k = 0; k < w["values"].size() && k < o["values"].size(); k++)
					if (!w["values"][k].is_null()) o["values"][k] = w["values"][k];
			for (auto key : { "cost", "crit", "multiplay", "fields" }) if (w.contains(key)) o[key] = w[key];
			if (!w.value("info", "").empty()) o["info"] = w["info"];
			o["with_traits"] = true;
		}
		if (!picKey.empty() && pics && RV_Kind(cards[i]) == K_OBJECT)
		{
			// the card exactly as the game draws it (kept on disk, so it is only drawn once)
			fs::path pic = PicturePath(picKey, i);
			std::error_code ec;
			bool have = fs::exists(pic, ec);
			if (!have)
			{
				CardPicture cp; cp.file = pic;
				g_UseFakePlayer = havePlayer; have = DrawCardPicture(cards[i], cp); g_UseFakePlayer = false;
				if (have) pics->push_back(std::move(cp));
			}
			if (have) o["image"] = pic.string();
		}
		out["cards"].push_back(o);
	}
	for (auto& t : trs)
	{
		std::string info;
		if (RV_Kind(t) == K_OBJECT)
		{
			g_UseFakePlayer = havePlayer;
			GM_Guarded([&] { info = GM_ReadStr(CallScript("trait_info", { t })); });
			g_UseFakePlayer = false;
		}
		out["traits"].push_back(info);
	}
	g_UseFakePlayer = false;
	g_FakePlayer = RValue{};
	return out;
}

// Change this only when the way cards are read or drawn changes: it throws away every kept picture, and each run
// is then prepared again the next time it is opened. (It is not the mod version, so updates keep the pictures.)
static const char* kCardCacheFormat = "1.9.1";

// file-name key for a run's card pictures: changes whenever the run or the game build changes
static std::string PictureKey(const std::string& key, const json& player, const json& deck, const json& traits)
{
	std::error_code ec;
	std::string all = key + "|" + player.dump() + "|" + deck.dump() + "|" + traits.dump() + "|" + kCardCacheFormat + "|" +
		std::to_string(fs::file_size(g_GameDir / "data.win", ec));
	char b[32]; snprintf(b, sizeof b, "%016llx", (unsigned long long)std::hash<std::string>{}(all));
	return b;
}

static std::mutex g_RenderLock;
static std::map<std::string, std::vector<json>> g_Rendered;
static std::map<std::string, bool> g_RenderPending;

static std::map<std::string, json> g_RunRendered;
static bool g_ModBattleBusy() { return false; }
static void Cards_RequestRunLater(const std::string& key, const json& player, const json& deck, const json& traits)
{
	{ std::lock_guard<std::mutex> lk(g_RenderLock); g_RenderPending[key] = false; }
	void Cards_RequestRun(const std::string&, const json&, const json&, const json&);
	// re-queue from a short-lived thread so it lands in a later frame
	std::thread([key, player, deck, traits] { Sleep(500); Cards_RequestRun(key, player, deck, traits); }).detach();
}

// A prepared run (numbers, texts) is kept in cache/runs, next to its card pictures, so it is only built once.
static fs::path RunCachePath(const std::string& picKey) { return g_ModDir / "cache" / "runs" / (picKey + ".json"); }
static bool LoadPreparedRun(const std::string& picKey, size_t cards, size_t traits, json& out)
{
	std::ifstream f(RunCachePath(picKey), std::ios::binary);
	if (!f) return false;
	json j = json::parse(f, nullptr, false);
	if (!j.is_object() || !j.contains("cards") || !j["cards"].is_array() || j["cards"].size() != cards ||
		!j.contains("traits") || !j["traits"].is_array() || j["traits"].size() != traits) return false;
	for (size_t i = 0; i < cards; i++)
	{
		if (!j["cards"][i].is_object()) return false;
		fs::path pic = PicturePath(picKey, i);
		std::error_code ec;
		if (!fs::exists(pic, ec)) return false;
		j["cards"][i]["image"] = pic.string();
	}
	out = std::move(j);
	return true;
}
static void SavePreparedRun(const std::string& picKey, json r)
{
	for (auto& c : r["cards"]) { if (!c.is_object() || !c.contains("image")) return; c.erase("image"); }   // incomplete: build it again next time
	std::error_code ec; fs::path file = RunCachePath(picKey), tmp = file; tmp += ".tmp";
	fs::create_directories(file.parent_path(), ec);
	{ std::ofstream o(tmp, std::ios::binary); o << r.dump(-1, ' ', false, json::error_handler_t::replace); if (!o) return; }
	fs::rename(tmp, file, ec);
}

void Cards_RequestRun(const std::string& key, const json& player, const json& deck, const json& traits)
{
	{
		std::lock_guard<std::mutex> lk(g_RenderLock);
		if (g_RunRendered.count(key) || g_RenderPending[key]) return;
		g_RenderPending[key] = true;
	}
	std::string picKey = PictureKey(key, player, deck, traits);
	{
		json ready;
		if (LoadPreparedRun(picKey, deck.size(), traits.size(), ready))
		{
			std::lock_guard<std::mutex> lk(g_RenderLock);
			g_RunRendered[key] = std::move(ready);
			g_RenderPending[key] = false;
			return;
		}
	}
	Hooks_QueueOnGameThread([key, player, deck, traits, picKey] {
		// never build preview cards in the middle of a mod battle: try again once it's over
		if (Battle_Active() || g_ModBattleBusy()) { Cards_RequestRunLater(key, player, deck, traits); return; }
		json r;
		std::vector<CardPicture> pics;
		uint64_t t0 = GetTickCount64();
		bool ok = GM_Guarded([&] { r = RenderRun(player, deck, traits, picKey, &pics); });
		if (!ok || !r.is_object()) { r = json::object(); r["cards"] = json::array(); r["traits"] = json::array(); }
		uint64_t gameMs = GetTickCount64() - t0;
		std::thread([key, picKey, ok, gameMs, r = std::move(r), pics = std::move(pics)]() mutable {
			uint64_t t1 = GetTickCount64();
			size_t failed = 0;
			for (auto& p : pics)
				if (!SaveCardPicture(p)) { failed++; std::string f = p.file.string(); for (auto& c : r["cards"]) if (c.is_object() && c.value("image", "") == f) c.erase("image"); }
			if (ok) SavePreparedRun(picKey, r);
			Log("[cards] prepared run %s: %zu cards, %zu traits, %zu new pictures (%zu failed), game %llu ms, saving %llu ms%s", key.c_str(), r["cards"].size(), r["traits"].size(),
				pics.size(), failed, (unsigned long long)gameMs, (unsigned long long)(GetTickCount64() - t1), ok ? "" : " (fault)");
			std::lock_guard<std::mutex> lk(g_RenderLock);
			g_RunRendered[key] = std::move(r);
			g_RenderPending[key] = false;
		}).detach();
	});
}

bool Cards_GetRun(const std::string& key, json& out)
{
	std::lock_guard<std::mutex> lk(g_RenderLock);
	auto it = g_RunRendered.find(key);
	if (it == g_RunRendered.end()) return false;
	out = it->second;
	return true;
}

void Cards_Request(const std::string& key, const json& deck) { Cards_RequestRun(key, json::object(), deck, json::array()); }

bool Cards_Get(const std::string& key, std::vector<json>& out)
{
	json r;
	if (!Cards_GetRun(key, r)) return false;
	out.clear();
	for (auto& c : r["cards"]) out.push_back(c);
	return true;
}

static void InstallGameThreadHooks();
static void D_gm_step(void* self, void* other)
{
	GM_SetSelf(self, other);
	uint64_t f = ++g_Frame;
	if (f == 1) { g_GameThreadId = GetCurrentThreadId(); InstallGameThreadHooks(); }
	Battle_Step(f);
	if (f == 30) SelfTest();
	if (f == 45) LearnAllNames();
	if (f == 113)
	{
		std::error_code ec;
		if (GRM_DEBUG_FILE("debug_ghostcopy"))
		{
			Log("[ghost] NewGMLObject builtin %s", FindBuiltinPublic("@@NewGMLObject@@") ? "found" : "missing");
			RValue ctorG = RV_Undef(), ctorA = RV_Undef();
			GM_Guarded([&] { ctorG = GM_Builtin("variable_global_get", { GM_Str("Ghost") }); });
			GM_Guarded([&] { ctorA = GM_Builtin("asset_get_index", { GM_Str("Ghost") }); });
			Log("[ghost] global Ghost kind=%d, asset index kind=%d", RV_Kind(ctorG), RV_Kind(ctorA));
			int n = 0;
			for (RValue ctor : { ctorG, ctorA })
			{
				RValue g = RV_Undef();
				bool ok = GM_Guarded([&] { g = GM_Builtin("@@NewGMLObject@@", { ctor }); });
				Log("[ghost] new Ghost via %d ok=%d kind=%d", n, ok, RV_Kind(g));
				if (RV_Kind(g) == K_OBJECT)
				{
					std::ofstream(g_ModDir / ("ghost_new_" + std::to_string(n) + ".json")) << GM_Dump(g, 2, 3000).dump(1);
					RValue g2 = g;
					bool ok2 = GM_Guarded([&] { CallScript("ghost_reset", { g2 }); });
					Log("[ghost] ghost_reset(g) ok=%d", ok2);
					std::ofstream(g_ModDir / ("ghost_reset_" + std::to_string(n) + ".json")) << GM_Dump(g, 2, 3000).dump(1);
				}
				n++;
			}
		}
	}
	if (f == 130 && GRM_DEBUG_FILE("debug_battle1"))
	{
		int n = 0;
		for (RValue arg : { RV_Real(0), RV_Real(1), RV_Real(2), GM_Str("save.sav"), GM_Str("save") })
		{
			RValue r = RV_Undef();
			bool ok = GM_Guarded([&] { r = CallScript("save_game_file_get", { arg }); });
			json d = GM_Dump(r, 1, 400);
			Log("[battle1] save_game_file_get(#%d) ok=%d kind=%d %s", n, ok, RV_Kind(r), d.dump().substr(0, 300).c_str());
			n++;
		}
	}
	if (f == 116)
	{
		std::error_code ec;
		if (GRM_DEBUG_FILE("debug_alltest"))
		{
			json all = json::object();
			for (auto& e : fs::directory_iterator(g_DataDir / "runs", ec))
			{
				std::ifstream rf(e.path()); std::string txt((std::istreambuf_iterator<char>(rf)), {});
				if (txt.rfind("\xEF\xBB\xBF", 0) == 0) txt = txt.substr(3);
				json d = json::parse(txt, nullptr, false); if (d.is_discarded()) continue;
				json rs = d["raw_save"]; if (rs.is_string()) rs = json::parse(rs.get<std::string>(), nullptr, false);
				json runOut;
				GM_Guarded([&] { runOut = RenderRun(rs["player"], rs["deck"], rs["traits"], ""); });
				runOut["deck"] = rs["deck"];
				all[e.path().filename().string()] = runOut;
			}
			std::ofstream(g_ModDir / "alltest_out.json") << all.dump(1);
			Log("[alltest] done");
		}
	}
	if (f == 115)
	{
		std::error_code ec;
		if (GRM_DEBUG_FILE("debug_runtest"))
		{
			std::ifstream df(g_ModDir / "debug_runtest");
			json save = json::parse(df, nullptr, false);
			json r; GM_Guarded([&] { r = RenderRun(save["player"], save["deck"], save["traits"], ""); });
			std::ofstream(g_ModDir / "runtest_out.json") << r.dump(1);
			Log("[runtest] done");
		}
	}
	if (f == 110)
	{
		std::error_code ec;
		if (GRM_DEBUG_FILE("debug_traittest"))
		{
			for (int tt : { 89, 90, 34, 44 })
			{
				RValue t = RV_Undef();
				bool ok = GM_Guarded([&] { t = CallScript("trait_new", { RV_Real(tt), RV_Real(2) }); });
				json d; GM_Guarded([&] { d = GM_Dump(t, 2, 3000); });
				std::string info, info2;
				GM_Guarded([&] { info = GM_ReadStr(CallScript("trait_info", { t })); });
				Log("[traittest] trait_new(%d,2) ok=%d kind=%u info='%s'", tt, ok, RV_Kind(t), info.c_str());
				std::ofstream(g_ModDir / ("trait_" + std::to_string(tt) + ".json")) << d.dump(1);
			}
			Log("[traittest] done");
		}
	}
	if (f == 120)
	{
		std::error_code ec;
		if (GRM_DEBUG_FILE("debug_cardtest"))
		{
			std::ifstream df(g_ModDir / "debug_cardtest");
			json deck = json::parse(df, nullptr, false);
			auto snap = [] {
				RValue inst{}; inst.ptr = GM_Self(); inst.kind = K_OBJECT;
				json j;
				for (auto k : { "card_seen", "card_highest_owned", "game_cards_discovered", "card_stat_added", "card_lore_unlocked" })
					j[k] = GM_Dump(GM_Builtin("variable_instance_get", { inst, GM_Str(k) }), 2, 5000);
				return j; };
			json before; GM_Guarded([&] { before = snap(); });
			if (!deck.is_discarded())
			{
				json r = json::array(); int bad = 0;
				for (auto& c : deck) { json x = RenderCard(c); if (!x.contains("cost") || x.value("info", "").empty()) bad++; r.push_back(x); }
				std::ofstream(g_ModDir / "render_test.json") << r.dump(1);
				json after; GM_Guarded([&] { after = snap(); });
				Log("[cardtest] game state unchanged by rendering: %s", before == after ? "YES" : "NO");
				if (before != after) { std::ofstream(g_ModDir / "state_before.json") << before.dump(); std::ofstream(g_ModDir / "state_after.json") << after.dump(); }
				Log("[cardtest] done, %d failed", bad);
			}
		}
	}
	if (f == 90)
	{
		std::error_code ec;
		if (GRM_DEBUG_FILE("debug_dump_globals"))
		{
			GM_Guarded([] {
				RValue names = GM_Builtin("variable_instance_get_names", { RV_Real(-5) });
				json out = json::object();
				double len = 0; GM_Num(GM_Builtin("array_length", { names }), len);
				Log("[dump] %d globals", (int)len);
				for (int i = 0; i < (int)len; i++)
				{
					std::string k = GM_ReadStr(GM_Builtin("array_get", { names, RV_Real(i) }));
					if (k.empty()) continue;
					RValue v = GM_Builtin("variable_global_get", { GM_Str(k.c_str()) });
					out[k] = GM_Dump(v, 3, 3000);
				}
				std::ofstream o(g_ModDir / "globals_dump.json"); o << out.dump(1);
				RValue inst{}; inst.ptr = GM_Self(); inst.kind = K_OBJECT;
				RValue in = GM_Builtin("variable_instance_get_names", { inst });
				double l2 = 0; GM_Num(GM_Builtin("array_length", { in }), l2);
				Log("[dump] %d gm instance vars", (int)l2);
				json gmv = json::object();
				for (int i = 0; i < (int)l2; i++)
				{
					std::string k = GM_ReadStr(GM_Builtin("array_get", { in, RV_Real(i) }));
					if (k.empty()) continue;
					RValue v = GM_Builtin("variable_instance_get", { inst, GM_Str(k.c_str()) });
					gmv[k] = GM_Dump(v, 3, 4000);
				}
				std::ofstream o2(g_ModDir / "gm_dump.json"); o2 << gmv.dump(1);
			});
		}
	}
	// run queued work, but only ~8 ms of it per frame so the game never stalls (the rest waits for the next frame)
	{
		LARGE_INTEGER fq, t0, t1; QueryPerformanceFrequency(&fq); QueryPerformanceCounter(&t0);
		for (;;)
		{
			std::function<void()> t;
			{
				std::lock_guard<std::mutex> lk(g_TaskLock);
				if (g_Tasks.empty()) break;
				t = std::move(g_Tasks.front());
				g_Tasks.erase(g_Tasks.begin());
			}
			if (!GM_Guarded(t)) Log("[task] a queued task faulted and was skipped");
			QueryPerformanceCounter(&t1);
			if ((t1.QuadPart - t0.QuadPart) * 1000 / fq.QuadPart >= 8) break;
		}
	}
	if (f % 300 == 0) Names_Save();
	WaitOrig(o_gm_step)(self, other);
}

// How the run that just ended went: the game sets good_ending / bad_ending when the Dark Desire is beaten
// ("Victory!" / "Victory?" on the end screen) and neither when it wins ("Failure...").
std::string GetRunResult(std::string& ending)
{
	std::string result;
	if (!GM_Self()) return result;
	GM_Guarded([&] {
		RValue gm{}; gm.ptr = GM_Self(); gm.kind = K_OBJECT;
		double good = 0, bad = 0, eg = 0, eb = 0;
		GM_Num(GM_Builtin("variable_instance_exists", { gm, GM_Str("good_ending") }), eg);
		GM_Num(GM_Builtin("variable_instance_exists", { gm, GM_Str("bad_ending") }), eb);
		if (!eg && !eb) return;
		if (eg) GM_Num(GM_Builtin("variable_instance_get", { gm, GM_Str("good_ending") }), good);
		if (eb) GM_Num(GM_Builtin("variable_instance_get", { gm, GM_Str("bad_ending") }), bad);
		ending = good ? "good" : bad ? "bad" : "";
		result = (good || bad) ? "Victory" : "Failure";
		Log("[runs] end of run: good_ending=%g bad_ending=%g -> %s", good, bad, result.c_str());
	});
	return result;
}

bool GetPlayerLive(json& out)
{
	auto fn = reinterpret_cast<ScriptFn>(GM_FindScript("gml_Script_get_player"));
	if (!fn || !GM_Self()) return false;
	bool got = false;
	GM_Guarded([&] {
		RValue res = RV_Undef();
		RValue a0 = RV_Real(0);
		RValue* argv[1] = { &a0 };
		RValue* r = fn(GM_Self(), GM_Other(), &res, 1, argv);
		if (r && RV_Kind(*r) == K_OBJECT)
		{
			out = GM_Dump(*r, 6, 200000);
			got = out.is_object();
		}
	});
	return got;
}

// ---------------------------------------------------------------- install
template <typename T>
static bool HookOne(const char* name, void* detour, std::atomic<T>& orig, bool required)
{
	void* target = GM_FindScript(name);
	if (!target)
	{
		Log("[hooks] %s not found%s", name, required ? " (REQUIRED)" : "");
		return !required;
	}
	auto h = safetyhook::InlineHook::create(target, detour);
	if (!h)
	{
		Log("[hooks] failed to hook %s", name);
		return !required;
	}
	orig.store(h->original<T>(), std::memory_order_release);
	g_Hooks.push_back(std::move(*h));
	Log("[hooks] hooked %s", name);
	return true;
}

bool Hooks_HookScript(const char* name, void* detour, std::atomic<ScriptFn>& orig) { return HookOne(name, detour, orig, false); }
RValue Hooks_CallScript(const char* name, std::initializer_list<RValue> args) { return CallScript(name, args); }
RValue Hooks_CallScriptV(const char* name, std::vector<RValue> a)
{
	RValue res = RV_Undef();
	auto fn = reinterpret_cast<ScriptFn>(GM_FindScript(std::string("gml_Script_") + name));
	if (!fn) return res;
	std::vector<RValue*> p; for (auto& x : a) p.push_back(&x);
	RValue* r = fn(GM_Self(), GM_Other(), &res, (int)p.size(), p.data());
	return r ? *r : res;
}
void Battle_InstallHooks();
void Battle_Step(uint64_t frame);

extern thread_local bool g_ShNoFreeze;

// Everything except the step hook is installed from the game's own thread on its first step:
// the hooked GML functions only ever run on that thread, so no other thread needs to be frozen
// (freezing them can deadlock if one is suspended while holding a lock).
static void InstallGameThreadHooks()
{
	g_ShNoFreeze = true;
	HookOne("gml_Script_loc_get", reinterpret_cast<void*>(D_loc_get), o_loc_get, false);
	HookOne("gml_Script_card_get_name", reinterpret_cast<void*>(D_card_get_name), o_card_get_name, false);
	HookOne("gml_Script_trait_get_name", reinterpret_cast<void*>(D_trait_get_name), o_trait_get_name, false);
	HookOne("gml_Script_sticker_get_tooltips", reinterpret_cast<void*>(D_sticker_tt), o_sticker_tt, false);
	HookOne("gml_Script_mouse_on", reinterpret_cast<void*>(D_mouse_on), o_mouse_on, false);
	HookOne("gml_Script_can_click", reinterpret_cast<void*>(D_can_click), o_can_click, false);
	HookOne("gml_Script_menu_draw", reinterpret_cast<void*>(D_menu_draw), o_menu_draw, false);
	HookOne("gml_Script_get_player", reinterpret_cast<void*>(D_get_player), o_get_player, false);
	HookOne("gml_Script_draw_deck_view", reinterpret_cast<void*>(D_deck_view), o_deck_view, false);
	HookOne("gml_Script_BG_stars_draw", reinterpret_cast<void*>(D_stars), o_stars, false);
	{ std::error_code ec; g_LogSounds = GRM_DEBUG_FILE("debug_sounds"); }
	if (g_LogSounds)
	{
		HookOne("gml_Script_sound", reinterpret_cast<void*>(D_sound), o_sound, false);
		HookOne("gml_Script_sound_once", reinterpret_cast<void*>(D_sound_once), o_sound_once, false);
	}
	Battle_InstallHooks();
	g_ShNoFreeze = false;
	Log("[hooks] game-thread hooks installed");
}

bool Hooks_Install()
{
	// The step hook must exist: it is where all game-thread work happens (and where the other hooks get installed).
	return HookOne("gml_Object_oGameManager_Step_0", reinterpret_cast<void*>(D_gm_step), o_gm_step, true);
}

// play a game sound through the game's own sound() script, so its volume settings apply
void UI_PlaySound(const char* name, bool once)
{
	std::string n = name;
	Hooks_QueueOnGameThread([n, once] {
		static std::map<std::string, RValue> refs;
		auto it = refs.find(n);
		if (it == refs.end()) it = refs.emplace(n, GM_Builtin("asset_get_index", { GM_Str(n.c_str()) })).first;
		RValue snd = it->second;
		GM_Guarded([&] { CallScript(once ? "sound_once" : "sound", { snd }); });
	});
}

