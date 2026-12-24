// Names (type id -> internal key), localization, save.sav cache, saved runs
#include "mod.hpp"
#include <fstream>
#include <sstream>
#include <thread>
#include <chrono>
#include <ctime>
#include <unordered_map>

// ================================================================== names
static std::mutex g_NamesLock;
static Names g_Names;
static bool g_NamesDirty = false;

static void LoadMap(const json& j, const char* key, std::map<int, std::string>& m)
{
	if (!j.contains(key) || !j[key].is_object()) return;
	for (auto& [k, v] : j[key].items())
		if (v.is_string()) m[std::stoi(k)] = v.get<std::string>();
}

void Names_Load()
{
	std::lock_guard<std::mutex> lk(g_NamesLock);
	try
	{
		std::ifstream f(g_DataDir / "names.json");
		if (!f) return;
		json j = json::parse(f, nullptr, false);
		if (j.is_discarded()) return;
		LoadMap(j, "cards", g_Names.cards);
		LoadMap(j, "traits", g_Names.traits);
		LoadMap(j, "enchants", g_Names.enchants);
		LoadMap(j, "stickers", g_Names.stickers);
		Log("[names] loaded %zu cards, %zu traits, %zu enchants, %zu stickers",
			g_Names.cards.size(), g_Names.traits.size(), g_Names.enchants.size(), g_Names.stickers.size());
	}
	catch (...) {}
}

void Names_Save()
{
	std::lock_guard<std::mutex> lk(g_NamesLock);
	if (!g_NamesDirty) return;
	json j;
	auto put = [&](const char* key, const std::map<int, std::string>& m) {
		json o = json::object(); for (auto& [k, v] : m) o[std::to_string(k)] = v; j[key] = o; };
	put("cards", g_Names.cards); put("traits", g_Names.traits);
	put("enchants", g_Names.enchants); put("stickers", g_Names.stickers);
	std::ofstream f(g_DataDir / "names.json");
	f << j.dump(1);
	g_NamesDirty = false;
}

Names Names_Get() { std::lock_guard<std::mutex> lk(g_NamesLock); return g_Names; }

static void SetName(std::map<int, std::string>& m, int id, const std::string& key, const char* what)
{
	std::lock_guard<std::mutex> lk(g_NamesLock);
	auto it = m.find(id);
	if (it != m.end() && it->second == key) return;
	m[id] = key;
	g_NamesDirty = true;
	Log("[names] %s %d = %s", what, id, key.c_str());
}
void Names_SetCard(int t, const std::string& k) { SetName(g_Names.cards, t, k, "card"); }
void Names_SetTrait(int t, const std::string& k) { SetName(g_Names.traits, t, k, "trait"); }
void Names_SetEnchant(int t, const std::string& k) { SetName(g_Names.enchants, t, k, "enchant"); }
void Names_SetSticker(int t, const std::string& k) { SetName(g_Names.stickers, t, k, "sticker"); }

// ================================================================== localization
static std::unordered_map<std::string, std::string> g_Loc;

void Loc_Load()
{
	fs::path best;
	std::error_code ec;
	for (auto& e : fs::directory_iterator(g_GameDir, ec))
	{
		auto n = e.path().filename().string();
		if (n.rfind("localization", 0) == 0 && e.path().extension() == ".tsv") best = e.path();
	}
	if (best.empty()) { Log("[loc] no localization file found"); return; }
	std::ifstream f(best, std::ios::binary);
	std::string line;
	int english = 2;
	bool header = true;
	while (std::getline(f, line))
	{
		if (!line.empty() && line.back() == '\r') line.pop_back();
		std::vector<std::string> cols;
		size_t start = 0;
		for (;;)
		{
			size_t t = line.find('\t', start);
			cols.push_back(line.substr(start, t == std::string::npos ? std::string::npos : t - start));
			if (t == std::string::npos) break;
			start = t + 1;
		}
		if (header)
		{
			for (size_t i = 0; i < cols.size(); i++) if (cols[i] == "english") english = static_cast<int>(i);
			header = false;
			continue;
		}
		if (cols.size() > static_cast<size_t>(english) && !cols[0].empty()) g_Loc[cols[0]] = cols[english];
	}
	Log("[loc] %zu strings from %s", g_Loc.size(), best.filename().string().c_str());
}

static std::string NormKey(const std::string& in)
{
	std::string o;
	for (char c : in) if (isalnum(static_cast<unsigned char>(c))) o += static_cast<char>(tolower(static_cast<unsigned char>(c)));
	return o;
}

