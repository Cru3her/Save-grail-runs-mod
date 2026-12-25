// UI: "Save run" button (run-end screen), "Saved runs" button (main menu), saved-runs browser
#include "mod.hpp"
#include <cmath>
#include <fstream>
#include <ctime>
#include <unordered_map>
#include <algorithm>
#include <set>
#include <cstring>
#include "imgui.h"
#include "imgui_internal.h"

// ------------------------------------------------------------------ palette (sampled from Grail's UI)
static const ImU32 C_INK = IM_COL32(59, 36, 22, 255);
static const ImU32 C_INK_SOFT = IM_COL32(110, 80, 58, 255);
static const ImU32 C_PARCH = IM_COL32(243, 227, 195, 255);
static const ImU32 C_PARCH_DARK = IM_COL32(222, 199, 158, 255);
static const ImU32 C_NIGHT = IM_COL32(22, 19, 48, 236);
static const ImU32 C_NIGHT_SOLID = IM_COL32(31, 27, 64, 255);
static const ImU32 C_GOLD = IM_COL32(242, 193, 78, 255);
static const ImU32 C_GREEN = IM_COL32(84, 160, 74, 255);
static const ImU32 C_RED = IM_COL32(204, 66, 66, 255);
static const ImU32 C_WHITE = IM_COL32(255, 255, 255, 255);

// ------------------------------------------------------------------ layout: Grail draws its GUI in a 1280x720 space
static float S = 1, OX = 0, OY = 0;
static ImVec2 L(float x, float y) { return ImVec2(OX + x * S, OY + y * S); }
static float Ls(float v) { return v * S; }

static ImTextureID TID(const Tex& t) { return (ImTextureID)(intptr_t)t.srv; }

// ------------------------------------------------------------------ drawing helpers
static void NineSlice(ImDrawList* dl, const Tex& t, ImVec2 a, ImVec2 b, float border, float scale, ImU32 tint = C_WHITE)
{
	if (!t.srv) { dl->AddRectFilled(a, b, C_PARCH, 6 * scale); dl->AddRect(a, b, C_INK, 6 * scale, 0, 2 * scale); return; }
	float bw = border / t.w, bh = border / t.h, d = border * scale;
	float xs[4] = { a.x, a.x + d, b.x - d, b.x }, ys[4] = { a.y, a.y + d, b.y - d, b.y };
	float us[4] = { 0, bw, 1 - bw, 1 }, vs[4] = { 0, bh, 1 - bh, 1 };
	for (int y = 0; y < 3; y++)
		for (int x = 0; x < 3; x++)
			dl->AddImage(TID(t), ImVec2(xs[x], ys[y]), ImVec2(xs[x + 1], ys[y + 1]), ImVec2(us[x], vs[y]), ImVec2(us[x + 1], vs[y + 1]), tint);
}

static void Image(ImDrawList* dl, const Tex& t, ImVec2 a, ImVec2 b, ImU32 tint = C_WHITE)
{
	if (t.srv) dl->AddImage(TID(t), a, b, ImVec2(0, 0), ImVec2(1, 1), tint);
}

// fit image inside box keeping aspect, centered
static void ImageFit(ImDrawList* dl, const Tex& t, ImVec2 a, ImVec2 b, ImU32 tint = C_WHITE)
{
	if (!t.srv || t.w == 0 || t.h == 0) return;
	float bw = b.x - a.x, bh = b.y - a.y;
	float s = std::min(bw / t.w, bh / t.h);
	float w = t.w * s, h = t.h * s;
	ImVec2 p(a.x + (bw - w) / 2, a.y + (bh - h) / 2);
	dl->AddImage(TID(t), p, ImVec2(p.x + w, p.y + h), ImVec2(0, 0), ImVec2(1, 1), tint);
}

static float TitlePx(float em) { return em * 78.f / 40.f * S; }
static float BodyPx(float em) { return em * 48.f / 20.f * S; }

static ImVec2 TextSize(ImFont* f, float px, const std::string& s, float wrap = 0)
{
	if (!f) f = ImGui::GetFont();
	return f->CalcTextSizeA(px, FLT_MAX, wrap, s.c_str());
}

// align: 0 left, 1 center, 2 right (horizontal); vertically centered on y
static void Text(ImDrawList* dl, ImFont* f, float px, ImVec2 pos, ImU32 col, const std::string& s, int align = 0, float wrap = 0)
{
	if (!f) f = ImGui::GetFont();
	ImVec2 sz = TextSize(f, px, s, wrap);
	float x = pos.x - (align == 1 ? sz.x / 2 : align == 2 ? sz.x : 0);
	dl->AddText(f, px, ImVec2(x, pos.y - sz.y / 2), col, s.c_str(), nullptr, wrap);
}

static std::string Pascal(const std::string& key)
{
	std::string out; bool up = true;
	for (char c : key)
	{
		if (c == '_' || c == '-' || c == ' ') { up = true; continue; }
		out += up ? static_cast<char>(toupper(static_cast<unsigned char>(c))) : c;
		up = false;
	}
	return out;
}

static std::string Norm(std::string s)
{
	std::string o;
	for (char c : s) if (isalnum(static_cast<unsigned char>(c))) o += static_cast<char>(tolower(static_cast<unsigned char>(c)));
	return o;
}

// sprite index: normalized name -> relative path
static std::unordered_map<std::string, std::string> g_SpriteIndex;
static void BuildSpriteIndex()
{
	if (!g_SpriteIndex.empty()) return;
	for (const char* sub : { "cards", "traits", "portraits", "ui" })
	{
		std::error_code ec;
		for (auto& e : fs::directory_iterator(g_AssetDir / sub, ec))
			g_SpriteIndex[Norm(e.path().stem().string())] = std::string(sub) + "/" + e.path().filename().string();
	}
	g_SpriteIndex["_"] = "";
}
static Tex Sprite(const std::string& name)
{
	BuildSpriteIndex();
	auto it = g_SpriteIndex.find(Norm(name));
	return it == g_SpriteIndex.end() ? Tex{} : Tex_Get(it->second);
}
static Tex UI(const std::string& name, int frame = 0) { return Tex_Get("ui/" + name + "_" + std::to_string(frame) + ".png"); }
// the game draws its own cursor underneath anything the mod draws, so draw it again on top
static void DrawGameCursor()
{
	Tex cur = UI("sUICursor", 0);
	ImVec2 m = ImGui::GetIO().MousePos;
	if (cur.srv && m.x > -1000) ImGui::GetForegroundDrawList()->AddImage(TID(cur), ImVec2(m.x - 4 * S, m.y - 4 * S), ImVec2(m.x + 19 * S, m.y + 19 * S));
}

// did this run beat the Dark Desire (the end screen said "Victory")?
static bool BeatDarkDesire(const json& run)
{
	auto it = run.find("summary");
	return it != run.end() && it->is_object() && it->value("result", "") == "Victory";
}
// the golden grail, pinned to the top-right corner of a portrait frame
static void GrailBadge(ImDrawList* dl, ImVec2 portraitA, ImVec2 portraitB, float size)
{
	Tex g = UI("sGrail", 0);
	if (!g.srv) return;
	ImVec2 c(portraitB.x - Ls(4), portraitA.y + Ls(4));
	dl->AddCircleFilled(c, Ls(size * 0.55f), IM_COL32(52, 46, 70, 235));
	dl->AddCircle(c, Ls(size * 0.55f), C_GOLD, 0, Ls(2));
	ImageFit(dl, g, ImVec2(c.x - Ls(size * 0.42f), c.y - Ls(size * 0.44f)), ImVec2(c.x + Ls(size * 0.42f), c.y + Ls(size * 0.44f)));
}

// ------------------------------------------------------------------ buttons in Grail's style
enum BtnStyle { BTN_CREAM, BTN_GOLD, BTN_BROWN };

// the game's own UI sounds: hovering a button plays the soft shake its banner buttons use
static std::set<std::string> g_HoverNow, g_HoverPrev;
static void HoverSound(const std::string& id, bool hovered)
{
	if (!hovered) return;
	g_HoverNow.insert(id);
	if (!g_HoverPrev.count(id)) UI_PlaySound("snd_menu_hoversoft_shake", true);
}
static void HoverFrameEnd() { g_HoverPrev.swap(g_HoverNow); g_HoverNow.clear(); }

// returns true when clicked
static bool GrailButton(ImDrawList* dl, const char* id, ImVec2 a, ImVec2 b, const std::string& label, BtnStyle style, bool enabled = true, bool* hoveredOut = nullptr, ImU32 textCol = 0, const char* clickSound = "snd_menu_switch")
{
	ImGuiIO& io = ImGui::GetIO();
	bool inside = io.MousePos.x >= a.x && io.MousePos.x <= b.x && io.MousePos.y >= a.y && io.MousePos.y <= b.y;
	bool hovered = enabled && inside;
	if (hoveredOut) *hoveredOut = inside;
	int frame = style == BTN_GOLD ? 2 : style == BTN_BROWN ? 4 : 0;
	if (hovered) frame += 1;
	float lift = hovered ? -Ls(2) : 0;
	ImVec2 aa(a.x, a.y + lift), bb(b.x, b.y + lift);
	float h = b.y - a.y;
	dl->AddRectFilled(ImVec2(a.x + Ls(2), a.y + Ls(4)), ImVec2(b.x + Ls(2), b.y + Ls(4)), IM_COL32(0, 0, 0, 90), Ls(6));
	float sc = std::min(S * 0.75f, (h * 0.5f) / 18.f);
	NineSlice(dl, UI("sUIButtonDeco", frame), aa, bb, 18, sc);
	ImU32 col = textCol ? textCol : (style == BTN_BROWN ? C_PARCH : C_INK);
	float em = std::min(15.f, h / S * 0.40f);
	while (em > 6 && TextSize(g_FontTitle, TitlePx(em), label).x > (b.x - a.x) - Ls(14)) em -= 0.5f;
	Text(dl, g_FontTitle, TitlePx(em), ImVec2((aa.x + bb.x) / 2, (aa.y + bb.y) / 2 + Ls(1)), col, label, 1);
	HoverSound(id, hovered);
	bool clicked = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
	if (clicked && clickSound) UI_PlaySound(clickSound);
	return clicked;
}

// the game's arrow (sUIArrow), pointing left or right
static bool ArrowButton(ImDrawList* dl, const char* id, ImVec2 c, float size, bool left, bool enabled)
{
	ImGuiIO& io = ImGui::GetIO();
	ImVec2 a(c.x - size / 2, c.y - size / 2), b(c.x + size / 2, c.y + size / 2);
	bool hovered = enabled && io.MousePos.x >= a.x && io.MousePos.x <= b.x && io.MousePos.y >= a.y && io.MousePos.y <= b.y;
	float grow = hovered ? size * 0.1f : 0;
	a.x -= grow; a.y -= grow; b.x += grow; b.y += grow;
	if (hovered) a.x += left ? -size * 0.06f : size * 0.06f, b.x += left ? -size * 0.06f : size * 0.06f;
	Tex t = UI("sUIArrow", enabled ? 0 : 1);
	if (t.srv)
	{
		float asp = t.h > 0 ? static_cast<float>(t.w) / t.h : 1;
		float w = b.x - a.x, h = b.y - a.y;
		if (w / h > asp) { float nw = h * asp; a.x += (w - nw) / 2; b.x = a.x + nw; } else { float nh = w / asp; a.y += (h - nh) / 2; b.y = a.y + nh; }
		dl->AddImage(TID(t), a, b, left ? ImVec2(1, 0) : ImVec2(0, 0), left ? ImVec2(0, 1) : ImVec2(1, 1), enabled ? C_WHITE : IM_COL32(255, 255, 255, 120));
	}
	HoverSound(id, hovered);
	bool clicked = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
	if (clicked) UI_PlaySound("snd_menu_switch");
	return clicked;
}

