// fast3dthumbs — fast Windows Explorer thumbnail provider for STL, OBJ, 3MF and 3DM.
//
//  * STL : parsed (binary or ASCII) and rendered in-process by a small z-buffer
//          software rasterizer with supersampling. No process spawn, no GPU context.
//  * OBJ : Wavefront OBJ (v / f, polygons fan-triangulated), Y-up, rendered the same way.
//  * 3MF : shows the preview image the slicer already embedded in the file
//          (package thumbnail relationship, then Metadata/plate_1.png, ...).
//          If the file has none, the meshes are parsed and rendered like an STL.
//  * 3DM : Rhino files — shows the preview image Rhino stores in the file's
//          properties table (compressed DIB, decoded with a built-in inflate).
//
// The file type is detected from content, so one class handles every extension.
//
// Optional settings (HKCU\Software\Fast3DThumbs):
//   Color   REG_SZ  "RRGGBB"   model colour (default C9D3E0)
//   3MFMode REG_SZ  "embedded" (default: file's own thumbnail first)
//                   "plate"    (prefer slicer plate render Metadata/plate_1.png)
//                   "render"   (ignore embedded images, always render the mesh)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlwapi.h>
#include <thumbcache.h>
#include <msopc.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <new>
#include <vector>
#include <array>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <charconv>
#include <algorithm>

#pragma warning(disable : 4838)

using Microsoft::WRL::ComPtr;

// {7A3D1C52-9E4B-4F1A-B6C8-2D5E8F013A47}
static const CLSID CLSID_Fast3DThumbs = {0x7a3d1c52, 0x9e4b, 0x4f1a, {0xb6, 0xc8, 0x2d, 0x5e, 0x8f, 0x01, 0x3a, 0x47}};

static long g_dllRefs = 0;

// ---------------------------------------------------------------- settings
struct Settings {
    float r = 0xC9 / 255.f, g = 0xD3 / 255.f, b = 0xE0 / 255.f;
    int mode = 0; // 0 embedded, 1 plate, 2 render
};

static Settings LoadSettings() {
    Settings s;
    wchar_t buf[64];
    DWORD cb = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Fast3DThumbs", L"Color", RRF_RT_REG_SZ, nullptr, buf, &cb) == ERROR_SUCCESS) {
        const wchar_t* p = buf;
        if (*p == L'#') ++p;
        unsigned long v = wcstoul(p, nullptr, 16);
        if (wcslen(p) == 6) { s.r = ((v >> 16) & 255) / 255.f; s.g = ((v >> 8) & 255) / 255.f; s.b = (v & 255) / 255.f; }
    }
    cb = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Fast3DThumbs", L"3MFMode", RRF_RT_REG_SZ, nullptr, buf, &cb) == ERROR_SUCCESS) {
        if (_wcsicmp(buf, L"plate") == 0) s.mode = 1;
        else if (_wcsicmp(buf, L"render") == 0) s.mode = 2;
    }
    return s;
}

// ---------------------------------------------------------------- stream io
// Reads the whole stream. out gets data plus a trailing NUL; returns logical size in n.
static HRESULT ReadAll(IStream* s, std::vector<uint8_t>& out, size_t& n, ULONGLONG maxBytes) {
    LARGE_INTEGER zero{};
    s->Seek(zero, STREAM_SEEK_SET, nullptr);
    STATSTG st{};
    n = 0;
    if (SUCCEEDED(s->Stat(&st, STATFLAG_NONAME)) && st.cbSize.QuadPart > 0) {
        if (st.cbSize.QuadPart > maxBytes) return E_OUTOFMEMORY;
        out.resize((size_t)st.cbSize.QuadPart + 1);
        while (n < out.size() - 1) {
            ULONG rd = 0;
            ULONG want = (ULONG)std::min<size_t>(out.size() - 1 - n, 1u << 24);
            HRESULT hr = s->Read(out.data() + n, want, &rd);
            if (FAILED(hr)) return hr;
            if (rd == 0) break;
            n += rd;
        }
    } else {
        for (;;) {
            if (out.size() < n + (1u << 20) + 1) out.resize(n + (1u << 20) + 1);
            ULONG rd = 0;
            HRESULT hr = s->Read(out.data() + n, 1u << 20, &rd);
            if (FAILED(hr)) return hr;
            if (rd == 0) break;
            n += rd;
            if (n > maxBytes) return E_OUTOFMEMORY;
        }
    }
    out.resize(n + 1);
    out[n] = 0;
    return n ? S_OK : E_FAIL;
}

// Reads up to `want` bytes from the start of the stream.
static size_t ReadPrefix(IStream* s, std::vector<uint8_t>& out, size_t want) {
    LARGE_INTEGER zero{};
    s->Seek(zero, STREAM_SEEK_SET, nullptr);
    out.resize(want);
    size_t n = 0;
    while (n < want) {
        ULONG rd = 0;
        if (FAILED(s->Read(out.data() + n, (ULONG)std::min<size_t>(want - n, 1u << 24), &rd)) || rd == 0) break;
        n += rd;
    }
    out.resize(n);
    return n;
}

static ULONGLONG StreamSize(IStream* s) {
    STATSTG st{};
    return SUCCEEDED(s->Stat(&st, STATFLAG_NONAME)) ? st.cbSize.QuadPart : 0;
}

// ---------------------------------------------------------------- parsing helpers
static inline const char* SkipWs(const char* p, const char* e) {
    while (p < e && (unsigned char)*p <= ' ') ++p;
    return p;
}

static inline const char* ParseFloat(const char* p, const char* e, float& v) {
    p = SkipWs(p, e);
    if (p < e && *p == '+') ++p;
    auto r = std::from_chars(p, e, v);
    if (r.ec != std::errc()) return nullptr;
    return r.ptr;
}

static bool Contains(const uint8_t* d, size_t n, const char* needle) {
    size_t k = strlen(needle);
    for (size_t i = 0; i + k <= n; ++i)
        if (d[i] == (uint8_t)needle[0] && memcmp(d + i, needle, k) == 0) return true;
    return false;
}

static bool IsText(const uint8_t* d, size_t n) { return memchr(d, 0, std::min<size_t>(n, 8192)) == nullptr; }

