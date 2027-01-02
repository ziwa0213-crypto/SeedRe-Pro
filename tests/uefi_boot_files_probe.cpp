// Host-side disposable-image helper: writes UEFI boot files into a mounted
// offline VHDX without creating any firmware variables on the host.
#include "boot/bootself.h"

#include <windows.h>

#include <cstdio>
#include <string>

int wmain(int argc, wchar_t** argv) {
    if (argc != 5) return 2;
    std::string log, error;
    const bool ok = seedrecover::EnsureUefiBootFiles(
        argv[1], argv[2], argv[3], argv[4], true, log, error);
    std::printf("%s\n", log.c_str());
    if (!ok) std::fprintf(stderr, "error=%s\n", error.c_str());
    return ok ? 0 : 1;
}
