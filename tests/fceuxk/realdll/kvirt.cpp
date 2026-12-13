// kvirt.dll (tests only): gives n02's JUCE windows a virtual mouse so they can be driven with
// posted messages while the user keeps the real mouse and focus. Patches kailleraclient.dll's
// imports of GetCursorPos, GetMessagePos, WindowFromPoint, GetKeyState, GetAsyncKeyState,
// GetForegroundWindow and GetActiveWindow. State comes from the named mapping
// "Local\FKVirtualInput<pid>": int32 x, y (screen), int64 hwnd (target window), int32 buttons
// (bit 0 left), int32 active (1 = hooks on).
#include <windows.h>
#include <string.h>
#include <stdio.h>

#pragma pack(push, 4)
struct VirtualInput
{
	volatile LONG x, y;
	volatile LONGLONG hwnd;
	volatile LONG buttons;
	volatile LONG active;
};
#pragma pack(pop)

static VirtualInput *vi;
static BOOL (WINAPI *realGetCursorPos)(LPPOINT);
static DWORD (WINAPI *realGetMessagePos)(void);
static HWND (WINAPI *realWindowFromPoint)(POINT);
static SHORT (WINAPI *realGetKeyState)(int);
static SHORT (WINAPI *realGetAsyncKeyState)(int);
static HWND (WINAPI *realGetForegroundWindow)(void);
static HWND (WINAPI *realGetActiveWindow)(void);

static bool On() { return vi && vi->active; }

static BOOL WINAPI HookGetCursorPos(LPPOINT p)
{
	if (!On())
		return realGetCursorPos(p);
	p->x = vi->x;
	p->y = vi->y;
	return TRUE;
}
static DWORD WINAPI HookGetMessagePos(void)
{
	if (!On())
		return realGetMessagePos();
	return (DWORD)((vi->x & 0xFFFF) | ((vi->y & 0xFFFF) << 16));
}
static HWND WINAPI HookWindowFromPoint(POINT p)
{
	if (!On())
		return realWindowFromPoint(p);
	HWND h = (HWND)(LONG_PTR)vi->hwnd;
	RECT r;
	if (h && GetWindowRect(h, &r) && PtInRect(&r, p))
		return h;
	return realWindowFromPoint(p);
}
static SHORT WINAPI HookGetKeyState(int vk)
{
	if (On() && vk == VK_LBUTTON)
		return (vi->buttons & 1) ? (SHORT)0x8000 : 0;
	if (On() && vk == VK_RBUTTON)
		return (vi->buttons & 2) ? (SHORT)0x8000 : 0;
	return realGetKeyState(vk);
}
static SHORT WINAPI HookGetAsyncKeyState(int vk)
{
	if (On() && vk == VK_LBUTTON)
		return (vi->buttons & 1) ? (SHORT)0x8000 : 0;
	return realGetAsyncKeyState(vk);
}
static HWND WINAPI HookGetForegroundWindow(void)
{
	if (On() && vi->hwnd)
		return (HWND)(LONG_PTR)vi->hwnd;
	return realGetForegroundWindow();
}
static HWND WINAPI HookGetActiveWindow(void)
{
	if (On() && vi->hwnd)
		return (HWND)(LONG_PTR)vi->hwnd;
	return realGetActiveWindow();
}

static void Patch(HMODULE mod)
{
	BYTE *base = (BYTE *)mod;
	IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
	IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
	IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
	if (!dir.VirtualAddress)
		return;
	struct { const char *name; void *hook; void **real; } table[] = {
		{ "GetCursorPos", (void *)HookGetCursorPos, (void **)&realGetCursorPos },
		{ "GetMessagePos", (void *)HookGetMessagePos, (void **)&realGetMessagePos },
		{ "WindowFromPoint", (void *)HookWindowFromPoint, (void **)&realWindowFromPoint },
		{ "GetKeyState", (void *)HookGetKeyState, (void **)&realGetKeyState },
		{ "GetAsyncKeyState", (void *)HookGetAsyncKeyState, (void **)&realGetAsyncKeyState },
		{ "GetForegroundWindow", (void *)HookGetForegroundWindow, (void **)&realGetForegroundWindow },
		{ "GetActiveWindow", (void *)HookGetActiveWindow, (void **)&realGetActiveWindow },
	};
	HMODULE user32 = GetModuleHandleA("user32.dll");
	for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++)
		*table[i].real = (void *)GetProcAddress(user32, table[i].name);
	for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); d->Name; d++)
	{
		if (_stricmp((const char *)(base + d->Name), "user32.dll"))
			continue;
		IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
		IMAGE_THUNK_DATA *addrs = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);
		for (; names->u1.AddressOfData; names++, addrs++)
		{
			if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
				continue;
			const char *fn = (const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name;
			for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++)
			{
				if (strcmp(fn, table[i].name))
					continue;
				DWORD old;
				VirtualProtect(&addrs->u1.Function, sizeof(void *), PAGE_READWRITE, &old);
				addrs->u1.Function = (ULONG_PTR)table[i].hook;
				VirtualProtect(&addrs->u1.Function, sizeof(void *), old, &old);
			}
		}
	}
}

static DWORD WINAPI Watch(LPVOID)
{
	char name[64];
	snprintf(name, sizeof(name), "Local\\FKVirtualInput%lu", GetCurrentProcessId());
	HANDLE map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, name);
	if (!map)
		return 1;
	vi = (VirtualInput *)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 4096);
	HMODULE patched = NULL;
	for (;;)
	{
		HMODULE k = GetModuleHandleA("kailleraclient.dll");
		if (k && k != patched)
		{
			Patch(k);
			patched = k;
		}
		if (!k)
			patched = NULL;
		Sleep(20);
	}
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		HANDLE t = CreateThread(NULL, 0, Watch, NULL, 0, NULL);
		if (t)
			CloseHandle(t);
	}
	return TRUE;
}