static void Ribbon(ImDrawList* dl, ImVec2 a, ImVec2 b, const std::string& label, float em)
{
	float h = b.y - a.y, t = h * 0.45f;
	// tails
	ImVec2 lt[] = { ImVec2(a.x - t * 1.4f, a.y + h * 0.25f), ImVec2(a.x + t, a.y + h * 0.25f), ImVec2(a.x + t, b.y + h * 0.15f), ImVec2(a.x - t * 1.4f, b.y + h * 0.15f), ImVec2(a.x - t * 0.7f, (a.y + b.y) / 2 + h * 0.2f) };
	ImVec2 rt[] = { ImVec2(b.x + t * 1.4f, a.y + h * 0.25f), ImVec2(b.x - t, a.y + h * 0.25f), ImVec2(b.x - t, b.y + h * 0.15f), ImVec2(b.x + t * 1.4f, b.y + h * 0.15f), ImVec2(b.x + t * 0.7f, (a.y + b.y) / 2 + h * 0.2f) };
	for (auto* poly : { lt, rt })
	{
		ImVec2 p[5] = { poly[0], poly[1], poly[2], poly[3], poly[4] };
		dl->AddConvexPolyFilled(p, 4, C_PARCH_DARK);
		dl->AddPolyline(p, 4, C_INK, ImDrawFlags_Closed, Ls(2));
	}
	dl->AddRectFilled(a, b, C_PARCH, Ls(6));
	dl->AddRect(a, b, C_INK, Ls(6), 0, Ls(2.5f));
	Text(dl, g_FontTitle, TitlePx(em), ImVec2((a.x + b.x) / 2, (a.y + b.y) / 2 + Ls(1)), C_INK, label, 1);
}

// ------------------------------------------------------------------ state
static bool g_Open = false;
static std::vector<SavedRun> g_Runs;
static int g_Sel = -1;
static int g_View = 0;               // 0 deck, 1 screenshot, 2 all data
static bool g_ConfirmDelete = false;
static bool g_BattleMode = false;        // picking two decks to fight
static std::vector<int> g_Pick;          // picked run indices: [0] = bottom (you), [1] = opponent
static std::vector<fs::path> g_LastPickDirs;   // the two decks of the last battle, picked again when it ends
static std::string g_BattleMsg;          // result of the last mod battle, shown on the list
static std::string g_LabelA, g_LabelB;
static int g_PinnedCard = -1;
static std::string g_SaveMsg;
static enum { SAVE_IDLE, SAVE_BUSY, SAVE_DONE, SAVE_FAIL } g_SaveState = SAVE_IDLE;
static uint64_t g_LastEndScreen = 0;

bool UI_WantsInput() { return g_Open; }

static bool DebugFlag(const char* name) { (void)name; return GRM_DEBUG_FILE(name); }

// ------------------------------------------------------------------ run helpers
static const char* kRanks[] = { "peasant","citizen","squire","soldier","knight","liege","noble","royal","monarch","saint","deity" };
static std::string RankName(int r) { return (r >= 0 && r < 11) ? Loc(std::string("rank_") + kRanks[r] + "_name", "Rank " + std::to_string(r)) : "-"; }
static std::string HeroKey(int h) { switch (h) { case 0: return "rat"; case 1: return "bunny"; case 2: return "squirrel"; case 3: return "doe"; } return ""; }
static std::string HeroName(int h)
{
	static const char* fallback[] = { "Ratagnan", "Mabel", "Zappy", "Fay" };
	return Loc("hero_" + HeroKey(h) + "_name", (h >= 0 && h < 4) ? fallback[h] : "Hero " + std::to_string(h));
}
static Tex HeroPortrait(int h)
{
	switch (h) { case 0: return Sprite("sPortraitCharacterMouse1"); case 1: return Sprite("sPortraitCharacterBunny1");
	case 2: return Sprite("sPortraitCharacterSquirrel1"); case 3: return Sprite("sPortraitCharacterFay"); }
	return Tex{};
}

struct RunView
{
	json player, deck, traits;
	bool live = false;
	std::vector<json> rendered;        // what the game computes for each card (cost, values, crit, text)
	std::vector<std::string> images;   // each card as the game itself draws it (picture file), when available
	bool renderedLive = false;         // true = captured at the end screen, trait bonuses included
	bool withTraits = false;           // values rebuilt by the game with the run's traits applied
	bool loading = false;
	std::vector<std::string> traitText; // the game's own trait descriptions with real numbers
	std::map<int, std::string> gameTags, gameSprites;   // from the rebuilt cards, for types missing a learned name
	std::map<int, std::string> cardNames, traitNames, enchNames, stickerNames;
};

static void MergeNames(std::map<int, std::string>& dst, const json& src)
{
	if (!src.is_object()) return;
	for (auto& [k, v] : src.items()) if (v.is_string() && !dst.count(std::stoi(k))) dst[std::stoi(k)] = v.get<std::string>();
}

static RunView MakeView(const json& run)
{
	RunView v;
	if (run.contains("live_player") && run["live_player"].is_object())
	{
		v.player = run["live_player"];
		v.live = true;
		if (v.player.contains("deck") && v.player["deck"].is_array()) v.deck = v.player["deck"];
		if (v.player.contains("traits") && v.player["traits"].is_array()) v.traits = v.player["traits"];
	}
	if (run.contains("save_snapshots") && run["save_snapshots"].is_object())
		for (auto& [name, s] : run["save_snapshots"].items())
		{
			if (!s.is_object()) continue;
			if (v.player.is_null() && s.contains("player")) v.player = s["player"];
			if ((v.deck.is_null() || v.deck.empty()) && s.contains("deck")) v.deck = s["deck"];
			if ((v.traits.is_null() || v.traits.empty()) && s.contains("traits")) v.traits = s["traits"];
		}
	if (!v.deck.is_array()) v.deck = json::array();
	if (!v.traits.is_array()) v.traits = json::array();
	if (!v.player.is_object()) v.player = json::object();
	Names live = Names_Get();
	v.cardNames = live.cards; v.traitNames = live.traits; v.enchNames = live.enchants; v.stickerNames = live.stickers;
	if (run.contains("names_at_save"))
	{
		MergeNames(v.cardNames, run["names_at_save"].value("cards", json::object()));
		MergeNames(v.traitNames, run["names_at_save"].value("traits", json::object()));
		MergeNames(v.enchNames, run["names_at_save"].value("enchants", json::object()));
		MergeNames(v.stickerNames, run["names_at_save"].value("stickers", json::object()));
	}
	return v;
}

static void AttachRendered(RunView& v, const SavedRun& r)
{
	bool live = r.data.contains("rendered_cards") && r.data["rendered_cards"].is_array() && r.data["rendered_cards"].size() == v.deck.size();
	if (live)
	{
		for (auto& x : r.data["rendered_cards"]) v.rendered.push_back(x);
		v.renderedLive = true;
	}
	// rebuild the run inside the game (cards + traits + a stand-in player): trait-aware numbers and trait text
	std::string key = r.dir.string();
	json rr;
	if (!Cards_GetRun(key, rr)) { Cards_RequestRun(key, v.player, v.deck, v.traits); v.loading = true; return; }
	if (rr.contains("traits") && rr["traits"].is_array())
		for (auto& t : rr["traits"]) v.traitText.push_back(t.is_string() ? t.get<std::string>() : std::string());
	if (rr.contains("cards") && rr["cards"].is_array() && rr["cards"].size() == v.deck.size())
		for (auto& x : rr["cards"]) v.images.push_back(x.value("image", ""));
	if (rr.contains("cards") && rr["cards"].is_array() && rr["cards"].size() == v.deck.size())
		for (size_t i = 0; i < v.deck.size(); i++)
		{
			int t = v.deck[i].is_object() && v.deck[i].contains("type") && v.deck[i]["type"].is_number() ? static_cast<int>(v.deck[i]["type"].get<double>()) : -1;
			std::string tag = rr["cards"][i].value("tag", "");
			if (tag.rfind("card_", 0) == 0) v.gameTags[t] = tag.substr(5);
			std::string spr = rr["cards"][i].value("sprite", "");
			if (!spr.empty()) v.gameSprites[t] = spr;
		}
	if (!live && rr.contains("cards") && rr["cards"].is_array() && rr["cards"].size() == v.deck.size())
	{
		for (auto& x : rr["cards"]) v.rendered.push_back(x);
		v.withTraits = !v.rendered.empty() && v.rendered[0].value("with_traits", false);
	}
}

static double Num(const json& j, const char* k, double def = -1)
{
	if (!j.is_object() || !j.contains(k)) return def;
	const json& v = j[k];
	if (v.is_number()) return v.get<double>();
	if (v.is_boolean()) return v.get<bool>() ? 1 : 0;
	return def;
}

static std::string Fmt(double v)
{
	char b[64];
	if (std::fabs(v - std::round(v)) < 1e-6) snprintf(b, sizeof b, "%.0f", v); else snprintf(b, sizeof b, "%.2f", v);
	return b;
}

static std::string CardKey(const RunView& v, const json& c)
{
	int t = static_cast<int>(Num(c, "type"));
	auto it = v.cardNames.find(t);
	if (it != v.cardNames.end()) return it->second;
	// the game's own card knows its localization tag ("card_jackboots")
	auto r = v.gameTags.find(t);
	return r == v.gameTags.end() ? "" : r->second;
}

static std::string CardDisplayName(const RunView& v, const json& c)
{
	std::string key = CardKey(v, c);
	std::string name = key.empty() ? "Card #" + Fmt(Num(c, "type")) : Loc("card_" + key + "_name", Pascal(key));
	int e = static_cast<int>(Num(c, "enchantment", 0));
	if (e > 0)
	{
		auto it = v.enchNames.find(e);
		if (it != v.enchNames.end())
		{
			std::string pre = Loc("enchant_" + it->second + "_card_name", "");
			if (!pre.empty()) name = pre + " " + name;
		}
	}
	return name;
}

static Tex CardArt(const RunView& v, const json& c)
{
	{
		auto it = v.gameSprites.find(static_cast<int>(Num(c, "type")));
		if (it != v.gameSprites.end() && Num(c, "alt", -1) < 0) { Tex t = Sprite(it->second); if (t.srv) return t; }
	}
	std::string key = CardKey(v, c);
	if (key.empty()) return Tex{};
	int alt = static_cast<int>(Num(c, "alt", -1));
	if (alt >= 0)
	{
		Tex t = Sprite("sCard" + Pascal(key) + "Alt" + std::to_string(alt + 1));
		if (t.srv) return t;
	}
	Tex t = Sprite("sCard" + Pascal(key));
	if (!t.srv)
	{
		std::string k2 = key;
		if (k2.rfind("card_", 0) == 0) k2 = k2.substr(5);
		while (!k2.empty() && (isdigit(static_cast<unsigned char>(k2.back())) || k2.back() == '_')) k2.pop_back();
		t = Sprite("sCard" + Pascal(k2));
	}
	return t;
}

static std::string StickerKey(const RunView& v, int id)
{
	auto it = v.stickerNames.find(id);
	return it == v.stickerNames.end() ? "" : it->second;
}

static Tex StickerIcon(const std::string& key)
{
	static const std::map<std::string, std::string> special = {
		{ "prio_first", "Prio" }, { "prio_second", "Prio2" }, { "prio_third", "Prio3" }, { "prio_last", "PrioLast" },
		{ "locked", "Lock" }, { "no_play", "NoPlay" } };
	auto it = special.find(key);
	return Sprite("sCardSticker" + (it != special.end() ? it->second : Pascal(key)));
}

static std::vector<int> IntList(const json& j)
{
	std::vector<int> o;
	if (j.is_array()) for (auto& x : j) if (x.is_number()) o.push_back(static_cast<int>(x.get<double>()));
	return o;
}

