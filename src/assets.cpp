// Grail Runs mod - builds the pictures the Saved runs screen uses (card art, trait icons, portraits, UI pieces,
// fonts) from the player's own copy of the game (data.win) the first time the mod runs. Nothing from the game is
// shipped with the mod itself.
#include "mod.hpp"
#include <fstream>
#include <cstring>
#include <map>
#include <set>
#include "stb_image.h"
#include "stb_image_write.h"
extern "C" {
#include "bzlib.h"
}

namespace {

constexpr int kExtractorVersion = 2;

struct Blob { const uint8_t* p = nullptr; size_t n = 0; };

struct DataWin
{
	HANDLE file = INVALID_HANDLE_VALUE, map = nullptr;
	const uint8_t* d = nullptr; size_t n = 0;
	std::map<std::string, std::pair<uint32_t, uint32_t>> chunks;   // name -> (offset of contents, size)
	bool Open(const fs::path& p)
	{
		file = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
		if (file == INVALID_HANDLE_VALUE) return false;
		LARGE_INTEGER sz{}; GetFileSizeEx(file, &sz); n = static_cast<size_t>(sz.QuadPart);
		map = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
		if (!map) return false;
		d = static_cast<const uint8_t*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0));
		if (!d || n < 16 || memcmp(d, "FORM", 4) != 0) return false;
		for (size_t pos = 8; pos + 8 <= n;)
		{
			std::string name(reinterpret_cast<const char*>(d + pos), 4);
			uint32_t s = U(pos + 4);
			chunks[name] = { static_cast<uint32_t>(pos + 8), s };
			pos += 8 + static_cast<size_t>(s);
		}
		return true;
	}
	~DataWin()
	{
		if (d) UnmapViewOfFile(d);
		if (map) CloseHandle(map);
		if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
	}
	uint32_t U(size_t p) const { uint32_t v = 0; if (p + 4 <= n) memcpy(&v, d + p, 4); return v; }
	uint16_t H(size_t p) const { uint16_t v = 0; if (p + 2 <= n) memcpy(&v, d + p, 2); return v; }
	int16_t SH(size_t p) const { return static_cast<int16_t>(H(p)); }
	std::string Str(uint32_t p) const
	{
		if (p < 4 || p >= n) return {};
		uint32_t len = U(p - 4); if (len > 4096 || p + len > n) return {};
		return std::string(reinterpret_cast<const char*>(d + p), len);
	}
	bool Has(const char* c) const { return chunks.count(c) != 0; }
};

struct Tpag { int sx, sy, sw, sh, tx, ty, tw, th, bw, bh, page; };
static Tpag ReadTpag(const DataWin& w, uint32_t p)
{
	Tpag t{};
	int* f = &t.sx;
	for (int i = 0; i < 11; i++) f[i] = w.H(p + 2 * i);
	return t;
}
static bool Trivial(const Tpag& t) { return t.sw <= 1 && t.sh <= 1; }

struct Image
{
	int w = 0, h = 0; std::vector<uint8_t> px;
	void Init(int W, int H) { w = W; h = H; px.assign(static_cast<size_t>(W) * H * 4, 0); }
	uint8_t* At(int x, int y) { return &px[(static_cast<size_t>(y) * w + x) * 4]; }
	const uint8_t* At(int x, int y) const { return &px[(static_cast<size_t>(y) * w + x) * 4]; }
};

// ---------------------------------------------------------------- texture pages
// Each needed rectangle of a page is copied out while the page is decoded, so a whole 8192x8192 page never
// has to sit in memory.
struct Want { int x, y, w, h; Image* out; };

