// refresh.exe <folder-or-file> [more...]
// Forces Explorer's thumbnail cache to re-extract .stl/.3mf/.obj/.3dm thumbnails (recursively) using
// whatever handler is currently registered, then tells Explorer to redraw those items.
// Goes through the real shell path (isolated dllhost), so it also verifies the registration.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <thumbcache.h>
#include <wrl/client.h>
#include <cstdio>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

static bool Wanted(const std::wstring& p) {
    const wchar_t* ext = PathFindExtensionW(p.c_str());
    return _wcsicmp(ext, L".stl") == 0 || _wcsicmp(ext, L".3mf") == 0 || _wcsicmp(ext, L".obj") == 0 || _wcsicmp(ext, L".3dm") == 0;
}

static void Collect(const std::wstring& dir, std::vector<std::wstring>& out) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring p = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) Collect(p, out);
        } else if (Wanted(p)) out.push_back(p);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { fwprintf(stderr, L"usage: refresh <folder|file>...\n"); return 2; }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ComPtr<IThumbnailCache> cache;
    HRESULT hr = CoCreateInstance(CLSID_LocalThumbnailCache, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&cache));
    if (FAILED(hr)) { fwprintf(stderr, L"thumbnail cache unavailable 0x%08X\n", hr); return 1; }
    std::vector<std::wstring> files;
    for (int i = 1; i < argc; ++i) {
        DWORD a = GetFileAttributesW(argv[i]);
        if (a == INVALID_FILE_ATTRIBUTES) continue;
        if (a & FILE_ATTRIBUTE_DIRECTORY) Collect(argv[i], files);
        else files.push_back(argv[i]);
    }
    const UINT sizes[] = {96, 256};
    int ok = 0, fail = 0;
    ULONGLONG t0 = GetTickCount64();
    for (auto& f : files) {
        ComPtr<IShellItem> item;
        if (FAILED(SHCreateItemFromParsingName(f.c_str(), nullptr, IID_PPV_ARGS(&item)))) { ++fail; continue; }
        bool good = true;
        for (UINT s : sizes) {
            ComPtr<ISharedBitmap> sb;
            WTS_CACHEFLAGS cf;
            hr = cache->GetThumbnail(item.Get(), s, WTS_FORCEEXTRACTION, &sb, &cf, nullptr);
            if (FAILED(hr)) { good = false; wprintf(L"FAIL 0x%08X  %s\n", (unsigned)hr, f.c_str()); break; }
        }
        good ? ++ok : ++fail;
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, f.c_str(), nullptr);
    }
    wprintf(L"refreshed %d file(s), %d failed, %.1f s\n", ok, fail, (GetTickCount64() - t0) / 1000.0);
    return fail ? 1 : 0;
}
