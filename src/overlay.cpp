// D3D11 overlay: Present hook, ImGui setup (with Grail's own font), textures, input, screenshots
#include "mod.hpp"
#include <d3d11.h>
#include <dxgi.h>
#include <fstream>
#include <thread>
#include <unordered_map>
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "safetyhook.hpp"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

ImFont* g_FontTitle = nullptr;
ImFont* g_FontBody = nullptr;

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
static safetyhook::InlineHook g_PresentHook, g_ResizeHook;
static std::atomic<PresentFn> o_Present{ nullptr };
static std::atomic<ResizeFn> o_Resize{ nullptr };

static ID3D11Device* g_Dev = nullptr;
static ID3D11DeviceContext* g_Ctx = nullptr;
static ID3D11RenderTargetView* g_Rtv = nullptr;
static HWND g_Hwnd = nullptr;
static WNDPROC g_OrigWndProc = nullptr;
static bool g_ImguiReady = false;
static bool g_Failed = false;

// ------------------------------------------------------------------ textures
static std::unordered_map<std::string, Tex> g_Tex;

bool Tex_IsLoaded(const fs::path& p) { return g_Tex.count(p.string()) > 0; }

Tex Tex_GetAbs(const fs::path& p)
{
	std::string key = p.string();
	auto it = g_Tex.find(key);
	if (it != g_Tex.end()) return it->second;
	Tex t{};
	{ std::error_code ec; if (!fs::exists(p, ec)) return t; }   // not there (yet): try again later
	if (g_Dev)
	{
		std::ifstream f(p, std::ios::binary);
		std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(f)), {});
		int w = 0, h = 0, n = 0;
		unsigned char* px = bytes.empty() ? nullptr : stbi_load_from_memory(bytes.data(), (int)bytes.size(), &w, &h, &n, 4);
		if (px)
		{
			D3D11_TEXTURE2D_DESC d{}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
			d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
			d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			D3D11_SUBRESOURCE_DATA s{ px, (UINT)(w * 4), 0 };
			ID3D11Texture2D* tex = nullptr;
			if (SUCCEEDED(g_Dev->CreateTexture2D(&d, &s, &tex)))
			{
				ID3D11ShaderResourceView* srv = nullptr;
				g_Dev->CreateShaderResourceView(tex, nullptr, &srv);
				tex->Release();
				t = { srv, w, h };
			}
			stbi_image_free(px);
		}
	}
	g_Tex[key] = t;
	return t;
}

Tex Tex_Get(const std::string& rel) { return Tex_GetAbs(g_AssetDir / rel); }

// ------------------------------------------------------------------ fonts from Grail's SDF atlases (pre-baked)
static ImFont* LoadBakedFont(const char* name)
{
	ImGuiIO& io = ImGui::GetIO();
	std::ifstream jf(g_AssetDir / "fonts" / (std::string(name) + ".json"));
	json meta = json::parse(jf, nullptr, false);
	if (meta.is_discarded() || !meta.contains("glyphs")) { Log("[overlay] font %s missing", name); return nullptr; }
	int lineH = meta["glyphs"][0]["h"].get<int>();
	static const ImWchar ranges[] = { 0x2026, 0x2026, 0 };
	ImFontConfig cfg; cfg.SizePixels = (float)lineH; cfg.GlyphRanges = ranges;
	snprintf(cfg.Name, sizeof cfg.Name, "%s", name);
	ImFont* font = io.Fonts->AddFontDefault(&cfg);
	struct G { int id, x, y, w, h; };
	std::vector<G> gl;
	for (auto& g : meta["glyphs"])
	{
		int w = g["w"], h = g["h"];
		int id = io.Fonts->AddCustomRectFontGlyph(font, (ImWchar)g["c"].get<int>(), w, h, (float)g["shift"].get<int>(), ImVec2((float)g["off"].get<int>(), 0));
		gl.push_back({ id, g["x"], g["y"], w, h });
	}
	font->FallbackChar = '?';
	static std::vector<std::pair<std::string, std::vector<G>>> pending;
	pending.push_back({ name, gl });
	return font;
}

static void BlitFontGlyphs(const char* name, ImFont* font)
{
	(void)font;
	ImGuiIO& io = ImGui::GetIO();
	unsigned char* atlas; int aw, ah;
	io.Fonts->GetTexDataAsRGBA32(&atlas, &aw, &ah);
	std::ifstream jf(g_AssetDir / "fonts" / (std::string(name) + ".json"));
	json meta = json::parse(jf, nullptr, false);
	int w, h, n;
	std::string pngPath = (g_AssetDir / "fonts" / (std::string(name) + ".png")).string();
	unsigned char* src = stbi_load(pngPath.c_str(), &w, &h, &n, 4);
	if (!src || meta.is_discarded()) return;
	// custom rects were registered in glyph order; find them by matching size order
	int idx = 0;
	for (int i = 0; i < io.Fonts->CustomRects.Size; i++)
	{
		ImFontAtlasCustomRect& r = io.Fonts->CustomRects[i];
		if (r.Font != font || idx >= (int)meta["glyphs"].size()) continue;
		auto& g = meta["glyphs"][idx++];
		int gx = g["x"], gy = g["y"];
		for (int yy = 0; yy < r.Height; yy++)
			for (int xx = 0; xx < r.Width; xx++)
			{
				const unsigned char* s = src + ((gy + yy) * w + gx + xx) * 4;
				unsigned char* d = atlas + ((r.Y + yy) * aw + r.X + xx) * 4;
				d[0] = 255; d[1] = 255; d[2] = 255; d[3] = s[3];
			}
	}
	stbi_image_free(src);
}

