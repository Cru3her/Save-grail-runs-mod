// version.dll proxy: forwards every export to the real system version.dll and starts the mod
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define EXPORTS(X) X(GetFileVersionInfoA) X(GetFileVersionInfoByHandle) X(GetFileVersionInfoExA) X(GetFileVersionInfoExW) \
	X(GetFileVersionInfoSizeA) X(GetFileVersionInfoSizeExA) X(GetFileVersionInfoSizeExW) X(GetFileVersionInfoSizeW) X(GetFileVersionInfoW) \
	X(VerFindFileA) X(VerFindFileW) X(VerInstallFileA) X(VerInstallFileW) X(VerLanguageNameA) X(VerLanguageNameW) X(VerQueryValueA) X(VerQueryValueW)

extern "C" {
#define DECL(n) void* p_##n = nullptr;
EXPORTS(DECL)
}

#define STUB(n) asm(".globl " #n "\n" #n ":\n\tjmp *p_" #n "(%rip)\n");
EXPORTS(STUB)

void Mod_Start(HMODULE self);

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		DisableThreadLibraryCalls(inst);
		wchar_t path[MAX_PATH];
		GetSystemDirectoryW(path, MAX_PATH);
		lstrcatW(path, L"\\version.dll");
		HMODULE real = LoadLibraryW(path);
		if (real)
		{
#define LOAD(n) p_##n = reinterpret_cast<void*>(GetProcAddress(real, #n));
			EXPORTS(LOAD)
		}
		Mod_Start(inst);
	}
	return TRUE;
}
