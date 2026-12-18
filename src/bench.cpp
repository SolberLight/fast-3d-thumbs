// bench.exe <handler> <size> <outdir|-> <files...>
//   handler = path to a DLL exporting DllGetClassObject (uses fast3dthumbs CLSID unless
//             "dll.dll|{CLSID}" given), or a registered {CLSID}.
// Times create+initialize+GetThumbnail per file, like Explorer does (no thumbcache).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <thumbcache.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cstdio>
#include <string>

using Microsoft::WRL::ComPtr;
typedef HRESULT(STDAPICALLTYPE* PFNGCO)(REFCLSID, REFIID, void**);
static const CLSID CLSID_Fast3DThumbs = {0x7a3d1c52, 0x9e4b, 0x4f1a, {0xb6, 0xc8, 0x2d, 0x5e, 0x8f, 0x01, 0x3a, 0x47}};

static HRESULT SavePng(HBITMAP hb, const std::wstring& path) {
    ComPtr<IWICImagingFactory> wic;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (FAILED(hr)) return hr;
    ComPtr<IWICBitmap> bmp;
    if (FAILED(hr = wic->CreateBitmapFromHBITMAP(hb, nullptr, WICBitmapUsePremultipliedAlpha, &bmp))) return hr;
    ComPtr<IWICStream> st;
    wic->CreateStream(&st);
    if (FAILED(hr = st->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return hr;
    ComPtr<IWICBitmapEncoder> enc;
    wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
    enc->Initialize(st.Get(), WICBitmapEncoderNoCache);
    ComPtr<IWICBitmapFrameEncode> fr;
    enc->CreateNewFrame(&fr, nullptr);
    fr->Initialize(nullptr);
    UINT w, h;
    bmp->GetSize(&w, &h);
    fr->SetSize(w, h);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    fr->SetPixelFormat(&fmt);
    fr->WriteSource(bmp.Get(), nullptr);
    fr->Commit();
    return enc->Commit();
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 5) { fwprintf(stderr, L"usage: bench <dll|{clsid}> <size> <outdir|-> files...\n"); return 2; }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::wstring handler = argv[1];
    UINT size = (UINT)_wtoi(argv[2]);
    std::wstring outdir = argv[3];
    ComPtr<IClassFactory> cf;
    CLSID clsid = CLSID_Fast3DThumbs;
    bool viaDll = handler[0] != L'{';
    if (viaDll) {
        size_t bar = handler.find(L'|');
        if (bar != std::wstring::npos) { CLSIDFromString(handler.substr(bar + 1).c_str(), &clsid); handler = handler.substr(0, bar); }
        HMODULE m = LoadLibraryW(handler.c_str());
        if (!m) { fwprintf(stderr, L"LoadLibrary failed %lu\n", GetLastError()); return 1; }
        auto gco = (PFNGCO)GetProcAddress(m, "DllGetClassObject");
        HRESULT hr = gco(clsid, IID_PPV_ARGS(&cf));
        if (FAILED(hr)) { fwprintf(stderr, L"DllGetClassObject 0x%08X\n", hr); return 1; }
    } else {
        CLSIDFromString(handler.c_str(), &clsid);
    }
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    double total = 0;
    int ok = 0;
    for (int i = 4; i < argc; ++i) {
        const wchar_t* file = argv[i];
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        ComPtr<IThumbnailProvider> tp;
        HRESULT hr = viaDll ? cf->CreateInstance(nullptr, IID_PPV_ARGS(&tp))
                            : CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&tp));
        HBITMAP hb = nullptr;
        WTS_ALPHATYPE at;
        if (SUCCEEDED(hr)) {
            ComPtr<IInitializeWithStream> iws;
            ComPtr<IInitializeWithFile> iwf;
            if (SUCCEEDED(tp.As(&iws))) {
                ComPtr<IStream> st;
                hr = SHCreateStreamOnFileEx(file, STGM_READ | STGM_SHARE_DENY_WRITE, 0, FALSE, nullptr, &st);
                if (SUCCEEDED(hr)) hr = iws->Initialize(st.Get(), STGM_READ);
            } else if (SUCCEEDED(tp.As(&iwf))) {
                hr = iwf->Initialize(file, STGM_READ);
            } else hr = E_NOINTERFACE;
            if (SUCCEEDED(hr)) hr = tp->GetThumbnail(size, &hb, &at);
        }
        QueryPerformanceCounter(&t1);
        double ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart;
        const wchar_t* name = PathFindFileNameW(file);
        if (SUCCEEDED(hr) && hb) {
            BITMAP bm{};
            GetObjectW(hb, sizeof(bm), &bm);
            wprintf(L"%8.1f ms  ok %4dx%-4d  %s\n", ms, bm.bmWidth, bm.bmHeight, name);
            total += ms;
            ++ok;
            if (outdir != L"-") {
                std::wstring base = name;
                SavePng(hb, outdir + L"\\" + base + L".png");
            }
            DeleteObject(hb);
        } else {
            wprintf(L"%8.1f ms  FAIL 0x%08X  %s\n", ms, (unsigned)hr, name);
        }
    }
    if (ok) wprintf(L"-- %d ok, avg %.1f ms\n", ok, total / ok);
    return 0;
}