// e.g. prefix "card_", pascal "WindupKey" -> "windup_key" (if card_windup_key_name exists)
std::string Loc_FindKey(const std::string& prefix, const std::string& camel)
{
	static std::map<std::string, std::map<std::string, std::string>> idx;
	auto& m = idx[prefix];
	if (m.empty())
		for (auto& [k, v] : g_Loc)
		{
			if (k.size() <= prefix.size() + 5 || k.compare(0, prefix.size(), prefix) != 0 || k.compare(k.size() - 5, 5, "_name") != 0) continue;
			std::string mid = k.substr(prefix.size(), k.size() - prefix.size() - 5);
			m.emplace(NormKey(mid), mid);
		}
	auto it = m.find(NormKey(camel));
	return it == m.end() ? "" : it->second;
}

std::string Loc(const std::string& key, const std::string& fallback)
{
	auto it = g_Loc.find(key);
	return (it == g_Loc.end() || it->second.empty()) ? fallback : it->second;
}

std::string Loc_Clean(const std::string& in)
{
	std::string s = in, out;
	// {key} references
	for (int pass = 0; pass < 3; pass++)
	{
		out.clear();
		for (size_t i = 0; i < s.size(); i++)
		{
			if (s[i] == '{')
			{
				size_t e = s.find('}', i);
				if (e != std::string::npos) { out += Loc(s.substr(i + 1, e - i - 1), s.substr(i + 1, e - i - 1)); i = e; continue; }
			}
			out += s[i];
		}
		s = out;
	}
	out.clear();
	for (size_t i = 0; i < s.size(); i++)
	{
		char c = s[i];
		if (c == '<' && i + 1 < s.size() && isalpha(static_cast<unsigned char>(s[i + 1])))
		{
			size_t e = s.find('>', i);
			std::string tag = e == std::string::npos ? "" : s.substr(i + 1, e - i - 1);
			if (!tag.empty() && tag.find(' ') == std::string::npos)
			{
				std::string val;
				size_t eq = tag.find('=');
				if (eq != std::string::npos) { val = tag.substr(eq + 1); tag = tag.substr(0, eq); }
				for (auto& ch : tag) if (ch == '_') ch = ' ';
				tag[0] = static_cast<char>(toupper(static_cast<unsigned char>(tag[0])));
				out += tag;
				if (!val.empty()) out += " " + std::string(val.find('[') != std::string::npos || val.find('$') != std::string::npos ? "X" : val);
				i = e; continue;
			}
		}
		if (c == '[')
		{
			size_t e = s.find(']', i);
			if (e != std::string::npos) { out += "X"; i = e; continue; }
		}
		if (c == '$')
		{
			size_t e = i + 1;
			while (e < s.size() && (isalnum(static_cast<unsigned char>(s[e])) || s[e] == '_')) e++;
			out += "X"; i = e - 1; continue;
		}
		out += c;
	}
	return out;
}

// ================================================================== save.sav decoding + cache
bool DecodeGrailSave(const std::string& textIn, std::string& out)
{
	std::string text = textIn;
	while (!text.empty() && isspace(static_cast<unsigned char>(text.back()))) text.pop_back();
	if (text.size() < 4) return false;
	std::string b64;
	b64.reserve(text.size());
	for (size_t i = 1; i < text.size(); i += 3) { b64 += text[i]; if (i + 1 < text.size()) b64 += text[i + 1]; }
	static int8_t T[256]; static bool init = false;
	if (!init)
	{
		memset(T, -1, sizeof T);
		const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
		for (int i = 0; i < 64; i++) T[static_cast<uint8_t>(a[i])] = static_cast<int8_t>(i);
		init = true;
	}
	out.clear();
	int val = 0, bits = -8;
	for (unsigned char c : b64)
	{
		if (T[c] < 0) continue;
		val = (val << 6) + T[c]; bits += 6;
		if (bits >= 0) { out.push_back(static_cast<char>((val >> bits) & 0xFF)); bits -= 8; }
	}
	return !out.empty() && (out[0] == '{' || out[0] == '[');
}

struct CachedSave { json data; std::string when; fs::file_time_type mtime; };
static std::mutex g_CacheLock;
static std::map<std::string, CachedSave> g_Cache;

fs::path Data_GameSaveDir();
static fs::path SaveDir() { return Data_GameSaveDir(); }
fs::path Data_GameSaveDir()
{
	wchar_t buf[MAX_PATH];
	DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
	return n ? fs::path(buf) / L"grail" : fs::path();
}