// ---------------------------------------------------------------- STL
// Triangle soup: 9 floats per triangle.
static bool ParseSTL(const uint8_t* d, size_t n, std::vector<float>& tri) {
    bool startsSolid = n >= 5 && _strnicmp((const char*)d, "solid", 5) == 0;
    if (n >= 84) {
        uint32_t cnt;
        memcpy(&cnt, d + 80, 4);
        uint64_t need = 84ull + 50ull * cnt;
        if (cnt > 0 && (need == n || (!startsSolid && need <= n))) {
            tri.resize((size_t)cnt * 9);
            const uint8_t* p = d + 84;
            for (uint32_t i = 0; i < cnt; ++i, p += 50) memcpy(&tri[(size_t)i * 9], p + 12, 36);
            return true;
        }
    }
    if (!startsSolid) return false;
    const char* p = (const char*)d;
    const char* e = p + n;
    tri.clear();
    tri.reserve(n / 24);
    while (p < e) {
        const char* q = (const char*)memchr(p, 'v', e - p);
        if (!q || e - q < 7) break;
        if (memcmp(q, "vertex", 6) == 0 && (unsigned char)q[6] <= ' ') {
            float x, y, z;
            const char* r = ParseFloat(q + 6, e, x);
            if (r) r = ParseFloat(r, e, y);
            if (r) r = ParseFloat(r, e, z);
            if (r) { tri.push_back(x); tri.push_back(y); tri.push_back(z); p = r; continue; }
        }
        p = q + 1;
    }
    tri.resize(tri.size() / 9 * 9);
    return !tri.empty();
}

static bool LooksLikeAsciiSTL(const uint8_t* d, size_t n) {
    const char* p = SkipWs((const char*)d, (const char*)d + n);
    size_t off = p - (const char*)d;
    if (n - off < 5 || _strnicmp(p, "solid", 5) != 0) return false;
    return Contains(d, std::min<size_t>(n, 8192), "facet");
}

// ---------------------------------------------------------------- OBJ
// Wavefront OBJ: "v x y z", "f a b c ..." (a = i, i/t, i//n, i/t/n; negative = relative).
// OBJ is Y-up by convention: converted to Z-up (x, -z, y) so it frames like STL.
static bool ParseOBJ(const char* p, const char* e, std::vector<float>& tri) {
    std::vector<float> v;
    std::vector<uint32_t> idx; // resolved triangle corner indices
    std::vector<int64_t> poly;
    const float nanv = std::nanf("");
    while (p < e) {
        const char* le = (const char*)memchr(p, '\n', e - p);
        if (!le) le = e;
        const char* q = p;
        while (q < le && (*q == ' ' || *q == '\t')) ++q;
        if (le - q >= 2 && (q[1] == ' ' || q[1] == '\t')) {
            if (q[0] == 'v') {
                float x, y, z;
                const char* r = ParseFloat(q + 2, le, x);
                if (r) r = ParseFloat(r, le, y);
                if (r) r = ParseFloat(r, le, z);
                if (!r) x = y = z = nanv; // keep numbering intact
                v.push_back(x); v.push_back(y); v.push_back(z);
            } else if (q[0] == 'f') {
                poly.clear();
                const int64_t nv = (int64_t)(v.size() / 3);
                const char* r = q + 2;
                bool bad = false;
                for (;;) {
                    r = SkipWs(r, le);
                    if (r >= le) break;
                    int64_t i = 0;
                    auto res = std::from_chars(r, le, i);
                    if (res.ec != std::errc() || i == 0) { bad = true; break; }
                    poly.push_back(i > 0 ? i - 1 : nv + i); // positive refs validated at the end
                    r = res.ptr;
                    while (r < le && (unsigned char)*r > ' ') ++r; // skip /vt/vn
                }
                if (!bad)
                    for (size_t k = 1; k + 1 < poly.size(); ++k) {
                        if (poly[0] < 0 || poly[k] < 0 || poly[k + 1] < 0) continue;
                        idx.push_back((uint32_t)poly[0]); idx.push_back((uint32_t)poly[k]); idx.push_back((uint32_t)poly[k + 1]);
                    }
            }
        }
        p = le + 1;
    }
    const size_t nv = v.size() / 3;
    tri.clear();
    tri.reserve(idx.size() * 3);
    for (size_t t = 0; t + 2 < idx.size(); t += 3) {
        if (idx[t] >= nv || idx[t + 1] >= nv || idx[t + 2] >= nv) continue;
        for (int c = 0; c < 3; ++c) {
            const float* s = &v[(size_t)idx[t + c] * 3];
            tri.push_back(s[0]); tri.push_back(-s[2]); tri.push_back(s[1]);
        }
    }
    return !tri.empty();
}

// ---------------------------------------------------------------- 3MF model XML
// Finds attribute `name="` inside a tag [b,e); returns pointer to the value.
static const char* FindAttr(const char* b, const char* e, const char* name) {
    size_t nl = strlen(name);
    for (const char* c = b + 1; c + nl + 2 <= e; ++c) {
        if ((unsigned char)c[-1] <= ' ' && memcmp(c, name, nl) == 0) {
            const char* q = SkipWs(c + nl, e);
            if (q < e && *q == '=') {
                q = SkipWs(q + 1, e);
                if (q < e && (*q == '"' || *q == '\'')) return q + 1;
            }
        }
    }
    return nullptr;
}

static bool AttrF(const char* b, const char* e, const char* name, float& v) {
    const char* p = FindAttr(b, e, name);
    return p && ParseFloat(p, e, v);
}

static bool AttrU(const char* b, const char* e, const char* name, uint32_t& v) {
    const char* p = FindAttr(b, e, name);
    if (!p) return false;
    auto r = std::from_chars(p, e, v);
    return r.ec == std::errc();
}