static void SetupImGui(IDXGISwapChain* sc)
{
	DXGI_SWAP_CHAIN_DESC sd{};
	sc->GetDesc(&sd);
	g_Hwnd = sd.OutputWindow;
	if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&g_Dev))))
	{
		Log("[overlay] swapchain has no D3D11 device");
		g_Failed = true;
		return;
	}
	g_Dev->GetImmediateContext(&g_Ctx);
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
	io.Fonts->AddFontDefault();
	g_FontTitle = LoadBakedFont("font_title");
	g_FontBody = LoadBakedFont("font_body");
	io.Fonts->Build();
	if (g_FontTitle) BlitFontGlyphs("font_title", g_FontTitle);
	if (g_FontBody) BlitFontGlyphs("font_body", g_FontBody);
	ImGui_ImplWin32_Init(g_Hwnd);
	ImGui_ImplDX11_Init(g_Dev, g_Ctx);
	g_OrigWndProc = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(g_Hwnd, GWLP_WNDPROC));
	extern LRESULT CALLBACK OverlayWndProc(HWND, UINT, WPARAM, LPARAM);
	SetWindowLongPtrW(g_Hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(OverlayWndProc));
	g_ImguiReady = true;
	Log("[overlay] ImGui ready (window %p, %ux%u, format %d)", g_Hwnd, sd.BufferDesc.Width, sd.BufferDesc.Height, sd.BufferDesc.Format);
}

static bool IsMouseMsg(UINT m) { return (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) || m == WM_INPUT; }
static bool IsKeyMsg(UINT m) { return (m >= WM_KEYFIRST && m <= WM_KEYLAST); }
static bool IsDiagMsg(UINT m) { return (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST && m != WM_MOUSEMOVE) || m == WM_KEYDOWN || m == WM_KEYUP; }

LRESULT CALLBACK OverlayWndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
	if (g_ImguiReady) ImGui_ImplWin32_WndProcHandler(h, m, w, l);
	bool modal = UI_WantsInput();
	// a press our UI took must not have its release (or a key's release) reach the game afterwards,
	// e.g. clicking Close: the release would otherwise land on whatever menu button is under the mouse
	static bool ownL = false, ownR = false;
	static bool ownKey[256] = {};
	if (IsDiagMsg(m)) g_DiagSwallowed++;   // undone below when passed on
	if (m == WM_LBUTTONUP && ownL) { ownL = false; return 0; }
	if (m == WM_RBUTTONUP && ownR) { ownR = false; return 0; }
	if ((m == WM_KEYUP || m == WM_SYSKEYUP) && w < 256 && ownKey[w]) { ownKey[w] = false; return 0; }
	if (modal && (IsMouseMsg(m) || IsKeyMsg(m)))
	{
		if (m == WM_LBUTTONDOWN || m == WM_LBUTTONDBLCLK) ownL = true;
		if (m == WM_RBUTTONDOWN || m == WM_RBUTTONDBLCLK) ownR = true;
		if ((m == WM_KEYDOWN || m == WM_SYSKEYDOWN) && w < 256) ownKey[w] = true;
		if (m == WM_MOUSEMOVE) { /* keep the game's cursor position updated */ }
		else return 0;
	}
	if (g_OverOurWidget.load() && (m == WM_LBUTTONDOWN || m == WM_LBUTTONDBLCLK)) { ownL = true; return 0; }
	if (g_OverOurWidget.load() && m == WM_LBUTTONUP) return 0;
	if (IsDiagMsg(m)) { g_DiagSwallowed--; g_DiagPassed++; }
	return CallWindowProcW(g_OrigWndProc, h, m, w, l);
}

std::atomic<uint64_t> g_DiagStartMs{ 0 };
std::atomic<int> g_DiagPassed{ 0 }, g_DiagSwallowed{ 0 };