// ------------------------------------------------------------------ card text with the game's icons and real numbers
static const char* kValueTags[] = { "damage", "burn", "poison", "heal", "shield", "energy", "crit", "bleed", "regen", "shock", "wrath" };

struct Tok { std::string text; Tex icon; ImU32 col = 0; bool space = true; };

static std::string NumStr(double v)
{
	char b[32];
	snprintf(b, sizeof b, std::fabs(v - std::round(v)) < 1e-6 ? "%.0f" : "%.1f", v);
	return b;
}

static std::string ResolveVar(const std::string& name, const json& R)
{
	for (int i = 0; i < 11; i++)
		if (name == kValueTags[i] && R.contains("values") && R["values"].is_array() && R["values"].size() > (size_t)i && R["values"][i].is_number())
			return NumStr(R["values"][i].get<double>());
	if (R.contains(name) && R[name].is_number()) return NumStr(R[name].get<double>());
	if (R.contains("fields") && R["fields"].is_object() && R["fields"].contains(name) && R["fields"][name].is_number()) return NumStr(R["fields"][name].get<double>());
	return "X";
}

static std::string ResolveRefs(std::string s)
{
	for (int pass = 0; pass < 3; pass++)
	{
		std::string out;
		for (size_t i = 0; i < s.size(); i++)
		{
			if (s[i] == '{') { size_t e = s.find('}', i); if (e != std::string::npos) { std::string k = s.substr(i + 1, e - i - 1); out += Loc(k, k); i = e; continue; } }
			out += s[i];
		}
		s = out;
	}
	return s;
}

static std::vector<Tok> CardTokens(const std::string& tmplIn, const json& R, ImU32 ink)
{
	std::string t = ResolveRefs(tmplIn);
	std::vector<Tok> toks;
	Tok cur; cur.col = ink;
	bool spaceNext = true;               // next token starts after whitespace
	auto flush = [&] { if (!cur.text.empty()) toks.push_back(cur); cur = Tok{}; cur.col = ink; };
	auto begin = [&] { if (cur.text.empty()) { cur.space = spaceNext; spaceNext = false; } };
	for (size_t i = 0; i < t.size(); i++)
	{
		char c = t[i];
		if (c == ' ' || c == '\n' || c == '\t') { flush(); spaceNext = true; continue; }
		if (c == '<' && i + 1 < t.size() && isalpha(static_cast<unsigned char>(t[i + 1])))
		{
			size_t e = t.find('>', i);
			std::string tag = e == std::string::npos ? "" : t.substr(i + 1, e - i - 1);
			if (!tag.empty() && tag.find(' ') == std::string::npos)
			{
				std::string val; size_t eq = tag.find('=');
				if (eq != std::string::npos) { val = tag.substr(eq + 1); tag = tag.substr(0, eq); }
				bool sp = cur.text.empty() ? spaceNext : false;
				flush();
				Tok ic; ic.col = ink; ic.space = sp; spaceNext = false;
				ic.icon = Sprite("sUITextIcon_" + tag + "_0");
				if (!ic.icon.srv)
				{
					ic.text = tag;
					for (auto& ch : ic.text) if (ch == '_') ch = ' ';
					ic.text[0] = static_cast<char>(toupper(static_cast<unsigned char>(ic.text[0])));
				}
				toks.push_back(ic);
				if (!val.empty())
				{
					if (val[0] == '[') { size_t ve = val.find(']'); val = ResolveVar(val.substr(1, ve == std::string::npos ? std::string::npos : ve - 1), R); }
					else if (val[0] == '$') val = ResolveVar(val.substr(1), R);
					cur.text = val; cur.space = false;
				}
				i = e; continue;
			}
		}
		if (c == '[')
		{
			size_t e = t.find(']', i);
			if (e != std::string::npos)
			{
				std::string in = t.substr(i + 1, e - i - 1);
				if (in.rfind("amount", 0) == 0) { begin(); cur.text += ResolveVar(in, R); }
				i = e; continue;                       // other [..] are text-effect tags
			}
		}
		if (c == '$')
		{
			size_t e = i + 1;
			while (e < t.size() && (isalnum(static_cast<unsigned char>(t[e])) || t[e] == '_')) e++;
			begin(); cur.text += ResolveVar(t.substr(i + 1, e - i - 1), R);
			i = e - 1; continue;
		}
		begin();
		cur.text += c;
	}
	flush();
	double crit = R.value("crit", 0.0);
	if (crit > 0)
	{
		if (!toks.empty()) { Tok cm; cm.text = ","; cm.col = ink; cm.space = false; toks.push_back(cm); }
		Tok ct; ct.text = NumStr(crit) + "% Crit"; ct.col = IM_COL32(222, 64, 84, 255); ct.space = true; toks.push_back(ct);
	}
	return toks;
}

// lays out tokens centered in [a,b], shrinking the font until everything fits
static void DrawTokens(ImDrawList* dl, const std::vector<Tok>& toks, ImVec2 a, ImVec2 b, float maxPx, float minPx)
{
	float W = b.x - a.x, H = b.y - a.y;
	struct Placed { const Tok* t; float x, w; };
	std::vector<std::vector<Placed>> lines;
	float px = maxPx, lineH = 0;
	for (; px >= minPx; px -= 0.5f)
	{
		lines.assign(1, {});
		float x = 0, sp = px * 0.22f;
		lineH = px * 0.62f;
		for (auto& t : toks)
		{
			float w = t.icon.srv ? px * 0.6f : TextSize(g_FontBody, px, t.text).x;
			float gap = (x > 0 && t.space) ? sp : 0;
			if (x > 0 && x + gap + w > W && t.space) { lines.push_back({}); x = 0; gap = 0; }
			lines.back().push_back({ &t, x + gap, w });
			x += gap + w;
		}
		if (lines.size() * lineH <= H) break;
	}
	float y = a.y + std::max(0.f, (H - lines.size() * lineH) / 2);
	dl->PushClipRect(a, b, true);
	for (auto& ln : lines)
	{
		if (ln.empty()) continue;
		float lw = ln.back().x + ln.back().w;
		float x0 = a.x + (W - lw) / 2;
		for (auto& p : ln)
		{
			if (p.t->icon.srv)
			{
				float s = px * 0.6f;
				ImageFit(dl, p.t->icon, ImVec2(x0 + p.x, y + (lineH - s) / 2), ImVec2(x0 + p.x + s, y + (lineH + s) / 2));
			}
			else
			{
				ImVec2 ts = TextSize(g_FontBody, px, p.t->text);
				dl->AddText(g_FontBody, px, ImVec2(x0 + p.x, y + (lineH - ts.y) / 2), p.t->col, p.t->text.c_str());
			}
		}
		y += lineH;
	}
	dl->PopClipRect();
}

// left-aligned wrapped tokens; returns the height used (draws only when dl is set)
static float FlowTokens(ImDrawList* dl, const std::vector<Tok>& toks, ImVec2 p, float W, float px)
{
	float x = 0, y = 0, sp = px * 0.22f, lineH = px * 0.62f;
	for (auto& t : toks)
	{
		float w = t.icon.srv ? px * 0.6f : TextSize(g_FontBody, px, t.text).x;
		float gap = (x > 0 && t.space) ? sp : 0;
		if (x > 0 && x + gap + w > W && t.space) { y += lineH; x = 0; gap = 0; }
		if (dl)
		{
			if (t.icon.srv) { float s2 = px * 0.6f; ImageFit(dl, t.icon, ImVec2(p.x + x + gap, p.y + y + (lineH - s2) / 2), ImVec2(p.x + x + gap + s2, p.y + y + (lineH + s2) / 2)); }
			else { ImVec2 ts = TextSize(g_FontBody, px, t.text); dl->AddText(g_FontBody, px, ImVec2(p.x + x + gap, p.y + y + (lineH - ts.y) / 2), t.col, t.text.c_str()); }
		}
		x += gap + w;
	}
	return toks.empty() ? 0 : y + lineH;
}

// ------------------------------------------------------------------ card tile
// the card exactly as the game draws it (a picture made by the game's own draw_card)
constexpr float kPicAspect = 1.32f;   // height / width of the card pictures (the game draws cards 5:6, we keep 76% x 83.5% of that)
static void DrawCardPicture(ImDrawList* dl, const std::string& file, ImVec2 a, float w, bool hovered)
{
	float h = w * kPicAspect;
	// reading a picture takes several milliseconds, so a big deck fills in over a few frames instead of freezing
	static uint64_t frame = 0; static double spent = 0;
	uint64_t now = static_cast<uint64_t>(ImGui::GetFrameCount());
	if (now != frame) { frame = now; spent = 0; }
	if (!ImGui::IsRectVisible(a, ImVec2(a.x + w, a.y + h))) return;
	if (!Tex_IsLoaded(file))
	{
		if (spent > 10) { dl->AddRectFilled(ImVec2(a.x + w * 0.06f, a.y + h * 0.06f), ImVec2(a.x + w * 0.94f, a.y + h * 0.94f), IM_COL32(60, 54, 96, 255), Ls(8)); return; }
		LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
		Tex_GetAbs(file);
		QueryPerformanceCounter(&t1); spent += 1000.0 * (t1.QuadPart - t0.QuadPart) / f.QuadPart;
	}
	Tex t = Tex_GetAbs(file);
	float lift = hovered ? -w * 0.05f : 0;
	if (t.srv) ImageFit(dl, t, ImVec2(a.x, a.y + lift), ImVec2(a.x + w, a.y + h + lift));
}