// Minimal scanner for 3MF model XML: <mesh>, <vertex x y z>, <triangle v1 v2 v3>.
// Build/component transforms are ignored (fallback path only).
static void ParseModelXml(const char* p, const char* e, std::vector<float>& tri) {
    std::vector<float> v;
    while (p < e) {
        const char* lt = (const char*)memchr(p, '<', e - p);
        if (!lt) break;
        const char* t = lt + 1;
        const char* ne = t;
        while (ne < e && (unsigned char)*ne > ' ' && *ne != '/' && *ne != '>') ++ne;
        const char* nm = t;
        for (const char* c = t; c < ne; ++c)
            if (*c == ':') nm = c + 1;
        size_t len = ne - nm;
        const char* gt = (const char*)memchr(ne, '>', e - ne);
        if (!gt) break;
        if (*t != '/') {
            if (len == 6 && memcmp(nm, "vertex", 6) == 0) {
                float x, y, z;
                if (AttrF(ne, gt, "x", x) && AttrF(ne, gt, "y", y) && AttrF(ne, gt, "z", z)) {
                    v.push_back(x); v.push_back(y); v.push_back(z);
                }
            } else if (len == 8 && memcmp(nm, "triangle", 8) == 0) {
                uint32_t a, b, c;
                size_t nv = v.size() / 3;
                if (AttrU(ne, gt, "v1", a) && AttrU(ne, gt, "v2", b) && AttrU(ne, gt, "v3", c) && a < nv && b < nv && c < nv) {
                    tri.insert(tri.end(), &v[a * 3], &v[a * 3] + 3);
                    tri.insert(tri.end(), &v[b * 3], &v[b * 3] + 3);
                    tri.insert(tri.end(), &v[c * 3], &v[c * 3] + 3);
                }
            } else if (len == 4 && memcmp(nm, "mesh", 4) == 0) {
                v.clear();
            }
        }
        p = gt + 1;
    }
}

// ---------------------------------------------------------------- inflate (RFC 1950/1951)
// Compact decoder after Mark Adler's puff.c. Used for 3DM preview images.
struct InflateError {};

class Inflater {
public:
    Inflater(const uint8_t* src, size_t n, uint8_t* dst, size_t m) : in_(src), inLen_(n), out_(dst), outLen_(m) {}
    bool Run() {
        try {
            int last;
            do {
                last = Bits(1);
                switch (Bits(2)) {
                case 0: Stored(); break;
                case 1: Fixed(); break;
                case 2: Dynamic(); break;
                default: throw InflateError();
                }
            } while (!last);
            return outPos_ == outLen_;
        } catch (const InflateError&) {
            return false;
        }
    }

private:
    struct Huff { short count[16]; short symbol[320]; };
    const uint8_t* in_; size_t inLen_; size_t inPos_ = 0;
    uint32_t bitBuf_ = 0; int bitCnt_ = 0;
    uint8_t* out_; size_t outLen_; size_t outPos_ = 0;

    int Bits(int need) {
        uint32_t val = bitBuf_;
        while (bitCnt_ < need) {
            if (inPos_ >= inLen_) throw InflateError();
            val |= (uint32_t)in_[inPos_++] << bitCnt_;
            bitCnt_ += 8;
        }
        bitBuf_ = val >> need;
        bitCnt_ -= need;
        return (int)(val & ((1u << need) - 1));
    }
    void Stored() {
        bitBuf_ = 0; bitCnt_ = 0;
        if (inPos_ + 4 > inLen_) throw InflateError();
        unsigned len = in_[inPos_] | (in_[inPos_ + 1] << 8);
        unsigned nlen = in_[inPos_ + 2] | (in_[inPos_ + 3] << 8);
        inPos_ += 4;
        if (len != (~nlen & 0xFFFFu) || inPos_ + len > inLen_ || outPos_ + len > outLen_) throw InflateError();
        memcpy(out_ + outPos_, in_ + inPos_, len);
        inPos_ += len; outPos_ += len;
    }
    int Decode(const Huff& h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= 15; ++len) {
            code |= Bits(1);
            int count = h.count[len];
            if (code - count < first) return h.symbol[index + (code - first)];
            index += count; first += count; first <<= 1; code <<= 1;
        }
        throw InflateError();
    }
    static int Construct(Huff& h, const short* length, int n) {
        for (int len = 0; len <= 15; ++len) h.count[len] = 0;
        for (int s = 0; s < n; ++s) h.count[length[s]]++;
        if (h.count[0] == n) return 0;
        int left = 1;
        for (int len = 1; len <= 15; ++len) { left <<= 1; left -= h.count[len]; if (left < 0) return left; }
        short offs[16];
        offs[1] = 0;
        for (int len = 1; len < 15; ++len) offs[len + 1] = offs[len] + h.count[len];
        for (int s = 0; s < n; ++s)
            if (length[s]) h.symbol[offs[length[s]]++] = (short)s;
        return left;
    }
    void Codes(const Huff& lc, const Huff& dc) {
        static const short kLens[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const short kLext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const short kDists[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static const short kDext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            int sym = Decode(lc);
            if (sym < 256) {
                if (outPos_ >= outLen_) throw InflateError();
                out_[outPos_++] = (uint8_t)sym;
            } else if (sym == 256) {
                return;
            } else {
                sym -= 257;
                if (sym >= 29) throw InflateError();
                size_t len = (size_t)kLens[sym] + Bits(kLext[sym]);
                int ds = Decode(dc);
                if (ds >= 30) throw InflateError();
                size_t dist = (size_t)kDists[ds] + Bits(kDext[ds]);
                if (dist > outPos_ || outPos_ + len > outLen_) throw InflateError();
                for (size_t i = 0; i < len; ++i, ++outPos_) out_[outPos_] = out_[outPos_ - dist];
            }
        }
    }
    void Fixed() {
        Huff lc, dc;
        short l[288];
        int s = 0;
        for (; s < 144; ++s) l[s] = 8;
        for (; s < 256; ++s) l[s] = 9;
        for (; s < 280; ++s) l[s] = 7;
        for (; s < 288; ++s) l[s] = 8;
        Construct(lc, l, 288);
        for (s = 0; s < 30; ++s) l[s] = 5;
        Construct(dc, l, 30);
        Codes(lc, dc);
    }
    void Dynamic() {
        static const short kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        short lengths[320];
        Huff lc, dc;
        int nlen = Bits(5) + 257, ndist = Bits(5) + 1, ncode = Bits(4) + 4;
        if (nlen > 286 || ndist > 30) throw InflateError();
        int index;
        for (index = 0; index < ncode; ++index) lengths[kOrder[index]] = (short)Bits(3);
        for (; index < 19; ++index) lengths[kOrder[index]] = 0;
        if (Construct(lc, lengths, 19) != 0) throw InflateError();
        index = 0;
        while (index < nlen + ndist) {
            int sym = Decode(lc);
            if (sym < 16) {
                lengths[index++] = (short)sym;
            } else {
                short len = 0;
                if (sym == 16) {
                    if (index == 0) throw InflateError();
                    len = lengths[index - 1];
                    sym = 3 + Bits(2);
                } else if (sym == 17) {
                    sym = 3 + Bits(3);
                } else {
                    sym = 11 + Bits(7);
                }
                if (index + sym > nlen + ndist) throw InflateError();
                while (sym--) lengths[index++] = len;
            }
        }
        if (lengths[256] == 0) throw InflateError();
        int err = Construct(lc, lengths, nlen);
        if (err && (err < 0 || nlen != lc.count[0] + lc.count[1])) throw InflateError();
        err = Construct(dc, lengths + nlen, ndist);
        if (err && (err < 0 || ndist != dc.count[0] + dc.count[1])) throw InflateError();
        Codes(lc, dc);
    }
};

