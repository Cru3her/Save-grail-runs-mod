// GameMaker (YYC) runtime access: script map, builtin function table, value helpers, crash guard
#include "mod.hpp"
#include <unordered_map>
#include <unordered_set>
#include <cstring>
#include <cstdarg>
#include <algorithm>
#include <set>

// ------------------------------------------------------------------ crash guard
static thread_local void* t_JmpBuf[5];
static thread_local bool t_Guard = false;
static thread_local int t_GuardFaults = 0;

static int g_UnguardedLogged = 0;
static std::set<std::string>* g_SeenErrors = nullptr;
static LONG CALLBACK GuardVeh(PEXCEPTION_POINTERS ep)
{
	if (!t_Guard)
	{
		// an error in the game's own code (not in a call we made): log each distinct one, then let the game handle it
		DWORD c = ep->ExceptionRecord->ExceptionCode;
		bool hard = c == EXCEPTION_ACCESS_VIOLATION || c == EXCEPTION_ILLEGAL_INSTRUCTION || c == EXCEPTION_INT_DIVIDE_BY_ZERO ||
			c == EXCEPTION_STACK_OVERFLOW || c == EXCEPTION_PRIV_INSTRUCTION;
		if ((hard || c == 0xE06D7363) && g_UnguardedLogged < 300)
		{
			extern void GM_NoteFault(EXCEPTION_POINTERS*);
			extern const char* GM_LastFaultNote();
			extern std::string GM_NameForAddress(const void*);
			extern std::string GM_ErrorText(EXCEPTION_POINTERS*);
			GM_NoteFault(ep);
			std::string key = std::string(hard ? "crash " : "error ") + GM_LastFaultNote();
			if (!g_SeenErrors) g_SeenErrors = new std::set<std::string>();
			if (g_SeenErrors->insert(key).second)
			{
				g_UnguardedLogged++;
				if (hard) Log("[crash] code %08lX at %p %s  %s", c, ep->ExceptionRecord->ExceptionAddress,
					GM_NameForAddress(ep->ExceptionRecord->ExceptionAddress).c_str(), GM_LastFaultNote());
				else
				{
					std::string txt = GM_ErrorText(ep);
					Log("[game error] %s%s%s", GM_LastFaultNote(), txt.empty() ? "" : "\n    ", txt.c_str());
				}
			}
		}
		return EXCEPTION_CONTINUE_SEARCH;
	}
	DWORD code = ep->ExceptionRecord->ExceptionCode;
	if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
		code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_PRIV_INSTRUCTION &&
		code != EXCEPTION_ARRAY_BOUNDS_EXCEEDED && code != EXCEPTION_DATATYPE_MISALIGNMENT &&
		code != 0xE06D7363 /* C++ throw = GML runtime error inside a call we made */)
		return EXCEPTION_CONTINUE_SEARCH;
	t_Guard = false;
	t_GuardFaults++;
	// remember where it went wrong: GML stack trace + C++ exception text, for the log
	{
		extern void GM_NoteFault(EXCEPTION_POINTERS*);
		GM_NoteFault(ep);
	}
	ep->ContextRecord->Rbp = reinterpret_cast<DWORD64>(t_JmpBuf[0]);
	ep->ContextRecord->Rip = reinterpret_cast<DWORD64>(t_JmpBuf[1]);
	ep->ContextRecord->Rsp = reinterpret_cast<DWORD64>(t_JmpBuf[2]);
	return EXCEPTION_CONTINUE_EXECUTION;
}

static thread_local char t_FaultNote[1024];
static thread_local RValue t_ExcRV{};
static thread_local bool t_HasExcRV = false;
static void** g_StackTop = nullptr;   // YYC's debug stack-trace list head (pushed/popped by every GML function)
static thread_local void* t_SavedTop = nullptr;