static void DrawCard(ImDrawList* dl, const RunView& v, const json& c, const json& R, ImVec2 a, float w, bool hovered)
{
	float h = w * 180.f / 128.f;
	float k = w / 128.f;
	ImVec2 b(a.x + w, a.y + h);
	float lift = hovered ? -6 * k : 0;
	a.y += lift; b.y += lift;
	dl->AddRectFilled(ImVec2(a.x + 4 * k, a.y + 6 * k), ImVec2(b.x + 4 * k, b.y + 6 * k), IM_COL32(0, 0, 0, 80), 8 * k);
	int lvl = static_cast<int>(Num(c, "level", 1));
	bool foil = Num(c, "is_foil", 0) != 0;
	// the game's card frame by level: 1 bronze, 2 stone, 3 silver, 4 gold
	Image(dl, UI("sCard", std::clamp(lvl - 1, 0, 3)), a, b);
	// name banner
	ImVec2 na(a.x + 6 * k, a.y + 6 * k), nb(b.x - 6 * k, a.y + 30 * k);
	dl->AddRectFilled(na, nb, C_PARCH, 5 * k);
	dl->AddRect(na, nb, C_INK, 5 * k, 0, 1.5f * k);
	std::string name = CardDisplayName(v, c);
	float px = 13 * k * 48.f / 20.f;
	while (px > 6 && TextSize(g_FontBody, px, name).x > (nb.x - na.x) - 6 * k) px -= 1;
	Text(dl, g_FontBody, px, ImVec2((na.x + nb.x) / 2, (na.y + nb.y) / 2 + 1), C_INK, name, 1);
	// art window
	ImVec2 aa(a.x + 12 * k, a.y + 36 * k), ab(b.x - 12 * k, a.y + 104 * k);
	dl->AddRectFilled(aa, ab, IM_COL32(52, 46, 70, 255), 4 * k);
	dl->AddRect(aa, ab, C_INK, 4 * k, 0, 2 * k);
	Tex art = CardArt(v, c);
	if (art.srv) ImageFit(dl, art, ImVec2(aa.x + 4 * k, aa.y + 3 * k), ImVec2(ab.x - 4 * k, ab.y - 3 * k));
	else Text(dl, g_FontTitle, TitlePx(18 * k / S), ImVec2((aa.x + ab.x) / 2, (aa.y + ab.y) / 2), C_PARCH, "?", 1);
	// info box with the game's own text and numbers
	ImVec2 ia(a.x + 10 * k, a.y + 109 * k), ib(b.x - 10 * k, b.y - 20 * k);
	dl->AddRectFilled(ia, ib, IM_COL32(250, 244, 230, 255), 4 * k);
	dl->AddRect(ia, ib, C_INK, 4 * k, 0, 1.5f * k);
	std::string tmpl = R.value("info", "");
	if (tmpl.empty())
	{
		std::string key = CardKey(v, c);
		tmpl = key.empty() ? "" : Loc("card_" + key + "_info", "");
	}
	{
		// optional add-on markers the game fills only when there is a bonus: $x_add_plus, $x_add_icon, $x_add
		for (const char* suf : { "_add_plus", "_add_icon", "_add" })
		{
			size_t p2;
			while ((p2 = tmpl.find(suf)) != std::string::npos)
			{
				size_t d = tmpl.rfind('$', p2);
				size_t end = p2 + strlen(suf);
				bool ident = d != std::string::npos;
				for (size_t q = d + 1; ident && q < p2; q++) if (!(isalnum(static_cast<unsigned char>(tmpl[q])) || tmpl[q] == '_')) ident = false;
				if (!ident || (end < tmpl.size() && (isalnum(static_cast<unsigned char>(tmpl[end])) || tmpl[end] == '_'))) break;
				tmpl.erase(d, end - d);
			}
		}
		// enchantments that copy part of another value, e.g. Medicinal Caltrops:
		// "<heal> $heal_add_plus$enchant_copy_type_mult_perc% of this card's [enchant_copy_type_icon]"
		const std::string phrase = "$enchant_copy_type_mult_perc% of this card's [enchant_copy_type_icon]";
		size_t pos = tmpl.find(phrase);
		if (pos != std::string::npos)
		{
			int e = static_cast<int>(Num(c, "enchantment", 0));
			auto it = v.enchNames.find(e);
			std::string ek = it != v.enchNames.end() ? it->second : "";
			double vt = R.contains("fields") ? R["fields"].value("enchant_amount_value_type", -1.0) : -1;
			int ei = -1, ci = static_cast<int>(vt);
			for (int i = 0; i < 11; i++) if (ek == kValueTags[i]) ei = i;
			auto val = [&](int i) { return (i >= 0 && i < 11 && R.contains("values") && R["values"].size() > (size_t)i && R["values"][i].is_number()) ? R["values"][i].get<double>() : 0.0; };
			std::string repl;
			if (ei >= 0) repl = "$" + ek;
			if (ei >= 0 && ci >= 0 && ci < 11 && val(ci) != 0)
			{
				// worded like the game's own card: "5x this card's <bleed>" or "10% of this card's <shield>"
				double r = val(ei) / val(ci);
				repl = r >= 1 ? NumStr(std::round(r * 10) / 10) + "x this card's <" + kValueTags[ci] + ">"
				              : NumStr(std::round(r * 100)) + "% of this card's <" + kValueTags[ci] + ">";
			}
			tmpl = tmpl.substr(0, pos) + repl + tmpl.substr(pos + phrase.size());
		}
	}
	{
		// the enchantment's value (Medicinal -> heal, Fiery -> burn, ...) when the card text doesn't already show it
		int e = static_cast<int>(Num(c, "enchantment", 0));
		auto it = v.enchNames.find(e);
		if (e > 0 && it != v.enchNames.end() && R.contains("values") && R["values"].is_array())
		{
			const std::string& ek = it->second;
			for (int i = 0; i < 11; i++)
				if (ek == kValueTags[i] && R["values"].size() > (size_t)i && R["values"][i].is_number() && R["values"][i].get<double>() != 0 &&
					tmpl.find("<" + ek) == std::string::npos && tmpl.find("$" + ek) == std::string::npos)
					tmpl = "<" + ek + "> $" + ek + ", " + tmpl;
		}
	}
	auto toks = CardTokens(tmpl, R, C_INK);
	DrawTokens(dl, toks, ImVec2(ia.x + 3 * k, ia.y + 2 * k), ImVec2(ib.x - 3 * k, ib.y - 2 * k), 9.5f * k * 48.f / 20.f, 4.5f * k * 48.f / 20.f);
	// energy cost dots, as on the game's cards. Dots a trait removes are faded; dots a trait adds are tinted red.
	int cost = R.contains("cost") && R["cost"].is_number() ? static_cast<int>(R["cost"].get<double>()) : -1;
	int base = R.contains("cost_base") && R["cost_base"].is_number() ? static_cast<int>(R["cost_base"].get<double>()) : cost;
	int n = std::min(std::max(cost, base), 9);
	for (int i = 0; i < n; i++)
	{
		bool removed = i >= cost, added = i >= base;
		ImU32 ring = removed ? IM_COL32(30, 42, 66, 70) : IM_COL32(30, 42, 66, 255);
		ImU32 fill = removed ? IM_COL32(150, 190, 225, 60) : added ? IM_COL32(235, 120, 120, 255) : IM_COL32(150, 190, 225, 255);
		float cx = (a.x + b.x) / 2 + (i - (n - 1) / 2.f) * 10 * k;
		if (removed)
		{
			// an empty ring: this energy is taken off by a trait
			dl->AddCircle(ImVec2(cx, b.y - 11 * k), 3.4f * k, IM_COL32(30, 42, 66, 210), 0, 1.4f * k);
			continue;
		}
		dl->AddCircleFilled(ImVec2(cx, b.y - 11 * k), 4.2f * k, ring);
		dl->AddCircleFilled(ImVec2(cx, b.y - 11 * k), 2.6f * k, fill);
		dl->AddCircleFilled(ImVec2(cx, b.y - 11 * k), 1.4f * k, ring);
	}
	// stickers
	auto st = IntList(c.value("stickers", json::array()));
	for (size_t i = 0; i < st.size(); i++)
	{
		Tex ic = StickerIcon(StickerKey(v, st[i]));
		ImVec2 sa(b.x - 24 * k - i * 20 * k, b.y - 26 * k);
		if (ic.srv) ImageFit(dl, ic, sa, ImVec2(sa.x + 26 * k, sa.y + 26 * k));
		else { dl->AddCircleFilled(ImVec2(sa.x + 13 * k, sa.y + 13 * k), 10 * k, C_GOLD); Text(dl, g_FontBody, 18 * k, ImVec2(sa.x + 13 * k, sa.y + 13 * k), C_INK, std::to_string(st[i]), 1); }
	}
	if (foil)
	{
		float t = static_cast<float>(ImGui::GetTime());
		float sx = a.x + std::fmod(t * 60 * k, w + 40 * k) - 20 * k;
		dl->AddRectFilledMultiColor(ImVec2(std::max(a.x, sx - 20 * k), a.y), ImVec2(std::min(b.x, sx + 20 * k), b.y),
			IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 70), IM_COL32(255, 255, 255, 70), IM_COL32(255, 255, 255, 0));
	}
	if (hovered) dl->AddRect(a, b, C_GOLD, 8 * k, 0, 3 * k);
}

// ------------------------------------------------------------------ JSON tree (all data view)
static void JsonTree(const json& j, const std::string& label, int depth = 0)
{
	if (j.is_object() || j.is_array())
	{
		std::string l = label + (j.is_array() ? "  [" + std::to_string(j.size()) + "]" : "  {" + std::to_string(j.size()) + "}");
		if (ImGui::TreeNodeEx((l + "##" + std::to_string(depth) + label).c_str(), depth < 1 ? ImGuiTreeNodeFlags_DefaultOpen : 0))
		{
			int i = 0;
			for (auto& [k, v] : j.items()) { JsonTree(v, j.is_array() ? "[" + std::to_string(i) + "]" : k, depth + 1); i++; }
			ImGui::TreePop();
		}
	}
	else
	{
		std::string s = j.is_string() ? j.get<std::string>() : j.dump();
		ImGui::BulletText("%s: %s", label.c_str(), s.c_str());
	}
}

// ------------------------------------------------------------------ browser
static void StatRow(ImDrawList* dl, ImVec2 p, const char* icon, const std::string& label, const std::string& value)
{
	Tex t = Sprite(icon);
	if (t.srv) ImageFit(dl, t, ImVec2(p.x, p.y - Ls(10)), ImVec2(p.x + Ls(20), p.y + Ls(10)));
	Text(dl, g_FontBody, BodyPx(10.5f), ImVec2(p.x + Ls(26), p.y), C_INK_SOFT, label);
	Text(dl, g_FontTitle, TitlePx(12), ImVec2(p.x + Ls(250), p.y), C_INK, value, 2);
}

// ------------------------------------------------------------------ settings (GrailRunsMod\settings.json)
static json SettingsLoad()
{
	std::ifstream f(g_ModDir / "settings.json");
	json j = json::parse(f, nullptr, false);
	return j.is_object() ? j : json::object();
}
static void SettingsSet(const std::string& key, const json& value)
{
	json j = SettingsLoad(); j[key] = value;
	std::ofstream(g_ModDir / "settings.json") << j.dump();
}

// a name the player gave the run (Rename), or empty
static std::string CustomName(const SavedRun& r)
{
	auto it = r.data.find("name");
	return it != r.data.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// ------------------------------------------------------------------ hero filter
static constexpr int kHeroes = 4;
static int g_HeroFilter = -1;          // -1 = all heroes, otherwise only this hero's runs (kept until the game closes)
static bool g_HeroMenu = false;        // the drop-down is open
static bool g_ListToTop = false;
static std::vector<int> g_RunHero;     // hero of each entry in g_Runs
static std::vector<RunView> g_Views;   // the same runs, ready to draw (building one copies a lot, so not every frame)
static RunView g_Detail;               // the run whose page is open, with the game's own cards
static fs::path g_DetailDir;
static void ReloadRuns()
{
	g_Runs = Runs_List();              // newest first
	g_RunHero.clear(); g_Views.clear(); g_DetailDir.clear();
	for (auto& r : g_Runs) { g_Views.push_back(MakeView(r.data)); g_RunHero.push_back(static_cast<int>(Num(g_Views.back().player, "hero", -1))); }
}
static std::vector<int> ShownRuns()    // indexes into g_Runs that pass the filter, newest first
{
	std::vector<int> out;
	for (int i = 0; i < static_cast<int>(g_Runs.size()); i++)
		if (g_HeroFilter < 0 || (i < static_cast<int>(g_RunHero.size()) && g_RunHero[i] == g_HeroFilter)) out.push_back(i);
	return out;
}

// ------------------------------------------------------------------ renaming
static bool g_Renaming = false;
static std::string g_RenameBuf, g_RenameStart;   // what is typed, and what the box started with
static uint64_t g_RenameOpenedMs = 0;
static constexpr size_t kMaxName = 32;
// Typing into the name box. Returns 1 = Enter (save), -1 = Escape (cancel), 0 = still typing.
static int RenameTyping()
{
	ImGuiIO& io = ImGui::GetIO();
	for (ImWchar c : io.InputQueueCharacters)
		if (c >= 32 && c < 127 && g_RenameBuf.size() < kMaxName) g_RenameBuf += static_cast<char>(c);
	io.InputQueueCharacters.resize(0);
	if (ImGui::IsKeyPressed(ImGuiKey_Backspace) && !g_RenameBuf.empty())
	{
		if (io.KeyCtrl) { while (!g_RenameBuf.empty() && g_RenameBuf.back() == ' ') g_RenameBuf.pop_back(); while (!g_RenameBuf.empty() && g_RenameBuf.back() != ' ') g_RenameBuf.pop_back(); }
		else g_RenameBuf.pop_back();
	}
	if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) return 1;
	if (ImGui::IsKeyPressed(ImGuiKey_Escape)) return -1;
	return 0;
}
static void FinishRename(bool save)
{
	if (save && g_Sel >= 0 && g_Sel < (int)g_Runs.size())
	{
		std::string n = g_RenameBuf;
		while (!n.empty() && n.back() == ' ') n.pop_back();
		while (!n.empty() && n.front() == ' ') n.erase(n.begin());
		if (n != g_RenameStart) Runs_Rename(g_Runs[g_Sel], n);   // unchanged: keep it as it was
		UI_PlaySound("snd_menu_switch");
	}
	else UI_PlaySound("snd_menu_close");
	g_Renaming = false;
}