static bool ZlibInflate(const uint8_t* src, size_t n, uint8_t* dst, size_t m) {
    if (n < 2) return false;
    const uint8_t cmf = src[0], flg = src[1];
    if ((cmf & 0x0F) != 8 || ((cmf << 8) | flg) % 31 != 0 || (flg & 0x20)) return false;
    return Inflater(src + 2, n - 2, dst, m).Run();
}

static uint32_t Crc32(const uint8_t* p, size_t n) {
    static const std::array<uint32_t, 256> kTable = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) c = kTable[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// ---------------------------------------------------------------- 3DM (Rhino) preview image
// Layout (openNURBS): 32-byte "3D Geometry File Format <ver>" header, then chunks of
// [u32 typecode][length: u32 if ver < 50 else u64]. The properties table holds a
// TCODE_PROPERTIES_COMPRESSED_PREVIEWIMAGE record: BITMAPINFOHEADER fields, then the
// palette+bits as one or two "compressed buffers" ([u32 crc][u8 method][data]).
namespace tcode {
const uint32_t kShort = 0x80000000u;
const uint32_t kEndOfFile = 0x00007FFFu;
const uint32_t kPropertiesTable = 0x10000014u;
const uint32_t kPreviewImage = 0x20008023u;
const uint32_t kCompressedPreviewImage = 0x20008025u;
const uint32_t kAnonymousChunk = 0x40008000u;
const uint32_t kEndOfTable = 0xFFFFFFFFu;
}

enum class Parse3dm { Ok, Fail, NeedMore };

struct ByteReader {
    const uint8_t* p; size_t n; size_t pos; bool truncated = false;
    bool Need(size_t k) { if (k > n - pos) { truncated = true; return false; } return true; }
    uint8_t U8() { if (!Need(1)) return 0; return p[pos++]; }
    uint16_t U16() { uint16_t v = 0; if (Need(2)) { memcpy(&v, p + pos, 2); pos += 2; } return v; }
    uint32_t U32() { uint32_t v = 0; if (Need(4)) { memcpy(&v, p + pos, 4); pos += 4; } return v; }
    uint64_t U64() { uint64_t v = 0; if (Need(8)) { memcpy(&v, p + pos, 8); pos += 8; } return v; }
};

static bool ReadCompressedBuffer(ByteReader& r, int lenSize, size_t size, uint8_t* out) {
    if (size == 0) return true;
    const uint32_t crc = r.U32();
    const uint8_t method = r.U8();
    if (r.truncated) return false;
    if (method == 0) {
        if (!r.Need(size)) return false;
        memcpy(out, r.p + r.pos, size);
        r.pos += size;
    } else if (method == 1) {
        const uint32_t tc = r.U32();
        const uint64_t len = lenSize == 8 ? r.U64() : r.U32();
        if (r.truncated || tc != tcode::kAnonymousChunk || len <= 4) return false;
        if (!r.Need((size_t)len)) return false;
        if (!ZlibInflate(r.p + r.pos, (size_t)len - 4, out, size)) return false; // last 4 bytes: chunk crc
        r.pos += (size_t)len;
    } else {
        return false;
    }
    return Crc32(out, size) == crc;
}

// dib receives a packed DIB: BITMAPINFOHEADER + palette + bits.
static Parse3dm ParsePreviewRecord(ByteReader r, bool compressed, int lenSize, std::vector<uint8_t>& dib) {
    BITMAPINFOHEADER h{};
    h.biSize = r.U32();
    h.biWidth = (LONG)r.U32();
    h.biHeight = (LONG)r.U32();
    h.biPlanes = r.U16();
    h.biBitCount = r.U16();
    h.biCompression = r.U32();
    h.biSizeImage = r.U32();
    h.biXPelsPerMeter = (LONG)r.U32();
    h.biYPelsPerMeter = (LONG)r.U32();
    h.biClrUsed = r.U32();
    h.biClrImportant = r.U32();
    if (r.truncated) return Parse3dm::NeedMore;
    h.biSize = sizeof(BITMAPINFOHEADER);
    const int w = h.biWidth, ht = std::abs(h.biHeight);
    const int bpp = h.biBitCount;
    if (w <= 0 || w > 16384 || ht <= 0 || ht > 16384 || h.biCompression != BI_RGB) return Parse3dm::Fail;
    if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) return Parse3dm::Fail;
    const size_t colors = h.biClrUsed ? h.biClrUsed : (bpp <= 8 ? (size_t)1 << bpp : 0);
    if (colors > 256) return Parse3dm::Fail;
    const size_t stride = (((size_t)w * bpp + 31) / 32) * 4;
    const size_t minImage = stride * ht;
    size_t sizeImage = h.biSizeImage ? h.biSizeImage : minImage;
    if (sizeImage < minImage || sizeImage > (256u << 20)) return Parse3dm::Fail;
    h.biSizeImage = (DWORD)sizeImage;
    const size_t sizeColors = colors * 4;
    dib.assign(sizeof(h) + sizeColors + sizeImage, 0);
    memcpy(dib.data(), &h, sizeof(h));
    uint8_t* pal = dib.data() + sizeof(h);
    if (!compressed) {
        if (!r.Need(sizeColors + sizeImage)) return Parse3dm::NeedMore;
        memcpy(pal, r.p + r.pos, sizeColors + sizeImage);
        return Parse3dm::Ok;
    }
    size_t sz = r.U32();
    if (r.truncated) return Parse3dm::NeedMore;
    if (sz == sizeColors + sizeImage) {
        if (!ReadCompressedBuffer(r, lenSize, sz, pal)) return r.truncated ? Parse3dm::NeedMore : Parse3dm::Fail;
    } else if (sz == sizeColors && sizeImage > 0) {
        if (!ReadCompressedBuffer(r, lenSize, sz, pal)) return r.truncated ? Parse3dm::NeedMore : Parse3dm::Fail;
        size_t sz2 = r.U32();
        if (r.truncated) return Parse3dm::NeedMore;
        if (sz2 != sizeImage) return Parse3dm::Fail;
        if (!ReadCompressedBuffer(r, lenSize, sz2, pal + sizeColors)) return r.truncated ? Parse3dm::NeedMore : Parse3dm::Fail;
    } else {
        return Parse3dm::Fail;
    }
    return Parse3dm::Ok;
}