// ------------------------------------------------------------------ screenshot
static void CaptureBackbuffer(IDXGISwapChain* sc, const fs::path& out)
{
	ID3D11Texture2D* back = nullptr;
	if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back)))) return;
	D3D11_TEXTURE2D_DESC d; back->GetDesc(&d);
	D3D11_TEXTURE2D_DESC sd = d; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	sd.MiscFlags = 0; sd.SampleDesc.Count = 1; sd.SampleDesc.Quality = 0; sd.MipLevels = 1; sd.ArraySize = 1;
	ID3D11Texture2D* staging = nullptr;
	if (SUCCEEDED(g_Dev->CreateTexture2D(&sd, nullptr, &staging)))
	{
		if (d.SampleDesc.Count > 1) g_Ctx->ResolveSubresource(staging, 0, back, 0, d.Format);
		else g_Ctx->CopyResource(staging, back);
		D3D11_MAPPED_SUBRESOURCE map;
		if (SUCCEEDED(g_Ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map)))
		{
			std::vector<unsigned char> px(d.Width * d.Height * 4);
			bool bgra = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
			for (UINT y = 0; y < d.Height; y++)
			{
				const unsigned char* s = static_cast<unsigned char*>(map.pData) + y * map.RowPitch;
				unsigned char* t = px.data() + y * d.Width * 4;
				for (UINT x = 0; x < d.Width; x++)
				{
					t[x * 4 + 0] = bgra ? s[x * 4 + 2] : s[x * 4 + 0];
					t[x * 4 + 1] = s[x * 4 + 1];
					t[x * 4 + 2] = bgra ? s[x * 4 + 0] : s[x * 4 + 2];
					t[x * 4 + 3] = 255;
				}
			}
			g_Ctx->Unmap(staging, 0);
			int w = d.Width, h = d.Height;
			std::thread([px = std::move(px), w, h, out] {
				std::string p = out.string();
				stbi_write_png(p.c_str(), w, h, 4, px.data(), w * 4);
				Log("[overlay] screenshot written %s", p.c_str());
			}).detach();
		}
		staging->Release();
	}
	back->Release();
}

// ------------------------------------------------------------------ present / resize
static HRESULT STDMETHODCALLTYPE D_Present(IDXGISwapChain* sc, UINT sync, UINT flags)
{
	PresentFn orig = o_Present.load();
	while (!orig) orig = o_Present.load();
	if (g_Failed || (flags & DXGI_PRESENT_TEST)) return orig(sc, sync, flags);
	if (!g_ImguiReady) SetupImGui(sc);
	if (!g_ImguiReady) return orig(sc, sync, flags);

	DXGI_SWAP_CHAIN_DESC sd{}; sc->GetDesc(&sd);
	if (sd.OutputWindow != g_Hwnd) return orig(sc, sync, flags);

	if (g_ScreenshotRequested.exchange(false)) CaptureBackbuffer(sc, g_ScreenshotTarget);

	if (!g_Rtv)
	{
		ID3D11Texture2D* back = nullptr;
		if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back))))
		{
			g_Dev->CreateRenderTargetView(back, nullptr, &g_Rtv);
			back->Release();
		}
	}
	ImGui_ImplDX11_NewFrame();
	ImGui_ImplWin32_NewFrame();
	ImGui::NewFrame();
	RECT rc{}; GetClientRect(g_Hwnd, &rc);
	UI_Frame(static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top));
	ImGui::Render();
	if (g_Rtv)
	{
		ID3D11RenderTargetView* prevRtv = nullptr; ID3D11DepthStencilView* prevDsv = nullptr;
		g_Ctx->OMGetRenderTargets(1, &prevRtv, &prevDsv);
		g_Ctx->OMSetRenderTargets(1, &g_Rtv, nullptr);
		ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
		g_Ctx->OMSetRenderTargets(1, &prevRtv, prevDsv);
		if (prevRtv) prevRtv->Release();
		if (prevDsv) prevDsv->Release();
	}
	return orig(sc, sync, flags);
}

static HRESULT STDMETHODCALLTYPE D_Resize(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl)
{
	if (g_Rtv) { g_Rtv->Release(); g_Rtv = nullptr; }
	ResizeFn orig = o_Resize.load();
	while (!orig) orig = o_Resize.load();
	return orig(sc, n, w, h, f, fl);
}

bool Overlay_Install()
{
	WNDCLASSEXW wc{ sizeof(wc) }; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"GrailRunsDummy";
	RegisterClassExW(&wc);
	HWND hw = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
	DXGI_SWAP_CHAIN_DESC sd{}; sd.BufferCount = 1; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.OutputWindow = hw; sd.SampleDesc.Count = 1; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
	IDXGISwapChain* sc = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
	HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
	if (FAILED(hr)) hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
	if (FAILED(hr)) { Log("[overlay] dummy device failed 0x%08lx", hr); DestroyWindow(hw); return false; }
	void** vt = *reinterpret_cast<void***>(sc);
	void* present = vt[8];
	void* resize = vt[13];
	sc->Release(); dev->Release(); ctx->Release(); DestroyWindow(hw);

	auto ph = safetyhook::InlineHook::create(present, reinterpret_cast<void*>(D_Present));
	if (!ph) { Log("[overlay] Present hook failed"); return false; }
	o_Present = ph->original<PresentFn>(); g_PresentHook = std::move(*ph);
	auto rh = safetyhook::InlineHook::create(resize, reinterpret_cast<void*>(D_Resize));
	if (rh) { o_Resize = rh->original<ResizeFn>(); g_ResizeHook = std::move(*rh); }
	Log("[overlay] Present hooked");
	return true;
}

HWND Overlay_GameWindow() { return g_Hwnd; }