static bool FRead(const void* p, size_t n)
{
	MEMORY_BASIC_INFORMATION mbi{};
	if (!p || !VirtualQuery(p, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
	if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
	return reinterpret_cast<const char*>(p) + n <= reinterpret_cast<const char*>(mbi.BaseAddress) + mbi.RegionSize;
}
static void AppendStr(std::string& out, const void* p)
{
	if (!FRead(p, 1)) return;
	const char* c = static_cast<const char*>(p);
	for (int i = 0; i < 160 && FRead(c + i, 1) && c[i]; i++) { char ch = c[i]; if (ch < 32 || ch > 126) return; out += ch; }
}
const char* GM_LastFaultNote() { return t_FaultNote; }

// the readable error text GameMaker attaches to a runtime error ("ERROR in action number 1 ..."), if any
std::string GM_ErrorText(EXCEPTION_POINTERS* ep)
{
	std::string best;
	if (ep->ExceptionRecord->NumberParameters < 2) return best;
	void** obj = reinterpret_cast<void**>(ep->ExceptionRecord->ExceptionInformation[1]);
	auto grab = [&](const void* p) {
		if (!FRead(p, 1)) return;
		const char* c = static_cast<const char*>(p);
		std::string t;
		for (int i = 0; i < 1500 && FRead(c + i, 1) && c[i]; i++)
		{
			unsigned char ch = static_cast<unsigned char>(c[i]);
			if (ch == '\n' || ch == '\r' || ch == '\t') { if (!t.empty() && t.back() != ' ') t += " | "; continue; }
			if (ch < 32) return;
			t += static_cast<char>(ch);
		}
		if (t.size() > best.size() && (t.find("ERROR") != std::string::npos || t.find("error") != std::string::npos || t.size() > 40)) best = t;
	};
	for (int i = 0; i < 16 && FRead(obj + i, 8); i++)
	{
		grab(obj[i]);
		if (FRead(obj[i], 8)) grab(*static_cast<void**>(obj[i]));
	}
	return best;
}
void GM_NoteFault(EXCEPTION_POINTERS* ep)
{
	std::string n;
	char b[64]; snprintf(b, sizeof b, "code %08lX ", ep->ExceptionRecord->ExceptionCode); n += b;
	if (g_StackTop && FRead(g_StackTop, 8))
	{
		void** node = static_cast<void**>(*g_StackTop);
		for (int d = 0; d < 6 && node && node != t_SavedTop && FRead(node, 24); d++)
		{
			n += "<"; AppendStr(n, node[1]);
			snprintf(b, sizeof b, ":%d>", *reinterpret_cast<int*>(&node[2])); n += b;
			node = static_cast<void**>(node[0]);
		}
	}
	if (ep->ExceptionRecord->ExceptionCode == 0xE06D7363 && ep->ExceptionRecord->NumberParameters >= 2)
	{
		void** obj = reinterpret_cast<void**>(ep->ExceptionRecord->ExceptionInformation[1]);
		t_HasExcRV = false;
		if (FRead(obj, 16)) { memcpy(&t_ExcRV, obj, 16); t_HasExcRV = (RV_Kind(t_ExcRV) == K_OBJECT); }
		// inline text inside the thrown object
		if (FRead(obj, 64)) { std::string t; AppendStr(t, obj); if (t.size() > 8) n += " inl=" + t; }
		for (int i = 0; i < 16 && FRead(obj + i, 8); i++)
		{
			std::string t; AppendStr(t, obj[i]);
			if (t.size() > 3) { n += " msg[" + std::to_string(i) + "]=" + t; break; }
			if (FRead(obj[i], 8)) { std::string t2; AppendStr(t2, *static_cast<void**>(obj[i])); if (t2.size() > 3) { n += " msg*[" + std::to_string(i) + "]=" + t2; break; } }
		}
	}
	snprintf(t_FaultNote, sizeof t_FaultNote, "%s", n.c_str());
}

__attribute__((noinline)) bool GM_Guarded(const std::function<void()>& fn)
{
	// supports nesting: each level has its own landing point; a fault returns to the innermost one
	volatile void* saved[5];
	for (int i = 0; i < 5; i++) saved[i] = t_JmpBuf[i];
	volatile bool wasGuard = t_Guard;
	volatile void* savedTopOuter = t_SavedTop;
	t_SavedTop = g_StackTop ? *g_StackTop : nullptr;
	if (__builtin_setjmp(t_JmpBuf))
	{
		if (g_StackTop) *g_StackTop = t_SavedTop;
		for (int i = 0; i < 5; i++) t_JmpBuf[i] = const_cast<void*>(saved[i]);
		t_Guard = wasGuard;
		t_SavedTop = const_cast<void*>(savedTopOuter);
		Log("[guard] %s", t_FaultNote);
		if (t_HasExcRV) { t_HasExcRV = false; RValue ex = t_ExcRV; std::string m; bool okm = GM_Guarded([&] { m = GM_ReadStr(GM_StructGet(ex, "message")); }); if (okm && !m.empty()) Log("[guard] GML error: %s", m.c_str()); } Log("[guard] recovered from a fault inside guarded code (#%d)", t_GuardFaults);
		return false;
	}
	t_Guard = true;
	fn();
	for (int i = 0; i < 5; i++) t_JmpBuf[i] = const_cast<void*>(saved[i]);
	t_Guard = wasGuard;
	t_SavedTop = const_cast<void*>(savedTopOuter);
	return true;
}

// ------------------------------------------------------------------ sections
struct Section { uint8_t* start = nullptr; size_t size = 0; };
static bool GetSection(HMODULE mod, const char* name, Section& out)
{
	auto dos = reinterpret_cast<PIMAGE_DOS_HEADER>(mod);
	auto nt = reinterpret_cast<PIMAGE_NT_HEADERS>(reinterpret_cast<uint8_t*>(mod) + dos->e_lfanew);
	auto sec = IMAGE_FIRST_SECTION(nt);
	for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++)
		if (strncmp(reinterpret_cast<const char*>(sec[i].Name), name, 8) == 0)
		{
			out.start = reinterpret_cast<uint8_t*>(mod) + sec[i].VirtualAddress;
			out.size = sec[i].Misc.VirtualSize;
			return true;
		}
	return false;
}

// ------------------------------------------------------------------ script map
static std::unordered_map<std::string, void*> g_Scripts;

static void BuildScriptMap(HMODULE game, const Section& text, const Section& rdata)
{
	std::unordered_map<uintptr_t, std::string> names;
	for (size_t i = 1; i + 12 < rdata.size; i++)
	{
		if (rdata.start[i - 1] != 0 || rdata.start[i] != 'g') continue;
		const char* s = reinterpret_cast<const char*>(rdata.start + i);
		if (strncmp(s, "gml_Script_", 11) == 0 || strncmp(s, "gml_Object_", 11) == 0)
			names.emplace(reinterpret_cast<uintptr_t>(s), std::string(s, strnlen(s, rdata.size - i)));
	}
	std::unordered_map<uintptr_t, std::pair<uintptr_t, size_t>> best;
	for (size_t i = 0; i + 7 < text.size; i++)
	{
		uint8_t b0 = text.start[i], b1 = text.start[i + 1], b2 = text.start[i + 2];
		if ((b0 != 0x48 && b0 != 0x4C) || b1 != 0x8D || (b2 & 0xC7) != 0x05) continue;
		int32_t disp; memcpy(&disp, text.start + i + 3, 4);
		uintptr_t ip = reinterpret_cast<uintptr_t>(text.start + i);
		uintptr_t target = ip + 7 + disp;
		if (target < reinterpret_cast<uintptr_t>(rdata.start) || target >= reinterpret_cast<uintptr_t>(rdata.start) + rdata.size) continue;
		auto it = names.find(target);
		if (it == names.end()) continue;
		DWORD64 image_base = 0;
		PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(ip, &image_base, nullptr);
		if (!rf) continue;
		auto unwind = reinterpret_cast<uint8_t*>(image_base + rf->UnwindData);
		if ((unwind[0] >> 3) & UNW_FLAG_CHAININFO) continue;
		uintptr_t fn = image_base + rf->BeginAddress;
		size_t dist = ip - fn;
		if (dist >= 0x1000) continue;
		auto b = best.find(target);
		if (b == best.end() || dist < b->second.second) best[target] = { fn, dist };
	}
	for (auto& [str, v] : best) g_Scripts[names[str]] = reinterpret_cast<void*>(v.first);
	(void)game;
}

std::string GM_NameForAddress(const void* addr)
{
	static std::vector<std::pair<uintptr_t, const std::string*>> sorted;
	if (sorted.empty()) { for (auto& [n, a] : g_Scripts) sorted.push_back({ reinterpret_cast<uintptr_t>(a), &n }); std::sort(sorted.begin(), sorted.end()); }
	uintptr_t x = reinterpret_cast<uintptr_t>(addr);
	auto it = std::upper_bound(sorted.begin(), sorted.end(), std::make_pair(x, (const std::string*)nullptr),
		[](const auto& a, const auto& b) { return a.first < b.first; });
	if (it == sorted.begin()) return "";
	--it;
	if (x - it->first > 0x40000) return "";
	char b[32]; snprintf(b, sizeof b, "+0x%llx", static_cast<unsigned long long>(x - it->first));
	return *it->second + b;
}
std::string GM_StackNote()
{
	std::string n;
	if (!g_StackTop) return n;
	void** node = static_cast<void**>(*g_StackTop);
	for (int d = 0; d < 10 && node && FRead(node, 24); d++)
	{
		n += "<"; AppendStr(n, node[1]);
		char b[16]; snprintf(b, sizeof b, ":%d>", *reinterpret_cast<int*>(&node[2])); n += b;
		node = static_cast<void**>(node[0]);
	}
	return n;
}

void* GM_FindScript(const std::string& name)
{
	auto it = g_Scripts.find(name);
	return it == g_Scripts.end() ? nullptr : it->second;
}

// ------------------------------------------------------------------ builtin function table
struct RFunction { const char* name; BuiltinFn fn; int32_t argc; int32_t pad; };
static RFunction** g_FuncArray = nullptr;   // pointer to the_functions
static int32_t* g_FuncCount = nullptr;      // pointer to the_numb
static std::unordered_map<std::string, BuiltinFn> g_BuiltinCache;

static bool FindBuiltins(const Section& text)
{
	// Function_Add:  inc ecx; mov [the_numb], ecx; lea eax,[rcx-1]; movsxd rcx,eax; lea rdx,[rcx+rcx*2]; mov rax,[the_functions]
	static const uint8_t pat[] = { 0xFF,0xC1,0x89,0x0D,0,0,0,0,0x8D,0x41,0xFF,0x48,0x63,0xC8,0x48,0x8D,0x14,0x49,0x48,0x8B,0x05 };
	static const bool wild[] = { 0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0 };
	for (size_t i = 0; i + sizeof(pat) + 4 < text.size; i++)
	{
		bool ok = true;
		for (size_t k = 0; k < sizeof(pat); k++)
			if (!wild[k] && text.start[i + k] != pat[k]) { ok = false; break; }
		if (!ok) continue;
		uint8_t* p = text.start + i;
		int32_t d1; memcpy(&d1, p + 4, 4);
		int32_t d2; memcpy(&d2, p + 21, 4);
		g_FuncCount = reinterpret_cast<int32_t*>(p + 8 + d1);
		g_FuncArray = reinterpret_cast<RFunction**>(p + 25 + d2);
		Log("[gm] builtin table at %p, count at %p", g_FuncArray, g_FuncCount);
		return true;
	}
	Log("[gm] builtin table NOT found");
	return false;
}

bool GM_HasBuiltins() { return g_FuncArray && *g_FuncArray && g_FuncCount && *g_FuncCount > 0; }

static BuiltinFn FindBuiltin(const char* name)
{
	auto it = g_BuiltinCache.find(name);
	if (it != g_BuiltinCache.end()) return it->second;
	BuiltinFn fn = nullptr;
	if (GM_HasBuiltins())
	{
		RFunction* arr = *g_FuncArray;
		for (int i = 0; i < *g_FuncCount; i++)
			if (arr[i].name && strcmp(arr[i].name, name) == 0) { fn = arr[i].fn; break; }
	}
	if (!fn) Log("[gm] builtin '%s' not found", name);
	g_BuiltinCache[name] = fn;
	return fn;
}

static void* g_Self = nullptr;
static void* g_Other = nullptr;
void GM_SetSelf(void* self, void* other) { g_Self = self; g_Other = other; }
void* GM_Self() { return g_Self; }
void* GM_Other() { return g_Other; }

bool FindBuiltinPublic(const char* name) { return FindBuiltin(name) != nullptr; }
RValue GM_Builtin(const char* name, std::initializer_list<RValue> args)
{
	RValue result = RV_Undef();
	BuiltinFn fn = FindBuiltin(name);
	if (!fn) return result;
	std::vector<RValue> a(args);
	fn(&result, g_Self, g_Other, static_cast<int>(a.size()), a.data());
	return result;
}

// ------------------------------------------------------------------ values
RValue GM_Str(const char* s)
{
	static std::unordered_map<std::string, RefString*> pool;
	auto it = pool.find(s);
	RefString* ref;
	if (it != pool.end()) ref = it->second;
	else
	{
		ref = new RefString{ _strdup(s), 1 << 28, static_cast<int32_t>(strlen(s)) };
		pool[s] = ref;
	}
	RValue r{}; r.ptr = ref; r.kind = K_STRING;
	return r;
}

static bool Readable(const void* p, size_t n)
{
	if (!p || reinterpret_cast<uintptr_t>(p) < 0x10000) return false;
	MEMORY_BASIC_INFORMATION mbi{};
	if (!VirtualQuery(p, &mbi, sizeof(mbi))) return false;
	if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
	return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

std::string GM_ReadStr(const RValue& v)
{
	if (RV_Kind(v) != K_STRING) return "";
	auto ref = static_cast<const RefString*>(v.ptr);
	if (!Readable(ref, sizeof(RefString)) || !Readable(ref->thing, 1)) return "";
	return std::string(ref->thing, strnlen(ref->thing, 1 << 20));
}

bool GM_Num(const RValue& v, double& out)
{
	switch (RV_Kind(v))
	{
	case K_REAL: case K_BOOL: out = v.real; return true;
	case K_INT32: out = v.i32; return true;
	case K_INT64: out = static_cast<double>(v.i64); return true;
	default: return false;
	}
}

RValue GM_StructGet(const RValue& obj, const char* name)
{
	if (RV_Kind(obj) != K_OBJECT) return RV_Undef();
	return GM_Builtin("variable_struct_get", { obj, GM_Str(name) });
}

bool GM_IsStructLike(const RValue& v)
{
	if (RV_Kind(v) != K_OBJECT) return false;
	RValue r = GM_Builtin("is_struct", { v });
	double d = 0; return GM_Num(r, d) && d != 0;
}

static json DumpRec(const RValue& v, int depth, int& nodes, std::unordered_set<void*>& seen)
{
	if (--nodes < 0) return "<truncated>";
	switch (RV_Kind(v))
	{
	case K_REAL: return v.real;
	case K_INT32: return v.i32;
	case K_INT64: return v.i64;
	case K_BOOL: return v.real != 0;
	case K_STRING: return GM_ReadStr(v);
	case K_UNDEF: case K_NULL: return nullptr;
	case K_REF: return json{ { "$ref", v.i64 } };
	case K_PTR: return "<ptr>";
	case K_ARRAY:
	{
		if (depth <= 0) return "<array>";
		if (seen.count(v.ptr)) return "<cycle>";
		seen.insert(v.ptr);
		json arr = json::array();
		RValue lenv = GM_Builtin("array_length", { v });
		double len = 0; GM_Num(lenv, len);
		int n = static_cast<int>(len);
		if (n > 4000) n = 4000;
		for (int i = 0; i < n && nodes > 0; i++)
			arr.push_back(DumpRec(GM_Builtin("array_get", { v, RV_Real(i) }), depth - 1, nodes, seen));
		seen.erase(v.ptr);
		return arr;
	}
	case K_OBJECT:
	{
		double m = 0;
		if (GM_Num(GM_Builtin("is_method", { v }), m) && m != 0) return "<function>";
		if (!GM_IsStructLike(v)) return "<instance>";
		if (depth <= 0) return "<struct>";
		if (seen.count(v.ptr)) return "<cycle>";
		seen.insert(v.ptr);
		json obj = json::object();
		RValue names = GM_Builtin("variable_struct_get_names", { v });
		double len = 0; GM_Num(GM_Builtin("array_length", { names }), len);
		for (int i = 0; i < static_cast<int>(len) && nodes > 0; i++)
		{
			std::string key = GM_ReadStr(GM_Builtin("array_get", { names, RV_Real(i) }));
			if (key.empty()) continue;
			obj[key] = DumpRec(GM_Builtin("variable_struct_get", { v, GM_Str(key.c_str()) }), depth - 1, nodes, seen);
		}
		seen.erase(v.ptr);
		return obj;
	}
	default: return "<kind " + std::to_string(RV_Kind(v)) + ">";
	}
}

// How big would this value be written out as text (json_stringify expands shared parts every time they appear)?
// Counts every visit, stops as soon as the budget is used up; a loop back into itself counts as too big.
static bool TreeRec(const RValue& v, int& budget, std::vector<void*>& path)
{
	if (--budget < 0) return false;
	int k = RV_Kind(v);
	if (k != K_ARRAY && k != K_OBJECT) return true;
	if (k == K_OBJECT)
	{
		double m = 0;
		if (GM_Num(GM_Builtin("is_method", { v }), m) && m != 0) return true;
		if (!GM_IsStructLike(v)) return true;
	}
	for (void* p : path) if (p == v.ptr) return false;
	path.push_back(v.ptr);
	bool ok = true;
	if (k == K_ARRAY)
	{
		double len = 0; GM_Num(GM_Builtin("array_length", { v }), len);
		for (int i = 0; ok && i < static_cast<int>(len); i++) ok = TreeRec(GM_Builtin("array_get", { v, RV_Real(i) }), budget, path);
	}
	else
	{
		RValue names = GM_Builtin("variable_struct_get_names", { v });
		double len = 0; GM_Num(GM_Builtin("array_length", { names }), len);
		for (int i = 0; ok && i < static_cast<int>(len); i++)
		{
			std::string key = GM_ReadStr(GM_Builtin("array_get", { names, RV_Real(i) }));
			if (!key.empty()) ok = TreeRec(GM_Builtin("variable_struct_get", { v, GM_Str(key.c_str()) }), budget, path);
		}
	}
	path.pop_back();
	return ok;
}
bool GM_TreeFits(const RValue& v, int budget, int* used)
{
	std::vector<void*> path; int b = budget;
	bool ok = TreeRec(v, b, path);
	if (used) *used = budget - b;
	return ok;
}

// A bounded deep copy of plain data (arrays and plain structs of numbers/strings), done node by node.
// It never hands the value to json_stringify: right after a real run some game variables reach the game
// manager itself, and writing that out as text never ends (it ate all the PC's memory).
// Fails (returns false) on anything that is not plain data - methods, constructed structs, instances -
// on a loop, or when the budget runs out; the caller then keeps the original.
static bool CopyRec(const RValue& v, RValue& out, int& budget, std::vector<void*>& path)
{
	if (--budget < 0) return false;
	int k = RV_Kind(v);
	if (k != K_ARRAY && k != K_OBJECT) { out = v; return true; }
	for (void* p : path) if (p == v.ptr) return false;
	if (k == K_OBJECT)
	{
		double m = 0;
		if (GM_Num(GM_Builtin("is_method", { v }), m) && m != 0) return false;
		if (!GM_IsStructLike(v)) return false;
	}
	path.push_back(v.ptr);
	bool ok = true;
	if (k == K_ARRAY)
	{
		double len = 0; GM_Num(GM_Builtin("array_length", { v }), len);
		out = GM_Builtin("array_create", { RV_Real(len) });
		for (int i = 0; ok && i < static_cast<int>(len); i++)
		{
			RValue c = RV_Undef();
			ok = CopyRec(GM_Builtin("array_get", { v, RV_Real(i) }), c, budget, path);
			if (ok) GM_Builtin("array_set", { out, RV_Real(i), c });
		}
	}
	else
	{
		out = GM_Builtin("json_parse", { GM_Str("{}") });
		RValue names = GM_Builtin("variable_struct_get_names", { v });
		double len = 0; GM_Num(GM_Builtin("array_length", { names }), len);
		for (int i = 0; ok && i < static_cast<int>(len); i++)
		{
			std::string key = GM_ReadStr(GM_Builtin("array_get", { names, RV_Real(i) }));
			if (key.empty()) continue;
			RValue c = RV_Undef();
			ok = CopyRec(GM_Builtin("variable_struct_get", { v, GM_Str(key.c_str()) }), c, budget, path);
			if (ok) GM_Builtin("variable_struct_set", { out, GM_Str(key.c_str()), c });
		}
	}
	path.pop_back();
	return ok;
}
bool GM_DeepCopy(const RValue& v, RValue& out, int budget)
{
	std::vector<void*> path; int b = budget;
	return CopyRec(v, out, b, path) && RV_Kind(out) == RV_Kind(v);
}

json GM_Dump(const RValue& v, int maxDepth, int maxNodes)
{
	std::unordered_set<void*> seen;
	int nodes = maxNodes;
	return DumpRec(v, maxDepth, nodes, seen);
}

// ------------------------------------------------------------------ init
bool GM_Init()
{
	AddVectoredExceptionHandler(1, GuardVeh);
	HMODULE game = GetModuleHandleW(nullptr);
	Section text, rdata;
	if (!GetSection(game, ".text", text) || !GetSection(game, ".rdata", rdata))
	{
		Log("[gm] sections not found");
		return false;
	}
	BuildScriptMap(game, text, rdata);
	Log("[gm] mapped %zu compiled GML functions", g_Scripts.size());
	FindBuiltins(text);
	// find the stack-trace head global from a known function prologue:
	//   mov rax,[rip+X] ... lea rax,[rsp+..] ; mov [rip+X],rax
	if (auto fn = static_cast<uint8_t*>(GM_FindScript("gml_Script_card_new")))
	{
		for (int i = 0; i < 0x80 && !g_StackTop; i++)
			if (fn[i] == 0x48 && fn[i + 1] == 0x8B && fn[i + 2] == 0x05)
			{
				int32_t d; memcpy(&d, fn + i + 3, 4);
				uint8_t* tgt = fn + i + 7 + d;
				for (int j = i + 7; j < i + 40; j++)
					if (fn[j] == 0x48 && fn[j + 1] == 0x89 && fn[j + 2] == 0x05)
					{
						int32_t d2; memcpy(&d2, fn + j + 3, 4);
						if (fn + j + 7 + d2 == tgt) { g_StackTop = reinterpret_cast<void**>(tgt); break; }
					}
			}
	}
	Log("[gm] stack-trace head %p", g_StackTop);
	return !g_Scripts.empty();
}