static std::string ShortLabel(const RunView& v, const SavedRun& r)
{
	int hero = static_cast<int>(Num(v.player, "hero"));
	std::string when = r.data.value("saved_at", "");          // "2026-10-26 15:44:22"
	std::string md = when.size() >= 10 ? std::to_string(std::stoi(when.substr(5, 2))) + "/" + std::to_string(std::stoi(when.substr(8, 2))) : "";
	std::string custom = CustomName(r);
	if (!custom.empty()) return custom;
	return HeroName(hero) + (md.empty() ? "" : " " + md);
}

static json BattleSide(int idx)
{
	const SavedRun& r = g_Runs[idx];
	RunView v = MakeView(r.data);
	json j; j["player"] = v.player; j["deck"] = v.deck; j["traits"] = v.traits; j["label"] = ShortLabel(v, r); j["dir"] = r.dir.string();
	return j;
}

static void StartBattle()
{
	if (g_Pick.size() != 2) return;
	json A = BattleSide(g_Pick[0]), B = BattleSide(g_Pick[1]);
	if (A["deck"].empty() || B["deck"].empty()) { g_BattleMsg = "One of those runs has no cards saved."; return; }
	if (A["label"] == B["label"])
	{
		// same hero, same day: tell them apart by time
		auto hm = [](int idx) { std::string w = g_Runs[idx].data.value("saved_at", ""); return w.size() >= 16 ? w.substr(11, 5) : std::string("#") + std::to_string(idx + 1); };
		A["label"] = A["label"].get<std::string>() + " " + hm(g_Pick[0]);
		B["label"] = B["label"].get<std::string>() + " " + hm(g_Pick[1]);
	}
	g_LabelA = A["label"].get<std::string>(); g_LabelB = B["label"].get<std::string>();
	g_BattleMsg = "Last battle: " + g_LabelA + " vs " + g_LabelB;
	g_LastPickDirs = { g_Runs[g_Pick[0]].dir, g_Runs[g_Pick[1]].dir };
	g_Open = false;
	g_BattleMode = false;
	Battle_Request(A, B);
}

static void OpenBrowser()
{
	uint64_t t0 = GetTickCount64();
	Runs_ImportArchive();
	g_Sel = -1; g_Pick.clear(); g_Renaming = false; g_HeroMenu = false;
	ReloadRuns();
	g_Sel = -1; g_View = 0; g_ConfirmDelete = false; g_PinnedCard = -1;
	g_BattleMode = false; g_Pick.clear();
	g_Open = true;
	// a run's cards are only prepared when its page is opened (and then kept on disk)
	Log("[ui] browser opened: %zu runs in %llu ms", g_Runs.size(), (unsigned long long)(GetTickCount64() - t0));
}

// Drop-down that picks whose runs are listed. Drawn over the tiles, so it goes last.
static void DrawHeroMenu(ImVec2 a, ImVec2 b)
{
	ImDrawList* dl = ImGui::GetForegroundDrawList();
	ImVec2 m = ImGui::GetIO().MousePos;
	float rowH = Ls(40), pad = Ls(6);
	ImVec2 ma(a.x, b.y + Ls(6)), mb(b.x, ma.y + pad * 2 + rowH * (kHeroes + 1));
	dl->AddRectFilled(ImVec2(ma.x + Ls(4), ma.y + Ls(5)), ImVec2(mb.x + Ls(4), mb.y + Ls(5)), IM_COL32(0, 0, 0, 90), Ls(8));
	dl->AddRectFilled(ma, mb, C_PARCH, Ls(8));
	dl->AddRect(ma, mb, C_INK, Ls(8), 0, Ls(2.5f));
	bool click = ImGui::IsMouseClicked(0);
	for (int h = -1; h < kHeroes; h++)
	{
		ImVec2 ra(ma.x + pad, ma.y + pad + rowH * (h + 1)), rb(mb.x - pad, ra.y + rowH);
		bool hov = m.x >= ra.x && m.x < rb.x && m.y >= ra.y && m.y < rb.y;
		if (hov || h == g_HeroFilter) dl->AddRectFilled(ra, rb, hov ? IM_COL32(255, 240, 210, 255) : C_PARCH_DARK, Ls(5));
		if (hov) dl->AddRect(ra, rb, C_GOLD, Ls(5), 0, Ls(2));
		int count = h < 0 ? static_cast<int>(g_Runs.size()) : static_cast<int>(std::count(g_RunHero.begin(), g_RunHero.end(), h));
		float cy = (ra.y + rb.y) / 2;
		if (h >= 0) ImageFit(dl, HeroPortrait(h), ImVec2(ra.x + Ls(4), ra.y + Ls(3)), ImVec2(ra.x + Ls(38), rb.y - Ls(3)));
		Text(dl, g_FontTitle, TitlePx(12), ImVec2(ra.x + Ls(h < 0 ? 10 : 46), cy), C_INK, h < 0 ? "All heroes" : HeroName(h));
		Text(dl, g_FontBody, BodyPx(10), ImVec2(rb.x - Ls(8), cy), C_INK_SOFT, std::to_string(count), 2);
		HoverSound("herorow" + std::to_string(h), hov);
		if (hov && click) { g_HeroFilter = h; g_HeroMenu = false; g_ListToTop = true; UI_PlaySound("snd_menu_switch"); return; }
	}
	bool inside = m.x >= ma.x && m.x < mb.x && m.y >= ma.y && m.y < mb.y;
	if (click && !inside) g_HeroMenu = false;
}

static void DrawRunList(ImDrawList* dl, ImVec2 pa, ImVec2 pb)
{
	std::vector<int> shown = ShownRuns();
	Text(dl, g_FontTitle, TitlePx(15), ImVec2((pa.x + pb.x) / 2, pa.y + Ls(32)), C_INK, g_Runs.empty() ? "No saved runs yet" : std::to_string(shown.size()) + (g_HeroFilter < 0 ? " saved" : " " + HeroName(g_HeroFilter)) + (shown.size() == 1 ? " run" : " runs"), 1);
	if (g_Runs.empty())
	{
		Text(dl, g_FontBody, BodyPx(11), ImVec2((pa.x + pb.x) / 2, pa.y + Ls(90)), C_INK_SOFT, "Finish a run and press \"Save run\" on the end screen.", 1);
		return;
	}
	// battle mode: pick two decks, then Fight
	if (g_Runs.size() >= 2)
	{
		// on the left, well away from Close (top right), so a quick rematch click can't land on Close
		ImVec2 ba(pa.x + Ls(20), pa.y + Ls(22)), bb(ba.x + Ls(150), pa.y + Ls(58));
		if (!g_BattleMode)
		{
			if (GrailButton(dl, "battlemode", ba, bb, "Battle", BTN_GOLD)) { g_BattleMode = true; g_Pick.clear(); }
		}
		else
		{
			bool ready = g_Pick.size() == 2;
			if (GrailButton(dl, "fight", ba, bb, "Battle!", BTN_GOLD, ready, nullptr, 0, "snd_menu_nextarea1")) StartBattle();
			if (GrailButton(dl, "cancelbattle", ImVec2(bb.x + Ls(10), ba.y), ImVec2(bb.x + Ls(120), bb.y), "Cancel", BTN_CREAM, true, nullptr, 0, "snd_menu_close")) { g_BattleMode = false; g_Pick.clear(); }
			bool sameAsLast = ready && !g_BattleMsg.empty() && g_LastPickDirs.size() == 2 &&
				g_Runs[g_Pick[0]].dir == g_LastPickDirs[0] && g_Runs[g_Pick[1]].dir == g_LastPickDirs[1];
			Text(dl, g_FontBody, BodyPx(10), ImVec2((pa.x + pb.x) / 2, pa.y + Ls(58)), C_INK_SOFT,
				sameAsLast ? g_BattleMsg :
				g_Pick.empty() ? "Pick the first deck (it plays at the bottom)" : g_Pick.size() == 1 ? "Now pick its opponent" : "Press Battle! to fight", 1);
		}
	}
	if (!g_BattleMode && !g_BattleMsg.empty())
		Text(dl, g_FontBody, BodyPx(10), ImVec2((pa.x + pb.x) / 2, pa.y + Ls(58)), C_INK_SOFT, g_BattleMsg, 1);
	// hero filter
	ImVec2 fb(pb.x - Ls(20), pa.y + Ls(58)), fa(fb.x - Ls(210), pa.y + Ls(22));
	bool menuWasOpen = g_HeroMenu;     // while it is open, clicks belong to it and not to the tiles underneath
	bool toggled = GrailButton(dl, "herofilter", fa, fb, g_HeroFilter < 0 ? "All heroes" : HeroName(g_HeroFilter), BTN_CREAM);
	{
		float ax = fb.x - Ls(20), ay = (fa.y + fb.y) / 2, d = Ls(5);
		if (menuWasOpen) dl->AddTriangleFilled(ImVec2(ax - d, ay + d * 0.6f), ImVec2(ax + d, ay + d * 0.6f), ImVec2(ax, ay - d * 0.7f), C_INK);
		else dl->AddTriangleFilled(ImVec2(ax - d, ay - d * 0.6f), ImVec2(ax + d, ay - d * 0.6f), ImVec2(ax, ay + d * 0.7f), C_INK);
	}
	if (shown.empty())
		Text(dl, g_FontBody, BodyPx(11), ImVec2((pa.x + pb.x) / 2, pa.y + Ls(120)), C_INK_SOFT, "No saved " + HeroName(g_HeroFilter) + " runs yet.", 1);
	ImGui::SetCursorScreenPos(ImVec2(pa.x + Ls(20), pa.y + Ls(78)));
	ImGui::BeginChild("##runlist", ImVec2(pb.x - pa.x - Ls(40), pb.y - pa.y - Ls(98)), 0, ImGuiWindowFlags_NoBackground);
	if (g_ListToTop) { ImGui::SetScrollY(0); g_ListToTop = false; }
	ImDrawList* cdl = ImGui::GetWindowDrawList();
	float tileW = Ls(350), tileH = Ls(150), gap = Ls(18);
	int cols = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + gap) / (tileW + gap)));
	ImVec2 origin = ImGui::GetCursorScreenPos();
	for (size_t n = 0; n < shown.size(); n++)
	{
		size_t i = static_cast<size_t>(shown[n]);
		int col = static_cast<int>(n) % cols, row = static_cast<int>(n) / cols;
		ImVec2 a(origin.x + col * (tileW + gap), origin.y + row * (tileH + gap));
		ImVec2 b(a.x + tileW, a.y + tileH);
		if (!ImGui::IsRectVisible(a, b)) continue;   // scrolled out of sight
		const RunView& v = g_Views[i];
		bool hov = !menuWasOpen && ImGui::IsMouseHoveringRect(a, b) && ImGui::IsWindowHovered();
		int pickNo = 0;
		for (size_t q = 0; q < g_Pick.size(); q++) if (g_Pick[q] == static_cast<int>(i)) pickNo = static_cast<int>(q) + 1;
		bool lit = hov || pickNo > 0;
		cdl->AddRectFilled(ImVec2(a.x + Ls(4), a.y + Ls(5)), ImVec2(b.x + Ls(4), b.y + Ls(5)), IM_COL32(0, 0, 0, 70), Ls(10));
		cdl->AddRectFilled(a, b, lit ? IM_COL32(255, 240, 210, 255) : C_PARCH_DARK, Ls(10));
		cdl->AddRect(a, b, lit ? C_GOLD : C_INK, Ls(10), 0, Ls(pickNo ? 4 : hov ? 3 : 2));
		int hero = static_cast<int>(Num(v.player, "hero"));
		ImVec2 pa2(a.x + Ls(10), a.y + Ls(10)), pb2(a.x + Ls(110), b.y - Ls(10));
		cdl->AddRectFilled(pa2, pb2, IM_COL32(52, 46, 70, 255), Ls(6));
		ImageFit(cdl, HeroPortrait(hero), pa2, pb2);
		cdl->AddRect(pa2, pb2, C_INK, Ls(6), 0, Ls(2));
		if (BeatDarkDesire(g_Runs[i].data)) GrailBadge(cdl, pa2, pb2, 40);
		float tx = a.x + Ls(122);
		std::string alias = v.player.value("alias", "");
		std::string custom = CustomName(g_Runs[i]);
		{
			std::string t = !custom.empty() ? custom : (alias.empty() ? HeroName(hero) : alias);
			float em = 14, room = b.x - tx - Ls(pickNo ? 44 : 12);
			while (em > 9 && TextSize(g_FontTitle, TitlePx(em), t).x > room) em -= 0.5f;
			Text(cdl, g_FontTitle, TitlePx(em), ImVec2(tx, a.y + Ls(24)), C_INK, t);
		}
		Text(cdl, g_FontBody, BodyPx(10), ImVec2(tx, a.y + Ls(46)), C_INK_SOFT, HeroName(hero) + "  -  " + RankName(static_cast<int>(Num(v.player, "rank"))));
		Text(cdl, g_FontBody, BodyPx(9), ImVec2(tx, a.y + Ls(64)), C_INK_SOFT, g_Runs[i].data.value("saved_at", g_Runs[i].id));
		// stats
		float sy = a.y + Ls(92);
		auto stat = [&](const char* icon, const std::string& val, float x) {
			Tex t = Sprite(icon); if (t.srv) ImageFit(cdl, t, ImVec2(x, sy - Ls(9)), ImVec2(x + Ls(18), sy + Ls(9)));
			Text(cdl, g_FontTitle, TitlePx(11), ImVec2(x + Ls(22), sy), C_INK, val); };
		stat("sUITextIcon_maxhp_0", Fmt(Num(v.player, "maxhp", 0)), tx);
		stat("sUITextIcon_energy_0", Fmt(Num(v.player, "maxmana", 0)), tx + Ls(78));
		stat("sUITextIcon_coin_0", Fmt(Num(v.player, "coins", 0)), tx + Ls(132));
		Text(cdl, g_FontBody, BodyPx(10), ImVec2(tx, a.y + Ls(122)), C_INK, std::to_string(v.deck.size()) + " cards, " + std::to_string(v.traits.size()) + " traits");
		// trait icons
		float ix = b.x - Ls(10);
		for (auto it = v.traits.rbegin(); it != v.traits.rend() && ix > tx + Ls(150); ++it)
		{
			int t = static_cast<int>(Num(*it, "type"));
			auto nm = v.traitNames.find(t);
			Tex ic = nm != v.traitNames.end() ? Sprite("sTrait" + Pascal(nm->second)) : Tex{};
			ix -= Ls(26);
			if (ic.srv) ImageFit(cdl, ic, ImVec2(ix, a.y + Ls(110)), ImVec2(ix + Ls(24), a.y + Ls(134)));
		}
		if (pickNo)
		{
			// numbered badge: 1 = plays at the bottom, 2 = opponent
			ImVec2 c(b.x - Ls(20), a.y + Ls(20));
			cdl->AddCircleFilled(c, Ls(15), C_GOLD);
			cdl->AddCircle(c, Ls(15), C_INK, 0, Ls(2));
			Text(cdl, g_FontTitle, TitlePx(13), ImVec2(c.x, c.y + Ls(1)), C_INK, std::to_string(pickNo), 1);
		}
		HoverSound("run" + std::to_string(i), hov);
		if (hov && ImGui::IsMouseClicked(0))
		{
			if (g_BattleMode)
			{
				if (pickNo) g_Pick.erase(g_Pick.begin() + (pickNo - 1));
				else if (g_Pick.size() < 2) g_Pick.push_back(static_cast<int>(i));
				UI_PlaySound("snd_menu_switch");
			}
			else { g_Sel = static_cast<int>(i); g_View = 0; g_PinnedCard = -1; g_ConfirmDelete = false; UI_PlaySound("snd_menu_settingsopen1"); }
		}
	}
	int rows = (static_cast<int>(shown.size()) + cols - 1) / cols;
	ImGui::Dummy(ImVec2(cols * (tileW + gap), rows * (tileH + gap)));
	ImGui::EndChild();
	if (toggled) g_HeroMenu = !menuWasOpen;
	else if (menuWasOpen) DrawHeroMenu(fa, fb);
}