struct ByteSource
{
	// either plain bytes or a bzip2 stream, read one byte at a time
	const uint8_t* plain = nullptr; size_t plainLen = 0, plainPos = 0;
	bool bz = false; bz_stream s{}; std::vector<uint8_t> buf; size_t bufPos = 0, bufLen = 0; bool end = false;
	bool InitBz(const uint8_t* p, size_t n)
	{
		bz = true; memset(&s, 0, sizeof s);
		if (BZ2_bzDecompressInit(&s, 0, 0) != BZ_OK) return false;
		s.next_in = const_cast<char*>(reinterpret_cast<const char*>(p)); s.avail_in = static_cast<unsigned>(n);
		buf.resize(1 << 20);
		return true;
	}
	~ByteSource() { if (bz) BZ2_bzDecompressEnd(&s); }
	bool Fill()
	{
		if (end) return false;
		s.next_out = reinterpret_cast<char*>(buf.data()); s.avail_out = static_cast<unsigned>(buf.size());
		int r = BZ2_bzDecompress(&s);
		bufLen = buf.size() - s.avail_out; bufPos = 0;
		if (r == BZ_STREAM_END) end = true;
		else if (r != BZ_OK) { end = true; return bufLen > 0; }
		return bufLen > 0 || !end;
	}
	uint8_t pre[4] = {}; int preN = 0, preI = 0;     // bytes put back in front of the stream
	int Next()
	{
		if (preI < preN) return pre[preI++];
		if (!bz) return plainPos < plainLen ? plain[plainPos++] : -1;
		while (bufPos >= bufLen) { if (!Fill() && bufPos >= bufLen) return -1; }
		return buf[bufPos++];
	}
};

static int SX(int v, int bits) { v &= (1 << bits) - 1; return v >= (1 << (bits - 1)) ? v - (1 << bits) : v; }

// GameMaker's "fioq" image format (an early draft of QOI)
static void DecodeQoi(ByteSource& src, int w, int h, std::vector<Want>& wants)
{
	// rows -> the wants that cover them
	std::vector<std::vector<Want*>> rows(h);
	for (auto& wt : wants)
	{
		wt.out->Init(wt.w, wt.h);
		for (int y = std::max(0, wt.y); y < std::min(h, wt.y + wt.h); y++) rows[y].push_back(&wt);
	}
	uint8_t idx[64][4] = {};
	int r = 0, g = 0, b = 0, a = 255, run = 0;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
		{
			if (run > 0) run--;
			else
			{
				int b1 = src.Next();
				if (b1 < 0) { /* truncated: leave the rest transparent */ }
				else if ((b1 & 0xc0) == 0x00) { r = idx[b1 & 0x3f][0]; g = idx[b1 & 0x3f][1]; b = idx[b1 & 0x3f][2]; a = idx[b1 & 0x3f][3]; }
				else if ((b1 & 0xe0) == 0x40) run = b1 & 0x1f;
				else if ((b1 & 0xe0) == 0x60) { int b2 = src.Next(); run = (((b1 & 0x1f) << 8) | b2) + 32; }
				else if ((b1 & 0xc0) == 0x80) { r = (r + SX(b1 >> 4, 2)) & 255; g = (g + SX(b1 >> 2, 2)) & 255; b = (b + SX(b1, 2)) & 255; }
				else if ((b1 & 0xe0) == 0xc0)
				{
					int b2 = src.Next(); int m = (b1 << 8) | b2;
					r = (r + SX(m >> 8, 5)) & 255; g = (g + SX(m >> 4, 4)) & 255; b = (b + SX(m, 4)) & 255;
				}
				else if ((b1 & 0xf0) == 0xe0)
				{
					int b2 = src.Next(), b3 = src.Next(); int m = (b1 << 16) | (b2 << 8) | b3;
					r = (r + SX(m >> 15, 5)) & 255; g = (g + SX(m >> 10, 5)) & 255; b = (b + SX(m >> 5, 5)) & 255; a = (a + SX(m, 5)) & 255;
				}
				else
				{
					if (b1 & 8) r = src.Next();
					if (b1 & 4) g = src.Next();
					if (b1 & 2) b = src.Next();
					if (b1 & 1) a = src.Next();
				}
				uint8_t* e = idx[(r ^ g ^ b ^ a) & 63]; e[0] = r; e[1] = g; e[2] = b; e[3] = a;
			}
			for (Want* wt : rows[y])
				if (x >= wt->x && x < wt->x + wt->w)
				{
					uint8_t* o = wt->out->At(x - wt->x, y - wt->y); o[0] = r; o[1] = g; o[2] = b; o[3] = a;
				}
		}
}