static Parse3dm Find3dmPreview(const uint8_t* d, size_t n, std::vector<uint8_t>& dib) {
    if (n < 32) return Parse3dm::NeedMore;
    if (memcmp(d, "3D Geometry File Format ", 24) != 0) return Parse3dm::Fail;
    int ver = 0;
    for (int i = 24; i < 32; ++i) {
        if (d[i] >= '0' && d[i] <= '9') ver = ver * 10 + (d[i] - '0');
        else if (d[i] != ' ') return Parse3dm::Fail;
    }
    if (ver <= 1) return Parse3dm::Fail; // V1 files have no properties table
    const int lenSize = ver < 50 ? 4 : 8;
    ByteReader r{d, n, 32};
    auto header = [&](uint32_t& tc, uint64_t& len) {
        tc = r.U32();
        len = lenSize == 8 ? r.U64() : r.U32();
        return !r.truncated;
    };
    for (int guard = 0; guard < 256; ++guard) {
        uint32_t tc;
        uint64_t len;
        if (!header(tc, len)) return Parse3dm::NeedMore;
        if (tc == tcode::kEndOfFile) return Parse3dm::Fail;
        if (tc & tcode::kShort) continue; // value chunk, no payload
        if (tc == tcode::kPropertiesTable) {
            const bool clipped = len > (uint64_t)(n - r.pos); // table extends past what we've read
            const size_t end = r.pos + (size_t)std::min<uint64_t>(len, (uint64_t)(n - r.pos));
            while (r.pos < end) {
                uint32_t st;
                uint64_t sl;
                if (!header(st, sl)) return Parse3dm::NeedMore;
                if (st == tcode::kEndOfTable) return Parse3dm::Fail;
                if (st & tcode::kShort) continue;
                if (st == tcode::kCompressedPreviewImage || st == tcode::kPreviewImage) {
                    if (sl > n - r.pos) return Parse3dm::NeedMore;
                    ByteReader sub{d + r.pos, (size_t)sl, 0};
                    return ParsePreviewRecord(sub, st == tcode::kCompressedPreviewImage, lenSize, dib);
                }
                if (sl > n - r.pos) return Parse3dm::NeedMore;
                r.pos += (size_t)sl;
            }
            return clipped ? Parse3dm::NeedMore : Parse3dm::Fail;
        }
        if (len > n - r.pos) return Parse3dm::NeedMore;
        r.pos += (size_t)len;
    }
    return Parse3dm::Fail;
}

static HBITMAP DibToBitmap(const std::vector<uint8_t>& dib, UINT cx);

static HRESULT Thumb3DM(IStream* stream, UINT cx, HBITMAP* phbmp) {
    const ULONGLONG total = StreamSize(stream);
    std::vector<uint8_t> buf, dib;
    size_t want = 1u << 20;
    for (;;) {
        size_t got = ReadPrefix(stream, buf, want);
        Parse3dm res = Find3dmPreview(buf.data(), got, dib);
        if (res == Parse3dm::Ok) break;
        if (res == Parse3dm::Fail || got < want || (total && got >= total) || want >= (512u << 20)) return E_FAIL;
        want *= 4;
    }
    HBITMAP hb = DibToBitmap(dib, cx);
    if (!hb) return E_FAIL;
    *phbmp = hb;
    return S_OK;
}

// ---------------------------------------------------------------- rendering
static HBITMAP CreateDib(UINT w, UINT h, void** bits) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = (LONG)w;
    bi.bmiHeader.biHeight = -(LONG)h; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    return CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, bits, nullptr, 0);
}

// Scales a packed DIB (any GDI-supported format) to fit cx, as opaque 32-bit ARGB.
static HBITMAP DibToBitmap(const std::vector<uint8_t>& dib, UINT cx) {
    const BITMAPINFO* bi = (const BITMAPINFO*)dib.data();
    const BITMAPINFOHEADER& h = bi->bmiHeader;
    const int w = h.biWidth, ht = std::abs(h.biHeight);
    const size_t colors = h.biClrUsed ? h.biClrUsed : (h.biBitCount <= 8 ? (size_t)1 << h.biBitCount : 0);
    const uint8_t* bits = dib.data() + sizeof(BITMAPINFOHEADER) + colors * 4;
    UINT tw = (UINT)w, th = (UINT)ht;
    if (tw > cx || th > cx) {
        double s = (double)cx / std::max(tw, th);
        tw = std::max<UINT>(1, (UINT)std::lround(w * s));
        th = std::max<UINT>(1, (UINT)std::lround(ht * s));
    }
    void* out = nullptr;
    HBITMAP hb = CreateDib(tw, th, &out);
    if (!hb) return nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HGDIOBJ old = SelectObject(dc, hb);
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    int lines = StretchDIBits(dc, 0, 0, (int)tw, (int)th, 0, 0, w, ht, bits, bi, DIB_RGB_COLORS, SRCCOPY);
    GdiFlush();
    SelectObject(dc, old);
    DeleteDC(dc);
    if (lines == 0 || lines == GDI_ERROR) { DeleteObject(hb); return nullptr; }
    uint32_t* px = (uint32_t*)out;
    for (size_t i = 0, e = (size_t)tw * th; i < e; ++i) px[i] |= 0xFF000000u;
    return hb;
}