static void DrawRunDetail(ImDrawList* dl, ImVec2 pa, ImVec2 pb)
{
	SavedRun& r = g_Runs[g_Sel];
	if (g_DetailDir != r.dir || g_Detail.loading)
	{
		g_Detail = g_Views[g_Sel];
		g_DetailDir = r.dir;
		AttachRendered(g_Detail, r);
	}
	const RunView& v = g_Detail;
	int hero = static_cast<int>(Num(v.player, "hero"));
	// header
	if (GrailButton(dl, "back", ImVec2(pa.x + Ls(18), pa.y + Ls(16)), ImVec2(pa.x + Ls(128), pa.y + Ls(52)), "Back", BTN_CREAM, true, nullptr, 0, "snd_menu_close")) { g_Sel = -1; g_Renaming = false; return; }
	// previous / next run without going back to the list
	{
		float bx2 = pa.x + Ls(128);
		// steps through the runs the list is showing (only one hero's when filtered)
		std::vector<int> shown = ShownRuns();
		auto at = std::find(shown.begin(), shown.end(), g_Sel);
		if (at == shown.end()) { shown.clear(); for (int i = 0; i < static_cast<int>(g_Runs.size()); i++) shown.push_back(i); at = shown.begin() + g_Sel; }
		int pos = static_cast<int>(at - shown.begin()), n = static_cast<int>(shown.size());
		bool canPrev = pos > 0, canNext = pos < n - 1;
		bool goPrev = ArrowButton(dl, "prevrun", ImVec2(bx2 + Ls(34), pa.y + Ls(34)), Ls(40), true, canPrev);
		Text(dl, g_FontTitle, TitlePx(11), ImVec2(bx2 + Ls(82), pa.y + Ls(35)), C_INK_SOFT, std::to_string(pos + 1) + " / " + std::to_string(n), 1);
		bool goNext = ArrowButton(dl, "nextrun", ImVec2(bx2 + Ls(130), pa.y + Ls(34)), Ls(40), false, canNext);
		if (!g_ConfirmDelete && !g_Renaming && ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && canPrev) { goPrev = true; UI_PlaySound("snd_menu_switch"); }
		if (!g_ConfirmDelete && !g_Renaming && ImGui::IsKeyPressed(ImGuiKey_RightArrow) && canNext) { goNext = true; UI_PlaySound("snd_menu_switch"); }
		if ((goPrev && canPrev) || (goNext && canNext))
		{
			g_Sel = shown[pos + (goPrev && canPrev ? -1 : 1)];
			g_PinnedCard = -1; g_ConfirmDelete = false; g_Renaming = false;
			if (g_View == 1 && !fs::exists(g_Runs[g_Sel].dir / "screenshot.png")) g_View = 0;
			ImGui::SetScrollY(0);
			return;
		}
	}
	std::string alias = v.player.value("alias", "");
	// view tabs
	bool hasShot = fs::exists(r.dir / "screenshot.png");
	float bx = pb.x - Ls(18);
	auto tab = [&](const char* label, int id, float w) {
		bool active = g_View == id;
		bool c = GrailButton(dl, label, ImVec2(bx - Ls(w), pa.y + Ls(16)), ImVec2(bx, pa.y + Ls(52)), label, active ? BTN_GOLD : BTN_CREAM);
		bx -= Ls(w + 8);
		if (c) g_View = id; };
	tab("All data", 2, 110);
	if (hasShot) tab("Screenshot", 1, 130);
	tab("Deck", 0, 90);
	if (GrailButton(dl, "delete", ImVec2(bx - Ls(100), pa.y + Ls(16)), ImVec2(bx, pa.y + Ls(52)), "Delete", BTN_BROWN, true, nullptr, 0, "snd_menu_settingsopen1")) { g_ConfirmDelete = true; g_Renaming = false; }
	bx -= Ls(108);
	if (!g_Renaming && GrailButton(dl, "rename", ImVec2(bx - Ls(110), pa.y + Ls(16)), ImVec2(bx, pa.y + Ls(52)), "Rename", BTN_CREAM, true, nullptr, 0, "snd_menu_settingsopen1"))
	{
		g_Renaming = true;
		g_RenameBuf = CustomName(r);
		if (g_RenameBuf.empty()) g_RenameBuf = ShortLabel(v, r);
		if (g_RenameBuf.size() > kMaxName) g_RenameBuf.resize(kMaxName);
		ImGui::GetIO().InputQueueCharacters.resize(0);
		g_RenameStart = g_RenameBuf;
		g_RenameOpenedMs = GetTickCount64();
	}
	std::string custom = CustomName(r);
	if (g_Renaming)
	{
		// name box over the title: type, Enter to save, Escape to cancel
		float left = pa.x + Ls(300), right = bx - Ls(110) + Ls(110), top = pa.y + Ls(14);
		ImVec2 oa(right - Ls(70), top + Ls(2)), ob(right, top + Ls(38));
		ImVec2 ca2(oa.x - Ls(96), top + Ls(2)), cb2(oa.x - Ls(8), top + Ls(38));
		ImVec2 fa(left, top), fb(ca2.x - Ls(10), top + Ls(40));
		dl->AddRectFilled(fa, fb, IM_COL32(255, 248, 232, 255), Ls(6));
		dl->AddRect(fa, fb, C_GOLD, Ls(6), 0, Ls(3));
		bool caret = fmod(ImGui::GetTime(), 1.0) < 0.6;
		std::string shown = g_RenameBuf.empty() ? std::string() : g_RenameBuf;
		float em = 15;
		while (em > 9 && TextSize(g_FontTitle, TitlePx(em), shown + "_").x > (fb.x - fa.x) - Ls(20)) em -= 0.5f;
		Text(dl, g_FontTitle, TitlePx(em), ImVec2(fa.x + Ls(10), (fa.y + fb.y) / 2), C_INK, shown);
		float tw = TextSize(g_FontTitle, TitlePx(em), shown).x;
		if (caret) dl->AddRectFilled(ImVec2(fa.x + Ls(12) + tw, fa.y + Ls(9)), ImVec2(fa.x + Ls(14) + tw, fb.y - Ls(9)), C_INK);
		if (g_RenameBuf.empty()) Text(dl, g_FontBody, BodyPx(9), ImVec2(fa.x + Ls(20), (fa.y + fb.y) / 2), C_INK_SOFT, "empty = default name");
		Text(dl, g_FontBody, BodyPx(8.5f), ImVec2((fa.x + fb.x) / 2, fb.y + Ls(10)), C_INK_SOFT, "Enter to save  -  Esc to cancel", 1);
		bool ok = GrailButton(dl, "renameok", oa, ob, "Save", BTN_GOLD, true, nullptr, 0, nullptr);
		bool cancel = GrailButton(dl, "renamecancel", ca2, cb2, "Cancel", BTN_CREAM, true, nullptr, 0, nullptr);
		// Save and Cancel appear where the Rename button was: the click (or double click) that opened the box must not press them
		if (GetTickCount64() - g_RenameOpenedMs < 400) ok = cancel = false;
		int typed = RenameTyping();
		if (ok || typed == 1) FinishRename(true);
		else if (cancel || typed == -1) FinishRename(false);
	}
	else
	{
		// title between the arrows and the buttons, shrunk to fit
		float left = pa.x + Ls(300), right = bx - Ls(112), mid = (left + right) / 2, room = right - left;
		std::string title = !custom.empty() ? custom + "  -  " + HeroName(hero) : (alias.empty() ? HeroName(hero) : alias) + "  -  " + HeroName(hero);
		float em = 17;
		while (em > 9 && TextSize(g_FontTitle, TitlePx(em), title).x > room) em -= 0.5f;
		Text(dl, g_FontTitle, TitlePx(em), ImVec2(mid, pa.y + Ls(32)), C_INK, title, 1);
		std::string sub = "Saved " + r.data.value("saved_at", r.id) + (r.data.contains("from_screenshot") ? "   (rebuilt from your end-screen screenshot)" : r.data.contains("imported_from") ? "   (imported from Run Archive)" : v.live ? "" : "   (from the game's run save)");
		float bem = 10;
		while (bem > 6 && TextSize(g_FontBody, BodyPx(bem), sub).x > room) bem -= 0.5f;
		Text(dl, g_FontBody, BodyPx(bem), ImVec2(mid, pa.y + Ls(58)), C_INK_SOFT, sub, 1);
	}

	// left column: portrait + stats + traits
	ImVec2 la(pa.x + Ls(18), pa.y + Ls(76)), lb(pa.x + Ls(300), pb.y - Ls(18));
	dl->AddRectFilled(la, lb, C_PARCH_DARK, Ls(10));
	dl->AddRect(la, lb, C_INK, Ls(10), 0, Ls(2));
	ImVec2 pa2(la.x + Ls(76), la.y + Ls(12)), pb2(la.x + Ls(206), la.y + Ls(142));
	dl->AddRectFilled(pa2, pb2, IM_COL32(52, 46, 70, 255), Ls(8));
	ImageFit(dl, HeroPortrait(hero), pa2, pb2);
	dl->AddRect(pa2, pb2, C_INK, Ls(8), 0, Ls(2));
	bool beat = BeatDarkDesire(r.data);
	if (beat) GrailBadge(dl, pa2, pb2, 50);
	Text(dl, g_FontTitle, TitlePx(12), ImVec2((la.x + lb.x) / 2, la.y + Ls(158)), C_INK, RankName(static_cast<int>(Num(v.player, "rank"))), 1);
	float y = la.y + Ls(186);
	if (beat) { Text(dl, g_FontBody, BodyPx(10), ImVec2((la.x + lb.x) / 2, la.y + Ls(178)), IM_COL32(150, 100, 10, 255), "Beat the Dark Desire", 1); y += Ls(12); }
	auto row = [&](const char* icon, const char* label, const char* key) {
		double val = Num(v.player, key, -12345);
		if (val == -12345) return;
		StatRow(dl, ImVec2(la.x + Ls(14), y), icon, label, Fmt(val)); y += Ls(22); };
	row("sUITextIcon_maxhp_0", "Max health", "maxhp");
	row("sUITextIcon_heal_0", "Health", "hp");
	row("sUITextIcon_energy_0", "Max energy", "maxmana");
	row("sUITextIcon_energize_0", "Base energy", "maxmana_base");
	row("sUITextIcon_energy_0", "Energy recovery", "mana_recovery");
	row("sUITextIcon_regen_0", "Regen", "regen_perm");
	row("sUITextIcon_regen_0", "Regen", "regen");
	row("sUITextIcon_wrath_0", "Wrath", "wrath_perm");
	row("sUITextIcon_coin_0", "Gold", "coins");
	row("sUITextIcon_type_0", "Trait slots", "max_traits");
	y += Ls(6);
	Text(dl, g_FontTitle, TitlePx(12), ImVec2(la.x + Ls(14), y + Ls(4)), C_INK, "Traits"); y += Ls(22);
	ImGui::SetCursorScreenPos(ImVec2(la.x + Ls(8), y));
	ImGui::BeginChild("##traits", ImVec2(lb.x - la.x - Ls(16), lb.y - y - Ls(8)), 0, ImGuiWindowFlags_NoBackground);
	ImDrawList* tdl = ImGui::GetWindowDrawList();
	for (size_t ti = 0; ti < v.traits.size(); ti++)
	{
		auto& t = v.traits[ti];
		int type = static_cast<int>(Num(t, "type")), lvl = static_cast<int>(Num(t, "level", 0));
		auto nm = v.traitNames.find(type);
		std::string key = nm != v.traitNames.end() ? nm->second : "";
		ImVec2 p = ImGui::GetCursorScreenPos();
		Tex ic = key.empty() ? Tex{} : Sprite("sTrait" + Pascal(key));
		if (ic.srv) ImageFit(tdl, ic, p, ImVec2(p.x + Ls(30), p.y + Ls(30)));
		else tdl->AddCircleFilled(ImVec2(p.x + Ls(15), p.y + Ls(15)), Ls(13), C_INK_SOFT);
		std::string tn = key.empty() ? "Trait #" + std::to_string(type) : Loc("trait_" + key + "_name", Pascal(key));
		Text(tdl, g_FontTitle, TitlePx(10.5f), ImVec2(p.x + Ls(38), p.y + Ls(9)), C_INK, tn + "  (level " + std::to_string(lvl + 1) + ")");
		std::string info = ti < v.traitText.size() ? v.traitText[ti] : "";
		float ih = 0;
		if (!info.empty())
		{
			static const json kNoVals = json::object();
			auto toks = CardTokens(info, kNoVals, C_INK_SOFT);
			ih = FlowTokens(tdl, toks, ImVec2(p.x + Ls(38), p.y + Ls(19)), Ls(222), BodyPx(8.5f) * 1.18f);
		}
		else if (!key.empty())
		{
			std::string fb = v.loading ? "..." : Loc_Clean(Loc("trait_" + key + "_info"));
			ImVec2 isz = TextSize(g_FontBody, BodyPx(8.5f), fb, Ls(220));
			tdl->AddText(g_FontBody, BodyPx(8.5f), ImVec2(p.x + Ls(38), p.y + Ls(18)), C_INK_SOFT, fb.c_str(), nullptr, Ls(220));
			ih = isz.y;
		}
		ImGui::Dummy(ImVec2(Ls(260), std::max(Ls(34), Ls(24) + ih)));
	}
	if (v.traits.empty()) ImGui::TextColored(ImColor(C_INK_SOFT), "No traits");
	ImGui::EndChild();

	// right area
	ImVec2 ra(pa.x + Ls(316), pa.y + Ls(76)), rb(pb.x - Ls(18), pb.y - Ls(18));
	if (g_View == 1 && hasShot)
	{
		Tex shot = Tex_GetAbs(r.dir / "screenshot.png");
		dl->AddRectFilled(ra, rb, IM_COL32(20, 18, 40, 255), Ls(10));
		ImageFit(dl, shot, ImVec2(ra.x + Ls(6), ra.y + Ls(6)), ImVec2(rb.x - Ls(6), rb.y - Ls(6)));
		dl->AddRect(ra, rb, C_INK, Ls(10), 0, Ls(2));
	}
	else if (g_View == 2)
	{
		dl->AddRectFilled(ra, rb, C_PARCH_DARK, Ls(10));
		dl->AddRect(ra, rb, C_INK, Ls(10), 0, Ls(2));
		ImGui::SetCursorScreenPos(ImVec2(ra.x + Ls(10), ra.y + Ls(10)));
		ImGui::BeginChild("##raw", ImVec2(rb.x - ra.x - Ls(20), rb.y - ra.y - Ls(60)), 0, ImGuiWindowFlags_NoBackground);
		ImGui::PushFont(g_FontBody); ImGui::SetWindowFontScale(0.40f * S);
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(ImColor(C_INK)));
		JsonTree(r.data, "run");
		ImGui::PopStyleColor();
		ImGui::SetWindowFontScale(1); ImGui::PopFont();
		ImGui::EndChild();
	}
	else
	{
		dl->AddRectFilled(ra, rb, IM_COL32(26, 23, 54, 255), Ls(10));
		dl->AddRect(ra, rb, C_INK, Ls(10), 0, Ls(2));
		Text(dl, g_FontTitle, TitlePx(13), ImVec2(ra.x + Ls(16), ra.y + Ls(20)), C_PARCH, "Deck  (" + std::to_string(v.deck.size()) + " cards)");
		Text(dl, g_FontBody, BodyPx(9), ImVec2(rb.x - Ls(16), ra.y + Ls(20)), IM_COL32(200, 190, 230, 255),
			v.renderedLive ? "Numbers exactly as shown at the end of the run" :
			v.rendered.empty() ? "Loading cards..." : !v.images.empty() && !v.images[0].empty() ? "Cards drawn by the game itself, trait bonuses included" : v.withTraits ? "Trait bonuses included  -  empty energy rings = cost removed by a trait" : "Card values (trait bonuses could not be applied)", 2);
		ImGui::SetCursorScreenPos(ImVec2(ra.x + Ls(12), ra.y + Ls(40)));
		ImGui::BeginChild("##deck", ImVec2(rb.x - ra.x - Ls(24), rb.y - ra.y - Ls(52)), 0, ImGuiWindowFlags_NoBackground);
		ImDrawList* ddl = ImGui::GetWindowDrawList();
		bool pics = !v.images.empty();
		for (auto& im : v.images) if (im.empty()) pics = false;
		float cw = Ls(pics ? 132 : 118), ch = cw * (pics ? kPicAspect : 180.f / 128.f), gap = Ls(12);
		int cols = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + gap) / (cw + gap)));
		ImVec2 o = ImGui::GetCursorScreenPos();
		o.y += Ls(8);
		int hovered = -1;
		for (size_t i = 0; i < v.deck.size(); i++)
		{
			ImVec2 a(o.x + (i % cols) * (cw + gap), o.y + (i / cols) * (ch + gap));
			bool hov = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(a, ImVec2(a.x + cw, a.y + ch));
			if (hov) hovered = static_cast<int>(i);
			static const json kEmpty = json::object();
			if (pics) DrawCardPicture(ddl, v.images[i], a, cw, hov);
			else DrawCard(ddl, v, v.deck[i], i < v.rendered.size() ? v.rendered[i] : kEmpty, a, cw, hov);
		}
		int rows = (static_cast<int>(v.deck.size()) + cols - 1) / cols;
		ImGui::Dummy(ImVec2(cols * (cw + gap), rows * (ch + gap) + Ls(16)));
		ImGui::EndChild();
		(void)hovered;
	}
}