static bool DecodePage(const DataWin& w, int page, std::vector<Want>& wants)
{
	auto it = w.chunks.find("TXTR"); if (it == w.chunks.end()) return false;
	uint32_t o = it->second.first;
	uint32_t count = w.U(o); if (static_cast<uint32_t>(page) >= count) return false;
	uint32_t p = w.U(o + 4 + 4 * page);
	uint32_t len = w.U(p + 8), off = w.U(p + 24);
	if (off >= w.n) return false;
	if (len == 0 || off + len > w.n) len = static_cast<uint32_t>(std::min<size_t>(w.n - off, 512u << 20));
	const uint8_t* blob = w.d + off;
	if (memcmp(blob, "2zoq", 4) == 0)
	{
		int bw = blob[4] | (blob[5] << 8), bh = blob[6] | (blob[7] << 8);
		size_t start = 8; while (start + 3 < len && memcmp(blob + start, "BZh", 3) != 0) start++;
		ByteSource src; if (!src.InitBz(blob + start, len - start)) return false;
		// the decompressed data may or may not carry its own "fioq" header
		uint8_t head[12]; int got = 0;
		for (; got < 4; got++) { int c = src.Next(); if (c < 0) return false; head[got] = static_cast<uint8_t>(c); }
		if (memcmp(head, "fioq", 4) == 0) { for (; got < 12; got++) src.Next(); DecodeQoi(src, bw, bh, wants); return true; }
		// no header: the 4 bytes just read are already image data
		memcpy(src.pre, head, 4); src.preN = 4;
		DecodeQoi(src, bw, bh, wants);
		return true;
	}
	if (memcmp(blob, "fioq", 4) == 0)
	{
		int bw = blob[4] | (blob[5] << 8), bh = blob[6] | (blob[7] << 8);
		ByteSource src; src.plain = blob + 12; src.plainLen = len - 12;
		DecodeQoi(src, bw, bh, wants);
		return true;
	}
	if (memcmp(blob, "\x89PNG", 4) == 0)
	{
		int bw, bh, nc;
		unsigned char* px = stbi_load_from_memory(blob, static_cast<int>(len), &bw, &bh, &nc, 4);
		if (!px) return false;
		for (auto& wt : wants)
		{
			wt.out->Init(wt.w, wt.h);
			for (int y = 0; y < wt.h; y++)
				for (int x = 0; x < wt.w; x++)
				{
					int sx = wt.x + x, sy = wt.y + y; if (sx < 0 || sy < 0 || sx >= bw || sy >= bh) continue;
					memcpy(wt.out->At(x, y), px + (static_cast<size_t>(sy) * bw + sx) * 4, 4);
				}
		}
		stbi_image_free(px);
		return true;
	}
	return false;
}

// ---------------------------------------------------------------- building the pictures
struct Job
{
	std::vector<Tpag> frames;
	std::vector<Image> crops;    // the page rectangle of every frame (filled while decoding)
};

static Image Scaled(const Tpag& t, const Image& c)
{
	// the page rectangle stretched to its target size (nearest neighbour)
	if (t.sw == t.tw && t.sh == t.th) return c;
	Image o; o.Init(t.tw, t.th);
	for (int y = 0; y < t.th; y++)
		for (int x = 0; x < t.tw; x++)
		{
			int sx = std::min(c.w - 1, (int)((x + 0.5) * t.sw / t.tw)), sy = std::min(c.h - 1, (int)((y + 0.5) * t.sh / t.th));
			if (sx >= 0 && sy >= 0) memcpy(o.At(x, y), c.At(sx, sy), 4);
		}
	return o;
}
static Image Full(const Tpag& t, const Image& c)
{
	// the frame on its full sprite canvas
	Image s = Scaled(t, c), o; o.Init(std::max(1, t.bw), std::max(1, t.bh));
	for (int y = 0; y < s.h; y++)
		for (int x = 0; x < s.w; x++)
		{
			int X = t.tx + x, Y = t.ty + y; if (X < 0 || Y < 0 || X >= o.w || Y >= o.h) continue;
			memcpy(o.At(X, Y), s.At(x, y), 4);
		}
	return o;
}
static void Over(Image& dst, const Image& src)
{
	for (size_t i = 0; i + 3 < dst.px.size() && i + 3 < src.px.size(); i += 4)
	{
		const uint8_t* s = &src.px[i]; uint8_t* d = &dst.px[i];
		int sa = s[3]; if (!sa) continue;
		int da = d[3];
		int oa = sa + da * (255 - sa) / 255;
		for (int k = 0; k < 3; k++) d[k] = static_cast<uint8_t>(oa ? (s[k] * sa + d[k] * da * (255 - sa) / 255) / oa : 0);
		d[3] = static_cast<uint8_t>(oa);
	}
}
static bool SavePng(const fs::path& p, const Image& im)
{
	std::error_code ec; fs::create_directories(p.parent_path(), ec);
	return stbi_write_png(p.string().c_str(), im.w, im.h, 4, im.px.data(), im.w * 4) != 0;
}