static HBITMAP RenderMesh(std::vector<float>& tri, UINT cx, const Settings& cfg) {
    const size_t nt = tri.size() / 9;
    if (!nt) return nullptr;
    const UINT out = std::clamp<UINT>(cx, 16, 2048);
    const int ss = out <= 384 ? 3 : (out <= 768 ? 2 : 1);
    const int W = (int)out * ss;

    // Camera: same framing as F3D's STL thumbnails (Z up, looking from front-right-top).
    float f[3] = {-1.f, 1.f, -0.5f};
    float fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    for (float& c : f) c /= fl;
    float r[3] = {f[1], -f[0], 0.f};
    float rl = std::sqrt(r[0] * r[0] + r[1] * r[1]);
    r[0] /= rl; r[1] /= rl;
    float u[3] = {r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]};

    // Project in place into camera space (X right, Y up, Z depth away from viewer).
    float minX = INFINITY, maxX = -INFINITY, minY = INFINITY, maxY = -INFINITY;
    for (size_t i = 0; i < nt * 3; ++i) {
        float* p = &tri[i * 3];
        float x = p[0], y = p[1], z = p[2];
        float X = x * r[0] + y * r[1] + z * r[2];
        float Y = x * u[0] + y * u[1] + z * u[2];
        float Z = x * f[0] + y * f[1] + z * f[2];
        p[0] = X; p[1] = Y; p[2] = Z;
        if (std::isfinite(X) && std::isfinite(Y) && std::isfinite(Z)) {
            minX = std::min(minX, X); maxX = std::max(maxX, X);
            minY = std::min(minY, Y); maxY = std::max(maxY, Y);
        }
    }
    float range = std::max(maxX - minX, maxY - minY);
    if (!(range > 0) || !std::isfinite(range)) return nullptr;
    const float scale = W * 0.92f / range;
    const float offX = W * 0.5f - (minX + maxX) * 0.5f * scale;
    const float offY = W * 0.5f + (minY + maxY) * 0.5f * scale;

    std::vector<float> zb((size_t)W * W, INFINITY);
    std::vector<uint8_t> shade((size_t)W * W, 0); // 0 = background, 1..255 = intensity

    // Key light (upper-left, toward viewer) + headlight + ambient.
    float L[3] = {-0.45f, 0.65f, -0.62f};
    float ll = std::sqrt(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
    for (float& c : L) c /= ll;

    for (size_t t = 0; t < nt; ++t) {
        const float* p = &tri[t * 9];
        const float X0 = p[0], Y0 = p[1], Z0 = p[2];
        const float X1 = p[3], Y1 = p[4], Z1 = p[5];
        const float X2 = p[6], Y2 = p[7], Z2 = p[8];

        float ax = X1 - X0, ay = Y1 - Y0, az = Z1 - Z0;
        float bx = X2 - X0, by = Y2 - Y0, bz = Z2 - Z0;
        float nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
        float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (!(nl > 0) || !std::isfinite(nl)) continue;
        nx /= nl; ny /= nl; nz /= nl;
        if (nz > 0) { nx = -nx; ny = -ny; nz = -nz; } // face the viewer (two-sided)
        float key = std::max(0.f, nx * L[0] + ny * L[1] + nz * L[2]);
        float I = 0.18f + 0.52f * key + 0.40f * (-nz);
        I = std::min(I, 1.f);
        const uint8_t sh = (uint8_t)(1 + I * 254.f);

        const float x0 = X0 * scale + offX, y0 = -Y0 * scale + offY;
        const float x1 = X1 * scale + offX, y1 = -Y1 * scale + offY;
        const float x2 = X2 * scale + offX, y2 = -Y2 * scale + offY;

        int ix0 = std::max(0, (int)std::ceil(std::min({x0, x1, x2}) - 0.5f));
        int ix1 = std::min(W - 1, (int)std::floor(std::max({x0, x1, x2}) - 0.5f));
        int iy0 = std::max(0, (int)std::ceil(std::min({y0, y1, y2}) - 0.5f));
        int iy1 = std::min(W - 1, (int)std::floor(std::max({y0, y1, y2}) - 0.5f));
        if (ix0 > ix1 || iy0 > iy1) continue;

        float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
        if (std::fabs(area) < 1e-12f) continue;
        const float s = area > 0 ? 1.f : -1.f;
        const float ia = 1.f / (area * s);

        const float A0 = -(y2 - y1) * s, B0 = (x2 - x1) * s;
        const float A1 = -(y0 - y2) * s, B1 = (x0 - x2) * s;
        const float A2 = -(y1 - y0) * s, B2 = (x1 - x0) * s;
        const float px = ix0 + 0.5f, py = iy0 + 0.5f;
        float w0r = s * ((x2 - x1) * (py - y1) - (y2 - y1) * (px - x1));
        float w1r = s * ((x0 - x2) * (py - y2) - (y0 - y2) * (px - x2));
        float w2r = s * ((x1 - x0) * (py - y0) - (y1 - y0) * (px - x0));

        for (int y = iy0; y <= iy1; ++y) {
            float w0 = w0r, w1 = w1r, w2 = w2r;
            float* zrow = &zb[(size_t)y * W];
            uint8_t* srow = &shade[(size_t)y * W];
            for (int x = ix0; x <= ix1; ++x) {
                if (w0 >= 0 && w1 >= 0 && w2 >= 0) {
                    float z = (w0 * Z0 + w1 * Z1 + w2 * Z2) * ia;
                    if (z < zrow[x]) { zrow[x] = z; srow[x] = sh; }
                }
                w0 += A0; w1 += A1; w2 += A2;
            }
            w0r += B0; w1r += B1; w2r += B2;
        }
    }

    void* bits = nullptr;
    HBITMAP hb = CreateDib(out, out, &bits);
    if (!hb) return nullptr;
    uint32_t* dst = (uint32_t*)bits;
    const float n = (float)(ss * ss);
    for (UINT oy = 0; oy < out; ++oy) {
        for (UINT ox = 0; ox < out; ++ox) {
            int cnt = 0;
            float sum = 0;
            for (int sy = 0; sy < ss; ++sy) {
                const uint8_t* row = &shade[((size_t)oy * ss + sy) * W + (size_t)ox * ss];
                for (int sx = 0; sx < ss; ++sx)
                    if (row[sx]) { ++cnt; sum += (row[sx] - 1) / 254.f; }
            }
            uint32_t a = (uint32_t)(cnt / n * 255.f + 0.5f);
            uint32_t R = (uint32_t)(cfg.r * sum / n * 255.f + 0.5f);
            uint32_t G = (uint32_t)(cfg.g * sum / n * 255.f + 0.5f);
            uint32_t B = (uint32_t)(cfg.b * sum / n * 255.f + 0.5f);
            dst[(size_t)oy * out + ox] = (a << 24) | (std::min(R, a) << 16) | (std::min(G, a) << 8) | std::min(B, a);
        }
    }
    return hb;
}