static void DrawDeleteConfirm()
{
	if (!g_ConfirmDelete || g_Sel < 0 || g_Sel >= static_cast<int>(g_Runs.size())) return;
	ImDrawList* dl = ImGui::GetForegroundDrawList();
	ImVec2 sz = ImGui::GetIO().DisplaySize;
	dl->AddRectFilled(ImVec2(0, 0), sz, IM_COL32(10, 8, 24, 170));
	ImVec2 a = L(440, 270), b = L(840, 430);
	dl->AddRectFilled(ImVec2(a.x + Ls(5), a.y + Ls(6)), ImVec2(b.x + Ls(5), b.y + Ls(6)), IM_COL32(0, 0, 0, 120), Ls(12));
	dl->AddRectFilled(a, b, C_PARCH, Ls(12));
	dl->AddRect(a, b, C_INK, Ls(12), 0, Ls(3));
	Text(dl, g_FontTitle, TitlePx(15), ImVec2((a.x + b.x) / 2, a.y + Ls(38)), C_INK, "Delete this run?", 1);
	Text(dl, g_FontBody, BodyPx(10), ImVec2((a.x + b.x) / 2, a.y + Ls(70)), C_INK_SOFT, "It will be removed from Saved runs for good.", 1);
	if (GrailButton(dl, "delyes", L(480, 370), L(630, 410), "Delete", BTN_BROWN, true, nullptr, 0, "snd_menu_close"))
	{
		Runs_Delete(g_Runs[g_Sel]); g_Sel = -1; g_Pick.clear(); ReloadRuns(); g_ConfirmDelete = false; return;
	}
	if (GrailButton(dl, "delno", L(650, 370), L(800, 410), "Keep", BTN_CREAM)) g_ConfirmDelete = false;
	else if (ImGui::IsKeyPressed(ImGuiKey_Escape)) { g_ConfirmDelete = false; UI_PlaySound("snd_menu_close"); }
}