static std::map<std::string, std::vector<uint32_t>> ReadSprites(const DataWin& w)
{
	std::map<std::string, std::vector<uint32_t>> out;
	auto it = w.chunks.find("SPRT"); auto tp = w.chunks.find("TPAG");
	if (it == w.chunks.end() || tp == w.chunks.end()) return out;
	uint32_t tlo = tp->second.first, thi = tlo + tp->second.second;
	auto isTpag = [&](uint32_t p) { return p >= tlo && p < thi; };
	uint32_t o = it->second.first, c = w.U(o);
	for (uint32_t i = 0; i < c && i < 100000; i++)
	{
		uint32_t p = w.U(o + 4 + 4 * i);
		std::string name = w.Str(w.U(p));
		if (name.empty()) continue;
		// the frame list: a count followed by that many texture-page entries
		for (uint32_t k = p + 56; k < p + 120; k += 4)
		{
			uint32_t n = w.U(k);
			if (n < 1 || n > 200) continue;
			bool ok = true;
			for (uint32_t j = 0; j < n && ok; j++) ok = isTpag(w.U(k + 4 + 4 * j));
			if (!ok) continue;
			std::vector<uint32_t> fr; for (uint32_t j = 0; j < n; j++) fr.push_back(w.U(k + 4 + 4 * j));
			out[name] = fr; break;
		}
	}
	return out;
}

struct FontInfo { uint32_t tpag = 0; std::vector<uint32_t> glyphs; };
static bool ReadFont(const DataWin& w, const char* want, FontInfo& fi)
{
	auto it = w.chunks.find("FONT"); auto tp = w.chunks.find("TPAG");
	if (it == w.chunks.end() || tp == w.chunks.end()) return false;
	uint32_t tlo = tp->second.first, thi = tlo + tp->second.second;
	uint32_t o = it->second.first, c = w.U(o);
	for (uint32_t i = 0; i < c && i < 10000; i++)
	{
		uint32_t p = w.U(o + 4 + 4 * i);
		if (w.Str(w.U(p)) != want) continue;
		uint32_t tk = 0;
		for (uint32_t k = p + 8; k < p + 60; k += 4) { uint32_t v = w.U(k); if (v >= tlo && v < thi) { tk = k; break; } }
		if (!tk) return false;
		fi.tpag = w.U(tk);
		for (uint32_t k = tk + 4; k < tk + 80; k += 4)
		{
			uint32_t n = w.U(k);
			if (n < 20 || n > 5000) continue;
			std::vector<uint32_t> ptrs; bool ok = true;
			for (uint32_t j = 0; j < n; j++) ptrs.push_back(w.U(k + 4 + 4 * j));
			for (uint32_t j = 0; j + 1 < n && ok; j++) ok = ptrs[j] < ptrs[j + 1];
			if (!ok || ptrs[0] <= k || ptrs[0] - k >= n * 4 + 16) continue;
			fi.glyphs = ptrs; return true;
		}
		return false;
	}
	return false;
}