// ---------------------------------------------------------------- images (3MF previews)
static HRESULT DecodeImage(const uint8_t* data, size_t n, UINT cx, HBITMAP* phbmp) {
    ComPtr<IWICImagingFactory> wic;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (FAILED(hr)) return hr;
    ComPtr<IWICStream> ws;
    if (FAILED(hr = wic->CreateStream(&ws))) return hr;
    if (FAILED(hr = ws->InitializeFromMemory((BYTE*)data, (DWORD)n))) return hr;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(hr = wic->CreateDecoderFromStream(ws.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec))) return hr;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(hr = dec->GetFrame(0, &frame))) return hr;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(hr = wic->CreateFormatConverter(&conv))) return hr;
    if (FAILED(hr = conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return hr;
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    if (!w || !h) return E_FAIL;
    ComPtr<IWICBitmapSource> src = conv;
    UINT tw = w, th = h;
    if (w > cx || h > cx) {
        double s = (double)cx / std::max(w, h);
        tw = std::max<UINT>(1, (UINT)std::lround(w * s));
        th = std::max<UINT>(1, (UINT)std::lround(h * s));
        ComPtr<IWICBitmapScaler> sc;
        if (FAILED(hr = wic->CreateBitmapScaler(&sc))) return hr;
        if (FAILED(hr = sc->Initialize(conv.Get(), tw, th, WICBitmapInterpolationModeHighQualityCubic))) return hr;
        src = sc;
    }
    void* bits = nullptr;
    HBITMAP hb = CreateDib(tw, th, &bits);
    if (!hb) return E_OUTOFMEMORY;
    hr = src->CopyPixels(nullptr, tw * 4, tw * 4 * th, (BYTE*)bits);
    if (FAILED(hr)) { DeleteObject(hb); return hr; }
    *phbmp = hb;
    return S_OK;
}

static HRESULT GetPartBytes(IOpcPart* part, std::vector<uint8_t>& out, size_t& n) {
    ComPtr<IStream> s;
    HRESULT hr = part->GetContentStream(&s);
    if (FAILED(hr)) return hr;
    return ReadAll(s.Get(), out, n, 1ull << 31);
}

static HRESULT TryImagePart(IOpcPart* part, UINT cx, HBITMAP* phbmp) {
    std::vector<uint8_t> buf;
    size_t n = 0;
    HRESULT hr = GetPartBytes(part, buf, n);
    if (FAILED(hr)) return hr;
    return DecodeImage(buf.data(), n, cx, phbmp);
}

static HRESULT TryNamedImage(IOpcFactory* fac, IOpcPartSet* parts, const wchar_t* name, UINT cx, HBITMAP* phbmp) {
    ComPtr<IOpcPartUri> uri;
    if (FAILED(fac->CreatePartUri(name, &uri))) return E_FAIL;
    BOOL exists = FALSE;
    if (FAILED(parts->PartExists(uri.Get(), &exists)) || !exists) return E_FAIL;
    ComPtr<IOpcPart> part;
    if (FAILED(parts->GetPart(uri.Get(), &part))) return E_FAIL;
    return TryImagePart(part.Get(), cx, phbmp);
}

static HRESULT TryPackageThumbnail(IOpcPackage* pkg, IOpcPartSet* parts, UINT cx, HBITMAP* phbmp) {
    ComPtr<IOpcRelationshipSet> rels;
    if (FAILED(pkg->GetRelationshipSet(&rels))) return E_FAIL;
    ComPtr<IOpcRelationshipEnumerator> en;
    if (FAILED(rels->GetEnumeratorForType(L"http://schemas.openxmlformats.org/package/2006/relationships/metadata/thumbnail", &en))) return E_FAIL;
    BOOL has = FALSE;
    while (SUCCEEDED(en->MoveNext(&has)) && has) {
        ComPtr<IOpcRelationship> rel;
        if (FAILED(en->GetCurrent(&rel))) continue;
        OPC_URI_TARGET_MODE mode;
        if (FAILED(rel->GetTargetMode(&mode)) || mode != OPC_URI_TARGET_MODE_INTERNAL) continue;
        ComPtr<IUri> target;
        ComPtr<IOpcUri> source;
        ComPtr<IOpcPartUri> partUri;
        if (FAILED(rel->GetTargetUri(&target)) || FAILED(rel->GetSourceUri(&source)) || FAILED(source->CombinePartUri(target.Get(), &partUri))) continue;
        BOOL exists = FALSE;
        if (FAILED(parts->PartExists(partUri.Get(), &exists)) || !exists) continue;
        ComPtr<IOpcPart> part;
        if (FAILED(parts->GetPart(partUri.Get(), &part))) continue;
        if (SUCCEEDED(TryImagePart(part.Get(), cx, phbmp))) return S_OK;
    }
    return E_FAIL;
}

static HRESULT Thumb3MF(IStream* stream, UINT cx, const Settings& cfg, HBITMAP* phbmp) {
    ComPtr<IOpcFactory> fac;
    HRESULT hr = CoCreateInstance(__uuidof(OpcFactory), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac));
    if (FAILED(hr)) return hr;
    LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    ComPtr<IOpcPackage> pkg;
    if (FAILED(hr = fac->ReadPackageFromStream(stream, OPC_CACHE_ON_ACCESS, &pkg))) return hr;
    ComPtr<IOpcPartSet> parts;
    if (FAILED(hr = pkg->GetPartSet(&parts))) return hr;

    static const wchar_t* kPlate[] = {L"/Metadata/plate_1.png", L"/Metadata/thumbnail.png", L"/Metadata/plate_1_small.png",
                                      L"/Auxiliaries/.thumbnails/thumbnail_3mf.png", L"/Metadata/top_1.png"};
    if (cfg.mode == 0) {
        if (SUCCEEDED(TryPackageThumbnail(pkg.Get(), parts.Get(), cx, phbmp))) return S_OK;
    }
    if (cfg.mode != 2) {
        for (const wchar_t* nm : kPlate)
            if (SUCCEEDED(TryNamedImage(fac.Get(), parts.Get(), nm, cx, phbmp))) return S_OK;
        if (cfg.mode == 1 && SUCCEEDED(TryPackageThumbnail(pkg.Get(), parts.Get(), cx, phbmp))) return S_OK;
    }

    // No usable embedded image: render the mesh(es).
    std::vector<float> tri;
    ComPtr<IOpcPartEnumerator> pe;
    if (FAILED(hr = parts->GetEnumerator(&pe))) return hr;
    BOOL more = FALSE;
    while (SUCCEEDED(pe->MoveNext(&more)) && more) {
        ComPtr<IOpcPart> part;
        if (FAILED(pe->GetCurrent(&part))) continue;
        LPWSTR ct = nullptr;
        bool isModel = SUCCEEDED(part->GetContentType(&ct)) && ct && wcsstr(ct, L"3dmanufacturing-3dmodel");
        CoTaskMemFree(ct);
        if (!isModel) {
            ComPtr<IOpcPartUri> pu;
            BSTR path = nullptr;
            if (SUCCEEDED(part->GetName(&pu)) && SUCCEEDED(pu->GetPath(&path)) && path) {
                size_t l = SysStringLen(path);
                isModel = l > 6 && _wcsicmp(path + l - 6, L".model") == 0;
            }
            SysFreeString(path);
        }
        if (!isModel) continue;
        std::vector<uint8_t> buf;
        size_t n = 0;
        if (FAILED(GetPartBytes(part.Get(), buf, n))) continue;
        ParseModelXml((const char*)buf.data(), (const char*)buf.data() + n, tri);
    }
    HBITMAP hb = RenderMesh(tri, cx, cfg);
    if (!hb) return E_FAIL;
    *phbmp = hb;
    return S_OK;
}

