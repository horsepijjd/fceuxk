// kinject <pid> <dll>: loads a DLL into a process of the same bitness (tests only).
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
	if (argc < 3)
		return 2;
	DWORD pid = strtoul(argv[1], NULL, 10);
	char full[MAX_PATH];
	GetFullPathNameA(argv[2], MAX_PATH, full, NULL);
	HANDLE p = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
	if (!p)
	{
		printf("OpenProcess failed %lu\n", GetLastError());
		return 3;
	}
	SIZE_T n = strlen(full) + 1;
	void *mem = VirtualAllocEx(p, NULL, n, MEM_COMMIT, PAGE_READWRITE);
	WriteProcessMemory(p, mem, full, n, NULL);
	HANDLE t = CreateRemoteThread(p, NULL, 0, (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleA("kernel32.dll"), "LoadLibraryA"), mem, 0, NULL);
	if (!t)
	{
		printf("CreateRemoteThread failed %lu\n", GetLastError());
		return 4;
	}
	WaitForSingleObject(t, 10000);
	DWORD code = 0;
	GetExitCodeThread(t, &code);
	printf("injected %s into %lu: %s\n", full, pid, code ? "ok" : "LoadLibrary failed");
	return code ? 0 : 5;
}