const char* kUiSprites[] = {
	"sCard", "sCardPortraitEnchanted", "sCoin", "sUIArrow", "sUIBackSmall", "sUIBanner", "sUIBannerRight", "sUIBannerSingle", "sUIBoxDeco",
	"sUIBoxDeco2", "sUIBoxDecoSide", "sUIBoxInner", "sUIBoxInnerLight", "sUIButtonDeco", "sUICPLevelDots", "sUICircleDeco", "sUICursor",
	"sUIDeckView", "sUIDivider", "sUIHeart", "sUIHeroBannerSmall", "sUIIconCoin", "sUIIconCrit", "sUIInfo", "sUIManaBall", "sUINameBanner",
	"sUIPortrait", "sUIProgressDots", "sUIRankBanner", "sUIRarity", "sUISaveScreenshot", "sUITagBox", "sUITextIcons", "sUITooltipBack",
	"sUITrait", "sUITraitsBar", "sUITraitsBarCenter", "sUITrophy",
};

} // namespace

// Make sure GrailRunsMod\assets holds pictures built from this copy of the game. Returns false if they could not be made.
bool Assets_Ensure()
{
	std::error_code ec;
	fs::path dataWin = g_GameDir / "data.win";
	auto stamp = [&]() {
		json j; j["extractor"] = kExtractorVersion;
		j["data_win_size"] = static_cast<double>(fs::file_size(dataWin, ec));
		j["data_win_time"] = static_cast<double>(fs::last_write_time(dataWin, ec).time_since_epoch().count());
		return j;
	};
	fs::path marker = g_AssetDir / "extracted.json";
	{
		std::ifstream mf(marker); json m = json::parse(mf, nullptr, false);
		if (!m.is_discarded() && m == stamp()) return true;
	}
	DWORD t0 = GetTickCount();
	Log("[assets] building pictures from the game's data.win (first run or game updated)...");
	DataWin w;
	if (!w.Open(dataWin)) { Log("[assets] could not read %s", dataWin.string().c_str()); return false; }
	auto sprites = ReadSprites(w);
	if (sprites.empty()) { Log("[assets] no sprites found in data.win"); return false; }

	// what to build: (output file, frames, how)
	enum How { CROP0, FULL, LAYERED };
	struct Out { fs::path file; std::string sprite; int frame; How how; };
	std::vector<Out> outs;
	for (auto& [name, fr] : sprites)
	{
		if (name.rfind("sCard", 0) == 0 && name.rfind("sCardBack", 0) != 0)
			outs.push_back({ g_AssetDir / "cards" / (name + ".png"), name, 0, LAYERED });
		else if (name.rfind("sTrait", 0) == 0)
			outs.push_back({ g_AssetDir / "traits" / (name + ".png"), name, 0, CROP0 });
		else if (name.rfind("sPortraitCharacter", 0) == 0)
			outs.push_back({ g_AssetDir / "portraits" / (name + ".png"), name, 0, FULL });
	}
	std::set<std::string> ui(std::begin(kUiSprites), std::end(kUiSprites));
	for (auto& [name, fr] : sprites) if (name.rfind("sUITextIcon_", 0) == 0) ui.insert(name);
	for (auto& name : ui)
	{
		auto it = sprites.find(name); if (it == sprites.end()) continue;
		for (int f = 0; f < static_cast<int>(it->second.size()); f++)
			outs.push_back({ g_AssetDir / "ui" / (name + "_" + std::to_string(f) + ".png"), name, f, FULL });
	}
	// the golden grail (first frame only): the badge for runs that beat the Dark Desire
	if (sprites.count("sGrail")) outs.push_back({ g_AssetDir / "ui" / "sGrail_0.png", "sGrail", 0, CROP0 });
	FontInfo fTitle, fBody;
	bool haveTitle = ReadFont(w, "fnt_outline", fTitle), haveBody = ReadFont(w, "fnt_card_text", fBody);

	// every texture-page rectangle needed, grouped by page
	std::map<uint32_t, Image> crops;                // tpag offset -> its page rectangle
	std::map<int, std::vector<Want>> perPage;
	auto need = [&](uint32_t tp) {
		if (crops.count(tp)) return;
		Tpag t = ReadTpag(w, tp);
		Image& im = crops[tp];
		perPage[t.page].push_back({ t.sx, t.sy, std::max(1, t.sw), std::max(1, t.sh), &im });
	};
	for (auto& o : outs)
	{
		auto& fr = sprites[o.sprite];
		if (o.how == LAYERED) { for (auto tp : fr) need(tp); }
		else if (o.frame < static_cast<int>(fr.size())) need(fr[o.frame]);
	}
	if (haveTitle) need(fTitle.tpag);
	if (haveBody) need(fBody.tpag);
	for (auto& [page, wants] : perPage)
		if (!DecodePage(w, page, wants)) Log("[assets] texture page %d could not be read", page);

	int written = 0;
	for (auto& o : outs)
	{
		auto& fr = sprites[o.sprite];
		Image im;
		if (o.how == LAYERED)
		{
			Tpag t0 = ReadTpag(w, fr[0]);
			if (!Trivial(t0)) im = Scaled(t0, crops[fr[0]]);
			else
			{
				// the first frame is empty: the art is drawn in layers, later frames underneath
				Image canvas; canvas.Init(std::max(1, t0.bw), std::max(1, t0.bh));
				int x0 = 1 << 30, y0 = 1 << 30, x1 = 0, y1 = 0; bool any = false;
				for (int i = static_cast<int>(fr.size()) - 1; i >= 0; i--)
				{
					Tpag t = ReadTpag(w, fr[i]);
					Over(canvas, Full(t, crops[fr[i]]));
					if (!Trivial(t)) { any = true; x0 = std::min(x0, t.tx); y0 = std::min(y0, t.ty); x1 = std::max(x1, t.tx + t.tw); y1 = std::max(y1, t.ty + t.th); }
				}
				if (!any) { x0 = 0; y0 = 0; x1 = canvas.w; y1 = canvas.h; }
				x1 = std::min(x1, canvas.w); y1 = std::min(y1, canvas.h);
				im.Init(std::max(1, x1 - x0), std::max(1, y1 - y0));
				for (int y = 0; y < im.h; y++) for (int x = 0; x < im.w; x++) memcpy(im.At(x, y), canvas.At(x0 + x, y0 + y), 4);
			}
		}
		else
		{
			if (o.frame >= static_cast<int>(fr.size())) continue;
			Tpag t = ReadTpag(w, fr[o.frame]);
			im = o.how == CROP0 ? Scaled(t, crops[fr[o.frame]]) : Full(t, crops[fr[o.frame]]);
		}
		if (SavePng(o.file, im)) written++;
	}

	// fonts: the game's outline fonts, turned into crisp white glyphs (only the alpha is used)
	auto font = [&](const FontInfo& fi, const char* out) {
		Tpag t = ReadTpag(w, fi.tpag);
		Image im = Full(t, crops[fi.tpag]);
		for (size_t i = 0; i + 3 < im.px.size(); i += 4)
		{
			double cov = std::clamp((im.px[i + 3] - 128) / 16.0 + 0.5, 0.0, 1.0);
			im.px[i] = im.px[i + 1] = im.px[i + 2] = 255; im.px[i + 3] = static_cast<uint8_t>(cov * 255);
		}
		json gl = json::array();
		for (uint32_t g : fi.glyphs)
			gl.push_back({ { "c", w.H(g) }, { "x", w.H(g + 2) }, { "y", w.H(g + 4) }, { "w", w.H(g + 6) }, { "h", w.H(g + 8) },
				{ "shift", w.SH(g + 10) }, { "off", w.SH(g + 12) } });
		SavePng(g_AssetDir / "fonts" / (std::string(out) + ".png"), im);
		std::ofstream(g_AssetDir / "fonts" / (std::string(out) + ".json")) << json{ { "glyphs", gl }, { "size", { im.w, im.h } } }.dump();
	};
	if (haveTitle) font(fTitle, "font_title"); else Log("[assets] title font not found");
	if (haveBody) font(fBody, "font_body"); else Log("[assets] body font not found");

	std::ofstream(marker) << stamp().dump();
	Log("[assets] done: %d pictures in %.1f s", written, (GetTickCount() - t0) / 1000.0);
	return written > 0;
}