// STL (binary/ASCII) or OBJ, detected from content.
static HRESULT ThumbMesh(IStream* stream, UINT cx, const Settings& cfg, HBITMAP* phbmp) {
    std::vector<uint8_t> buf;
    size_t n = 0;
    HRESULT hr = ReadAll(stream, buf, n, 1ull << 31);
    if (FAILED(hr)) return hr;
    const uint8_t* d = buf.data();
    std::vector<float> tri;
    bool ok = false;
    if (n >= 84) {
        uint32_t cnt;
        memcpy(&cnt, d + 80, 4);
        if (cnt && 84ull + 50ull * cnt == n) ok = ParseSTL(d, n, tri); // exact binary STL
    }
    if (!ok && IsText(d, n)) {
        if (LooksLikeAsciiSTL(d, n)) ok = ParseSTL(d, n, tri);
        if (!ok) ok = ParseOBJ((const char*)d, (const char*)d + n, tri);
    }
    if (!ok) ok = ParseSTL(d, n, tri); // binary STL with trailing bytes
    if (!ok) return E_FAIL;
    buf.clear();
    buf.shrink_to_fit();
    HBITMAP hb = RenderMesh(tri, cx, cfg);
    if (!hb) return E_FAIL;
    *phbmp = hb;
    return S_OK;
}

// ---------------------------------------------------------------- COM objects
class ThumbProvider final : public IThumbnailProvider, public IInitializeWithStream {
    long m_ref = 1;
    IStream* m_stream = nullptr;

public:
    ThumbProvider() { InterlockedIncrement(&g_dllRefs); }
    ~ThumbProvider() {
        if (m_stream) m_stream->Release();
        InterlockedDecrement(&g_dllRefs);
    }

    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        static const QITAB qit[] = {
            QITABENT(ThumbProvider, IInitializeWithStream),
            QITABENT(ThumbProvider, IThumbnailProvider),
            {nullptr, 0},
        };
        return QISearch(this, qit, riid, ppv);
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    IFACEMETHODIMP_(ULONG) Release() override {
        long r = InterlockedDecrement(&m_ref);
        if (!r) delete this;
        return r;
    }

    IFACEMETHODIMP Initialize(IStream* s, DWORD) override {
        if (!s) return E_INVALIDARG;
        if (m_stream) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        m_stream = s;
        m_stream->AddRef();
        return S_OK;
    }

    IFACEMETHODIMP GetThumbnail(UINT cx, HBITMAP* phbmp, WTS_ALPHATYPE* pa) override {
        if (!phbmp || !pa) return E_POINTER;
        *phbmp = nullptr;
        *pa = WTSAT_ARGB;
        if (!m_stream) return E_UNEXPECTED;
        try {
            Settings cfg = LoadSettings();
            BYTE sig[32] = {};
            ULONG rd = 0;
            LARGE_INTEGER zero{};
            m_stream->Seek(zero, STREAM_SEEK_SET, nullptr);
            m_stream->Read(sig, sizeof(sig), &rd);
            m_stream->Seek(zero, STREAM_SEEK_SET, nullptr);
            if (rd >= 4 && sig[0] == 'P' && sig[1] == 'K' && sig[2] == 3 && sig[3] == 4)
                return Thumb3MF(m_stream, cx, cfg, phbmp);
            if (rd >= 24 && memcmp(sig, "3D Geometry File Format ", 24) == 0)
                return Thumb3DM(m_stream, cx, phbmp);
            return ThumbMesh(m_stream, cx, cfg, phbmp);
        } catch (...) {
            if (*phbmp) { DeleteObject(*phbmp); *phbmp = nullptr; }
            return E_FAIL;
        }
    }
};

class ClassFactory final : public IClassFactory {
    long m_ref = 1;

public:
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        static const QITAB qit[] = {QITABENT(ClassFactory, IClassFactory), {nullptr, 0}};
        return QISearch(this, qit, riid, ppv);
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    IFACEMETHODIMP_(ULONG) Release() override {
        long r = InterlockedDecrement(&m_ref);
        if (!r) delete this;
        return r;
    }
    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        ThumbProvider* p = new (std::nothrow) ThumbProvider();
        if (!p) return E_OUTOFMEMORY;
        HRESULT hr = p->QueryInterface(riid, ppv);
        p->Release();
        return hr;
    }
    IFACEMETHODIMP LockServer(BOOL lock) override {
        if (lock) InterlockedIncrement(&g_dllRefs);
        else InterlockedDecrement(&g_dllRefs);
        return S_OK;
    }
};

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
    *ppv = nullptr;
    if (clsid != CLSID_Fast3DThumbs) return CLASS_E_CLASSNOTAVAILABLE;
    ClassFactory* f = new (std::nothrow) ClassFactory();
    if (!f) return E_OUTOFMEMORY;
    HRESULT hr = f->QueryInterface(riid, ppv);
    f->Release();
    return hr;
}

STDAPI DllCanUnloadNow() { return g_dllRefs == 0 ? S_OK : S_FALSE; }

BOOL APIENTRY DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(h);
    return TRUE;
}