static std::string NowStamp()
{
	time_t t = time(nullptr); tm lt{}; localtime_s(&lt, &t);
	char b[64]; strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", &lt);
	return b;
}

static void CacheThread()
{
	fs::path dir = SaveDir();
	Log("[cache] watching %s", dir.string().c_str());
	for (;;)
	{
		std::error_code ec;
		for (auto& e : fs::directory_iterator(dir, ec))
		{
			std::string name = e.path().filename().string();
			if (e.path().extension() != ".sav") continue;
			if (name.find("main") != std::string::npos || name.find("prog") != std::string::npos ||
				name.find("error") != std::string::npos || name.find("CORRUPT") != std::string::npos) continue;
			auto mt = fs::last_write_time(e.path(), ec);
			if (ec) continue;
			{
				std::lock_guard<std::mutex> lk(g_CacheLock);
				auto it = g_Cache.find(name);
				if (it != g_Cache.end() && it->second.mtime == mt) continue;
			}
			std::ifstream f(e.path(), std::ios::binary);
			std::stringstream ss; ss << f.rdbuf();
			std::string decoded;
			if (!DecodeGrailSave(ss.str(), decoded)) continue;
			json j = json::parse(decoded, nullptr, false);
			if (j.is_discarded() || !j.is_object()) continue;
			{
				std::lock_guard<std::mutex> lk(g_CacheLock);
				g_Cache[name] = { j, NowStamp(), mt };
			}
			std::ofstream o(g_DataDir / ("_last_" + name + ".json"));
			o << j.dump(1);
			Log("[cache] cached %s (%s)", name.c_str(), j.contains("deck") ? "has deck" : "no deck");
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
	}
}

void SaveCache_Start()
{
	// seed from last session's cache (in case the game was restarted mid-run)
	std::thread(CacheThread).detach();
}

static std::vector<double> DeckUids(const json& j)
{
	std::vector<double> u;
	if (j.contains("deck") && j["deck"].is_array())
		for (auto& c : j["deck"]) if (c.is_object() && c.contains("uid_num") && c["uid_num"].is_number()) u.push_back(c["uid_num"].get<double>());
	return u;
}

bool SaveCache_Get(json& out, std::string& when)
{
	std::lock_guard<std::mutex> lk(g_CacheLock);
	out = json::object();
	if (g_Cache.empty()) return false;
	// newest snapshot = the current run; other files only if they belong to the same run (share cards)
	auto newest = g_Cache.begin();
	for (auto it = g_Cache.begin(); it != g_Cache.end(); ++it) if (it->second.mtime > newest->second.mtime) newest = it;
	out[newest->first] = newest->second.data;
	when = newest->second.when;
	auto base = DeckUids(newest->second.data);
	for (auto& [k, v] : g_Cache)
	{
		if (k == newest->first) continue;
		auto u = DeckUids(v.data);
		bool shared = false;
		for (double a : u) { for (double b : base) if (a == b) { shared = true; break; } if (shared) break; }
		if (shared) out[k] = v.data;
	}
	return true;
}

// ================================================================== saved runs
std::atomic<bool> g_ScreenshotRequested{ false };
fs::path g_ScreenshotTarget;

static std::string HeroKey(int hero)
{
	switch (hero) { case 0: return "rat"; case 1: return "bunny"; case 2: return "squirrel"; case 3: return "doe"; default: return ""; }
}

static std::string HeroNameOf(int hero)
{
	static const char* fallback[] = { "Ratagnan", "Mabel", "Zappy", "Fay" };
	return Loc("hero_" + HeroKey(hero) + "_name", (hero >= 0 && hero < 4) ? fallback[hero] : "Hero " + std::to_string(hero));
}

static std::string SafeName(std::string s)
{
	for (auto& c : s) if (!isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') c = '_';
	return s;
}

bool Runs_SaveCurrent(std::string& message)
{
	json run;
	run["format"] = "grail-saved-run";
	run["mod_version"] = GRM_VERSION;
	run["saved_at"] = NowStamp();

	json snaps; std::string when;
	SaveCache_Get(snaps, when);
	run["save_snapshots"] = snaps;          // the game's own complete run save(s), exactly as the game wrote them
	run["save_snapshot_time"] = when;

	json live;
	bool haveLive = GetPlayerLive(live);
	if (haveLive) run["live_player"] = live;  // the player's state read straight from the game at the moment of saving
	{
		json rendered = RenderLiveDeck();    // exact numbers the game shows (traits included)
		if (!rendered.empty()) run["rendered_cards"] = rendered;
	}

	// choose the best source for the summary
	json player, deck, traits;
	if (haveLive && live.contains("deck") && live["deck"].is_array()) { player = live; deck = live["deck"]; traits = live.value("traits", json::array()); }
	for (auto& [name, s] : snaps.items())
	{
		if (!s.is_object() || !s.contains("player")) continue;
		if (player.is_null()) player = s["player"];
		if (deck.is_null() && s.contains("deck")) deck = s["deck"];
		if (traits.is_null() && s.contains("traits")) traits = s["traits"];
	}
	if (player.is_null() && deck.is_null())
	{
		message = "No run data found";
		Log("[runs] nothing to save (no live player, no save snapshot)");
		return false;
	}

	// learn names from string ids inside the live card / trait structs (if the game stores them)
	auto learn = [](const json& list, const char* prefix, void (*setter)(int, const std::string&)) {
		if (!list.is_array()) return;
		for (auto& c : list)
		{
			if (!c.is_object() || !c.contains("type") || !c["type"].is_number()) continue;
			int type = static_cast<int>(c["type"].get<double>());
			for (auto& [k, v] : c.items())
			{
				if (!v.is_string()) continue;
				std::string val = v.get<std::string>();
				if (val.empty() || val.size() > 60 || val[0] == '<') continue;
				if (!Loc(std::string(prefix) + val + "_name").empty()) { setter(type, val); break; }
			}
		}
	};
	if (haveLive)
	{
		learn(live.value("deck", json::array()), "card_", Names_SetCard);
		learn(live.value("traits", json::array()), "trait_", Names_SetTrait);
	}

	Names nm = Names_Get();
	json names; names["cards"] = json::object(); names["traits"] = json::object(); names["enchants"] = json::object(); names["stickers"] = json::object();
	for (auto& [k, v] : nm.cards) names["cards"][std::to_string(k)] = v;
	for (auto& [k, v] : nm.traits) names["traits"][std::to_string(k)] = v;
	for (auto& [k, v] : nm.enchants) names["enchants"][std::to_string(k)] = v;
	for (auto& [k, v] : nm.stickers) names["stickers"][std::to_string(k)] = v;
	run["names_at_save"] = names;

	json summary;
	int hero = player.is_object() ? player.value("hero", -1) : -1;
	summary["hero"] = hero;
	summary["hero_name"] = HeroNameOf(hero);
	summary["alias"] = player.is_object() ? player.value("alias", "") : "";
	summary["rank"] = player.is_object() ? player.value("rank", -1) : -1;
	summary["deck_size"] = deck.is_array() ? deck.size() : 0;
	summary["trait_count"] = traits.is_array() ? traits.size() : 0;
	summary["source"] = haveLive ? "live" : "snapshot";
	{
		std::string ending, result = GetRunResult(ending);
		if (!result.empty()) summary["result"] = result;          // "Victory" = beat the Dark Desire
		if (!ending.empty()) summary["ending"] = ending;
	}
	run["summary"] = summary;

	std::string stamp = run["saved_at"].get<std::string>();
	for (auto& c : stamp) if (c == ':' || c == ' ') c = (c == ' ' ? '_' : '-');
	fs::path dir = g_RunsDir / SafeName(stamp + "_" + summary["hero_name"].get<std::string>());
	std::error_code ec;
	fs::create_directories(dir, ec);
	{
		std::ofstream f(dir / "run.json");
		f << run.dump(1);
	}
	g_ScreenshotTarget = dir / "screenshot.png";
	g_ScreenshotRequested = true;
	message = "Run saved!";
	Log("[runs] saved run to %s (live=%d)", dir.string().c_str(), haveLive ? 1 : 0);
	return true;
}

// Reading and parsing every run.json takes a moment, so parsed runs are kept and only changed files are read again.
// Runs_Prewarm fills this on a background thread at startup.
struct ParsedRun { fs::file_time_type time; uintmax_t size = 0; json data; };
static std::mutex g_ParsedLock;
static std::map<std::string, ParsedRun> g_Parsed;

void Runs_Prewarm()
{
	std::thread([] { try { auto n = Runs_List().size(); Log("[runs] %zu saved runs read in the background", n); } catch (...) {} }).detach();
}

std::vector<SavedRun> Runs_List()
{
	std::lock_guard<std::mutex> lk(g_ParsedLock);
	std::vector<SavedRun> out;
	std::map<std::string, ParsedRun> keep;
	std::error_code ec;
	for (auto& e : fs::directory_iterator(g_RunsDir, ec))
	{
		if (!e.is_directory()) continue;
		fs::path file = e.path() / "run.json";
		std::error_code e1, e2;
		auto time = fs::last_write_time(file, e1);
		auto size = fs::file_size(file, e2);
		if (e1 || e2) continue;
		std::string key = e.path().string();
		auto it = g_Parsed.find(key);
		if (it != g_Parsed.end() && it->second.time == time && it->second.size == size) keep[key] = std::move(it->second);
		else
		{
			std::ifstream f(file);
			if (!f) continue;
			json j = json::parse(f, nullptr, false);
			if (j.is_discarded()) continue;
			keep[key] = { time, size, std::move(j) };
		}
		out.push_back({ e.path(), keep[key].data, e.path().filename().string() });
	}
	g_Parsed.swap(keep);
	std::sort(out.begin(), out.end(), [](const SavedRun& a, const SavedRun& b) {
		return a.data.value("saved_at", a.id) > b.data.value("saved_at", b.id); });
	return out;
}

// Give a saved run a name of the player's choosing (empty = back to the default). Written to run.json.
bool Runs_Rename(SavedRun& r, const std::string& name)
{
	std::ifstream f(r.dir / "run.json");
	json j = json::parse(f, nullptr, false);
	f.close();
	if (j.is_discarded() || !j.is_object()) return false;
	if (name.empty()) j.erase("name"); else j["name"] = name;
	std::error_code ec;
	fs::path tmp = r.dir / "run.json.tmp";
	{ std::ofstream o(tmp); if (!o) return false; o << j.dump(1); if (!o) return false; }
	fs::rename(tmp, r.dir / "run.json", ec);
	if (ec) return false;
	r.data = j;
	Log("[runs] renamed %s to \"%s\"", r.dir.filename().string().c_str(), name.c_str());
	return true;
}

bool Runs_Delete(const SavedRun& r)
{
	std::error_code ec;
	bool imported = r.data.contains("imported_from");
	fs::remove_all(r.dir, ec);
	if (imported) { fs::create_directories(r.dir, ec); std::ofstream(r.dir / "deleted") << "1"; }
	return !ec;
}

void Runs_ImportArchive()
{
#ifdef GRM_PUBLIC
	return;   // only for runs collected by an older private helper script
#endif
	std::error_code ec;
	fs::path src = g_DataDir / "runs";
	if (!fs::exists(src, ec)) return;
	int n = 0;
	for (auto& e : fs::directory_iterator(src, ec))
	{
		if (e.path().extension() != ".json") continue;
		std::string stem = e.path().stem().string();
		fs::path dst = g_RunsDir / (stem + "_imported");
		if (fs::exists(dst / "run.json", ec) || fs::exists(dst / "deleted", ec)) continue;
		std::ifstream f(e.path(), std::ios::binary);
		std::stringstream ss; ss << f.rdbuf();
		std::string text = ss.str();
		if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) text = text.substr(3);
		json a = json::parse(text, nullptr, false);
		if (a.is_discarded() || !a.is_object()) continue;
		json save;
		if (a.contains("raw_save") && a["raw_save"].is_string()) save = json::parse(a["raw_save"].get<std::string>(), nullptr, false);
		if (save.is_discarded() || !save.is_object())
		{
			// fall back to the archive's own copy of the fields
			save = json::object();
			json player = json::object();
			for (auto k : { "hero", "rank", "coins", "maxhp", "maxmana", "regen_perm", "wrath_perm", "max_traits" }) if (a.contains(k)) player[k] = a[k];
			save["player"] = player;
			save["deck"] = a.value("deck", json::array());
			save["traits"] = a.value("traits", json::array());
		}
		json run;
		run["format"] = "grail-saved-run";
		run["mod_version"] = GRM_VERSION;
		std::string when = a.value("captured_at", stem);
		for (auto& c : when) if (c == 'T') c = ' ';
		run["saved_at"] = when;
		run["imported_from"] = e.path().filename().string();
		run["save_snapshots"] = json::object({ { "save.sav", save } });
		int hero = save.contains("player") ? save["player"].value("hero", -1) : -1;
		json summary;
		summary["hero"] = hero;
		summary["hero_name"] = HeroNameOf(hero);
		summary["source"] = "archive";
		run["summary"] = summary;
		fs::create_directories(dst, ec);
		std::ofstream o(dst / "run.json");
		o << run.dump(1);
		n++;
	}
	if (n) Log("[runs] imported %d runs from the Run Archive", n);
}