static void DrawBrowser(float cw, float ch)
{
	ImGui::SetNextWindowPos(ImVec2(0, 0));
	ImGui::SetNextWindowSize(ImVec2(cw, ch));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
	ImGui::Begin("##grail_runs", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
		ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	dl->AddRectFilled(ImVec2(0, 0), ImVec2(cw, ch), C_NIGHT);
	// stars
	for (int i = 0; i < 60; i++)
	{
		float x = std::fmod(i * 197.31f, 1280.f), yy = std::fmod(i * 89.17f, 720.f);
		float tw = 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 1.3f + i);
		dl->AddCircleFilled(L(x, yy), Ls(1.2f + (i % 3) * 0.6f), IM_COL32(150, 140, 255, static_cast<int>(60 + 120 * tw)));
	}
	ImVec2 pa = L(40, 28), pb = L(1240, 700);
	dl->AddRectFilled(ImVec2(pa.x + Ls(6), pa.y + Ls(8)), ImVec2(pb.x + Ls(6), pb.y + Ls(8)), IM_COL32(0, 0, 0, 110), Ls(14));
	dl->AddRectFilled(pa, pb, C_PARCH, Ls(14));
	dl->AddRect(pa, pb, C_INK, Ls(14), 0, Ls(3));
	dl->AddRect(ImVec2(pa.x + Ls(6), pa.y + Ls(6)), ImVec2(pb.x - Ls(6), pb.y - Ls(6)), C_PARCH_DARK, Ls(10), 0, Ls(2));
	// title ribbon
	Ribbon(dl, L(530, 10), L(750, 50), "Saved runs", 16);
	// close
	bool closeClicked = GrailButton(dl, "close", L(1150, 40), L(1226, 74), "Close", BTN_CREAM, true, nullptr, 0, "snd_menu_close");
	bool esc = !g_ConfirmDelete && !g_Renaming && ImGui::IsKeyPressed(ImGuiKey_Escape);
	if (esc) UI_PlaySound("snd_menu_close");
	if (esc && g_HeroMenu) { g_HeroMenu = false; esc = false; }   // Escape closes the drop-down first
	if (closeClicked || esc)
	{
		Log("[ui] browser closed (frame %llu)", (unsigned long long)g_Frame.load());
		g_DiagPassed = 0; g_DiagSwallowed = 0; g_DiagStartMs = GetTickCount64();
		if (g_Sel >= 0 && !ImGui::IsKeyPressed(ImGuiKey_Escape)) g_Open = false;
		else if (g_Sel >= 0) g_Sel = -1;
		else g_Open = false;
	}
	if (g_Open)
	{
		ImVec2 ca = L(48, 70), cb = L(1232, 692);
		if (g_Sel < 0 || g_Sel >= static_cast<int>(g_Runs.size())) DrawRunList(dl, ca, cb);
		else DrawRunDetail(dl, ca, cb);
		DrawDeleteConfirm();
	}
	ImGui::End();
	ImGui::PopStyleVar(2);
}

// ------------------------------------------------------------------ per-frame entry
static bool RectsOverlap(ImVec2 a, ImVec2 b, const GameRect& r)
{
	// the game's rects are (x, y, w, h); some calls use (x1, y1, x2, y2) - cover both readings
	float x1 = std::min(r.x, std::min(r.w, r.x - r.w / 2)), x2 = std::max(r.x + r.w, r.w);
	float y1 = std::min(r.y, std::min(r.h, r.y - r.h / 2)), y2 = std::max(r.y + r.h, r.h);
	return !(b.x < x1 || a.x > x2 || b.y < y1 || a.y > y2);
}

void UI_Frame(float cw, float ch)
{
	static bool styled = false;
	if (!styled)
	{
		ImGuiStyle& st = ImGui::GetStyle();
		st.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0.08f);
		st.Colors[ImGuiCol_ScrollbarGrab] = ImColor(C_INK_SOFT);
		st.Colors[ImGuiCol_ScrollbarGrabHovered] = ImColor(C_GOLD);
		st.Colors[ImGuiCol_ScrollbarGrabActive] = ImColor(C_GOLD);
		st.Colors[ImGuiCol_Text] = ImColor(C_INK);
		st.Colors[ImGuiCol_Separator] = ImColor(C_INK_SOFT);
		st.Colors[ImGuiCol_Header] = ImVec4(0, 0, 0, 0.06f);
		st.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.95f, 0.76f, 0.3f, 0.35f);
		st.ScrollbarSize = 12; st.ScrollbarRounding = 6;
		styled = true;
	}
	S = std::min(cw / 1280.f, ch / 720.f);
	OX = (cw - 1280.f * S) / 2; OY = (ch - 720.f * S) / 2;
	ImGui::GetStyle().ScrollbarSize = Ls(12);

	uint64_t f = g_Frame.load();
	bool endScreen = (g_EndScreenFrame.load() + 3 >= f && g_EndScreenFrame.load() > 0) || DebugFlag("debug_endscreen");
	bool menu = (g_MenuFrame.load() + 3 >= f && g_MenuFrame.load() > 0 && !endScreen) || DebugFlag("debug_menu");
	g_OverOurWidget = false;
	if (Battle_TakeReopenBrowser())
	{
		std::string res = Battle_LastResult();
		std::string keep = g_BattleMsg;
		OpenBrowser();
		g_BattleMsg = keep + (res == "A" ? "  -  " + g_LabelA + " won" : res == "B" ? "  -  " + g_LabelB + " won" : res == "draw" ? "  -  no winner" : "");
		// keep the same two decks picked (same order), so Battle! runs the match again straight away
		std::vector<int> again;
		for (auto& d : g_LastPickDirs)
			for (int i = 0; i < static_cast<int>(g_Runs.size()); i++)
				if (g_Runs[i].dir == d) { again.push_back(i); break; }
		if (again.size() == 2) { g_BattleMode = true; g_Pick = again; }
	}
	// debug: battle two saved runs named (part of the folder name, one per line) in debug_battlepick
	{
		static bool picked = false; std::error_code ec;
		if (!picked && f > 150 && GRM_DEBUG_FILE("debug_battlepick"))
		{
			picked = true;
			std::ifstream pf(g_ModDir / "debug_battlepick"); std::string a, b; std::getline(pf, a); std::getline(pf, b);
			g_Pick.clear(); ReloadRuns();
			for (const std::string& want : { a, b })
				for (int i = 0; i < static_cast<int>(g_Runs.size()); i++)
					if (!want.empty() && g_Runs[i].dir.filename().string().find(want) != std::string::npos) { g_Pick.push_back(i); break; }
			Log("[debug] battlepick %s / %s -> %zu found", a.c_str(), b.c_str(), g_Pick.size());
			StartBattle();
		}
	}
	g_BlockGameInput = g_Open;
	if (Battle_Active() && !g_Open) { HoverFrameEnd(); return; }

	if (g_Open)
	{
		DrawBrowser(cw, ch);
		// the game draws its own cursor underneath our screen, so draw it on top here
		DrawGameCursor();
		HoverFrameEnd();
		return;
	}

	ImDrawList* dl = ImGui::GetForegroundDrawList();
	if (endScreen)
	{
		g_LastEndScreen = f;
		// between "Take screenshot" (left) and "Finish run" (right)
		ImVec2 a = L(884, 649), b = L(1066, 693);
		std::string label = g_SaveState == SAVE_IDLE ? "Save run" : g_SaveState == SAVE_BUSY ? "Saving..." : g_SaveState == SAVE_DONE ? "Run saved!" : "Retry save";
		bool hov = false;
		bool clicked = GrailButton(dl, "saverun", a, b, label, BTN_CREAM, g_SaveState == SAVE_IDLE || g_SaveState == SAVE_FAIL, &hov,
			g_SaveState == SAVE_DONE ? IM_COL32(46, 120, 50, 255) : 0);
		g_OverOurWidget = hov;
		if (g_SaveState == SAVE_DONE) Text(dl, g_FontBody, BodyPx(9), ImVec2((a.x + b.x) / 2, b.y + Ls(12)), C_PARCH, "View it from the main menu", 1);
		if (g_SaveState == SAVE_FAIL && !g_SaveMsg.empty()) Text(dl, g_FontBody, BodyPx(9), ImVec2((a.x + b.x) / 2, b.y + Ls(12)), IM_COL32(255, 150, 150, 255), g_SaveMsg, 1);
		if (clicked)
		{
			g_SaveState = SAVE_BUSY;
			Hooks_QueueOnGameThread([] {
				std::string msg;
				bool ok = Runs_SaveCurrent(msg);
				g_SaveMsg = msg;
				g_SaveState = ok ? SAVE_DONE : SAVE_FAIL;
			});
		}
	}
	else if (g_LastEndScreen + 120 < f && g_SaveState != SAVE_BUSY)
	{
		g_SaveState = SAVE_IDLE; g_SaveMsg.clear();
	}

	if (menu)
	{
		static bool loaded = false;
		static ImVec2 pos(8, 106);          // under the trophy / dust banners, top-left
		static bool dragging = false;
		static ImVec2 dragOff;
		if (!loaded)
		{
			loaded = true;
			json j = SettingsLoad();
			if (j.contains("menu_button_x")) pos = ImVec2(j["menu_button_x"].get<float>(), j["menu_button_y"].get<float>());
		}
		const float bw = 170, bh = 40;
		ImGuiIO& io = ImGui::GetIO();
		ImVec2 mouseL((io.MousePos.x - OX) / S, (io.MousePos.y - OY) / S);
		bool hov = false;
		ImVec2 a = L(pos.x, pos.y), b = L(pos.x + bw, pos.y + bh);
		bool clicked = GrailButton(dl, "savedruns", a, b, "Saved runs", BTN_CREAM, !dragging, &hov, 0, "snd_menu_settingsopen1");
		// right-click + drag to move it anywhere; position is remembered
		if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) { dragging = true; dragOff = ImVec2(mouseL.x - pos.x, mouseL.y - pos.y); }
		if (dragging)
		{
			pos = ImVec2(std::clamp(mouseL.x - dragOff.x, 0.f, 1280.f - bw), std::clamp(mouseL.y - dragOff.y, 0.f, 720.f - bh));
			if (!ImGui::IsMouseDown(ImGuiMouseButton_Right))
			{
				dragging = false;
				SettingsSet("menu_button_x", pos.x); SettingsSet("menu_button_y", pos.y);
			}
		}
		else if (clicked) { OpenBrowser(); }
		if (hov && !dragging) Text(dl, g_FontBody, BodyPx(8), ImVec2((a.x + b.x) / 2, b.y + Ls(10)), C_PARCH, "right-click + drag to move", 1);
		g_OverOurWidget = g_OverOurWidget || hov || dragging;
		// one diagnostic picture of the menu layout per session (helps place things)
		static bool shot = false;
#ifndef GRM_PUBLIC
		if (!shot && !g_ScreenshotRequested.load()) { shot = true; g_ScreenshotTarget = g_ModDir / "menu_layout.png"; g_ScreenshotRequested = true; }
#endif
	}
	// over one of our buttons (Save run, Saved runs) the game's cursor would be hidden under the button
	if (g_OverOurWidget.load()) DrawGameCursor();
	HoverFrameEnd();
}
