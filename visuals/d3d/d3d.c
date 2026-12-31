// Direct3D 11 for `d3d.blood`. One `Room` belongs to one thread: the device, the picture that is shown, and what a visual reads.
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define PACKED 8832 // floats, as `visuals.PACKED`

typedef struct { ID3D11Texture2D *t; ID3D11RenderTargetView *to; ID3D11ShaderResourceView *from; UINT w, h; } Picture;
typedef struct {
    ID3D11Device *d;
    ID3D11DeviceContext *c;
    ID3D11VertexShader *all;
    ID3D11PixelShader *shows, *copies;
    ID3D11SamplerState *smooth;
    ID3D11RasterizerState *cut;
    ID3D11Buffer *frame, *params, *heard, *tiny;
    ID3D11Query *disjoint, *from, *to;
    Picture out;
    ID3D11Texture2D *staging; // where the processor reads `out`
} Room;

#define GONE(x) do { if (x) IUnknown_Release((IUnknown *)(x)); (x) = NULL; } while (0)

static const char ALL_VS[] = "float4 main(uint i : SV_VertexID) : SV_Position { return float4(float2(float((i << 1u) & 2u), float(i & 2u)) * 2.0 - 1.0, 0.0, 1.0); }";
// 8 bits a colour, with noise under one step so that no bands show; `visuals.SHOW_MSL` in Direct3D's words.
static const char SHOW_PS[] =
    "Texture2D<float4> picture : register(t0); cbuffer C : register(b0) { uint count; }\n"
    "float noise(uint2 p, uint n) { uint h = (p.x * 1597334677u) ^ (p.y * 3812015801u) ^ (n * 2798796415u);\n"
    " h = (h ^ (h >> 16u)) * 1664525u + 1013904223u; h ^= h >> 15u; h *= 2246822519u; h ^= h >> 13u; return float(h >> 8u) / 16777216.0; }\n"
    "float4 main(float4 pos : SV_Position) : SV_Target { float3 c = saturate(picture.Load(int3(pos.xy, 0)).rgb); uint2 p = uint2(pos.xy);\n"
    " float3 n = float3(noise(p, count * 3u), noise(p, count * 3u + 1u), noise(p, count * 3u + 2u)); return float4(c + (n - 0.5) / 255.0, 1.0); }";
static const char COPY_PS[] =
    "Texture2D<float4> picture : register(t0); SamplerState s : register(s0); cbuffer C : register(b0) { float2 size; }\n"
    "float4 main(float4 pos : SV_Position) : SV_Target { return picture.SampleLevel(s, pos.xy / size, 0.0); }";

static ID3DBlob *compiled(const char *text, size_t n, const char *kind, UINT flags, uint8_t *why, size_t cap) {
    ID3DBlob *code = NULL, *said = NULL;
    HRESULT e = D3DCompile(text, n, "visual", NULL, NULL, "main", kind, flags, 0, &code, &said);
    if (cap) why[0] = 0;
    if (FAILED(e) && cap) {
        const char *s = said ? (const char *)ID3D10Blob_GetBufferPointer(said) : "no reason given";
        // The errors only: warnings about what a visual may well do come first.
        const char *first = strstr(s, "error ");
        if (!first) first = s;
        while (first > s && first[-1] != '\n') first--;
        snprintf((char *)why, cap, "%s", first);
    }
    if (said) ID3D10Blob_Release(said);
    if (FAILED(e)) { if (code) ID3D10Blob_Release(code); return NULL; }
    return code;
}

static ID3D11PixelShader *pixel_shader(Room *r, const char *text, size_t n, UINT flags, uint8_t *why, size_t cap) {
    ID3DBlob *b = compiled(text, n, "ps_5_0", flags, why, cap);
    ID3D11PixelShader *p = NULL;
    if (b) { ID3D11Device_CreatePixelShader(r->d, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &p); ID3D10Blob_Release(b); }
    return p;
}

// A visual takes the compiler up to some seconds, so what comes out is kept: in the folder `shaders` beside the program, for
// those that come with it, and in %LOCALAPPDATA%\\MusiQ\\cache\\shaders. The name is a hash of the text.
static bool kept_at(int which, const char *text, size_t n, wchar_t *out, size_t room) {
    uint64_t a = 14695981039346656037u, b = 1099511628211u * 7 + n;
    for (size_t i = 0; i < n; i++) { a = (a ^ (uint8_t)text[i]) * 1099511628211u; b = (b + (uint8_t)text[i]) * 6364136223846793005u + 1442695040888963407u; }
    wchar_t base[MAX_PATH];
    if (which == 0) {
        DWORD k = GetModuleFileNameW(NULL, base, MAX_PATH);
        wchar_t *cut = k && k < MAX_PATH ? wcsrchr(base, L'\\') : NULL;
        if (!cut) return false;
        *cut = 0;
        return swprintf(out, room, L"%ls\\shaders\\%016llx%016llx.cso", base, (unsigned long long)a, (unsigned long long)b) > 0;
    }
    DWORD k = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (!k || k >= MAX_PATH) return false;
    const wchar_t *steps[] = { L"\\MusiQ", L"\\cache", L"\\shaders" };
    wcscpy_s(out, room, base);
    for (int i = 0; i < 3; i++) { wcscat_s(out, room, steps[i]); CreateDirectoryW(out, NULL); }
    size_t l = wcslen(out);
    return swprintf(out + l, room - l, L"\\%016llx%016llx.cso", (unsigned long long)a, (unsigned long long)b) > 0;
}

static ID3DBlob *kept(const char *text, size_t n) {
    wchar_t path[MAX_PATH + 80];
    ID3DBlob *b = NULL;
    for (int i = 0; i < 2 && !b; i++) if (kept_at(i, text, n, path, MAX_PATH + 80)) D3DReadFileToBlob(path, &b);
    return b;
}

static void keep(const char *text, size_t n, ID3DBlob *b) {
    wchar_t path[MAX_PATH + 80], part[MAX_PATH + 100];
    if (!kept_at(1, text, n, path, MAX_PATH + 80)) return;
    // Whole or not at all, also when another MusiQ does the same.
    swprintf(part, MAX_PATH + 100, L"%ls.%lu", path, GetCurrentThreadId());
    if (FAILED(D3DWriteBlobToFile(b, part, TRUE)) || !MoveFileExW(part, path, MOVEFILE_REPLACE_EXISTING)) DeleteFileW(part);
}

static ID3D11Buffer *buffer(Room *r, UINT size) {
    D3D11_BUFFER_DESC d = { .ByteWidth = size, .Usage = D3D11_USAGE_DYNAMIC, .BindFlags = D3D11_BIND_CONSTANT_BUFFER, .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE };
    ID3D11Buffer *b = NULL;
    ID3D11Device_CreateBuffer(r->d, &d, NULL, &b);
    return b;
}
static void put(Room *r, ID3D11Buffer *b, const void *p, size_t n, size_t room) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(r->c, (ID3D11Resource *)b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, p, n < room ? n : room);
    ID3D11DeviceContext_Unmap(r->c, (ID3D11Resource *)b, 0);
}

static void drop_picture(Picture *p) { GONE(p->from); GONE(p->to); GONE(p->t); }

static bool make_picture(Room *r, Picture *p, UINT w, UINT h, DXGI_FORMAT f, bool mips) {
    memset(p, 0, sizeof *p);
    D3D11_TEXTURE2D_DESC d = { .Width = w, .Height = h, .MipLevels = mips ? 0 : 1, .ArraySize = 1, .Format = f, .SampleDesc = { 1, 0 },
        .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, .MiscFlags = mips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0 };
    p->w = w; p->h = h;
    bool ok = SUCCEEDED(ID3D11Device_CreateTexture2D(r->d, &d, NULL, &p->t)) && SUCCEEDED(ID3D11Device_CreateRenderTargetView(r->d, (ID3D11Resource *)p->t, NULL, &p->to)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(r->d, (ID3D11Resource *)p->t, NULL, &p->from));
    if (!ok) drop_picture(p);
    return ok;
}

void vd_close(uint64_t room) {
    Room *r = (Room *)(uintptr_t)room;
    if (!r) return;
    if (r->c) ID3D11DeviceContext_ClearState(r->c);
    drop_picture(&r->out);
    GONE(r->staging); GONE(r->disjoint); GONE(r->from); GONE(r->to); GONE(r->frame); GONE(r->params); GONE(r->heard); GONE(r->tiny);
    GONE(r->cut); GONE(r->smooth); GONE(r->copies); GONE(r->shows); GONE(r->all); GONE(r->c); GONE(r->d);
    free(r);
}

// 0 when there is no device that can do it.
uint64_t vd_open(void) {
    Room *r = calloc(1, sizeof *r);
    if (!r) return 0;
    const D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0;
    const D3D_DRIVER_TYPE kinds[] = { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP };
    HRESULT e = E_FAIL;
    for (int i = 0; i < 2 && FAILED(e); i++) e = D3D11CreateDevice(NULL, kinds[i], NULL, D3D11_CREATE_DEVICE_SINGLETHREADED, &want, 1, D3D11_SDK_VERSION, &r->d, NULL, &r->c);
    if (FAILED(e)) { free(r); return 0; }
    ID3DBlob *b = compiled(ALL_VS, sizeof ALL_VS - 1, "vs_5_0", 0, NULL, 0);
    if (b) { ID3D11Device_CreateVertexShader(r->d, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &r->all); ID3D10Blob_Release(b); }
    r->shows = pixel_shader(r, SHOW_PS, sizeof SHOW_PS - 1, 0, NULL, 0);
    r->copies = pixel_shader(r, COPY_PS, sizeof COPY_PS - 1, 0, NULL, 0);
    D3D11_SAMPLER_DESC s = { .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP, .ComparisonFunc = D3D11_COMPARISON_NEVER, .MaxLOD = D3D11_FLOAT32_MAX };
    ID3D11Device_CreateSamplerState(r->d, &s, &r->smooth);
    D3D11_RASTERIZER_DESC c = { .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE, .ScissorEnable = TRUE };
    ID3D11Device_CreateRasterizerState(r->d, &c, &r->cut);
    r->frame = buffer(r, 32);
    r->params = buffer(r, 65536);
    r->heard = buffer(r, PACKED * 4);
    r->tiny = buffer(r, 16);
    D3D11_QUERY_DESC q = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
    ID3D11Device_CreateQuery(r->d, &q, &r->disjoint);
    q.Query = D3D11_QUERY_TIMESTAMP;
    ID3D11Device_CreateQuery(r->d, &q, &r->from);
    ID3D11Device_CreateQuery(r->d, &q, &r->to);
    if (!r->all || !r->shows || !r->copies || !r->smooth || !r->cut || !r->frame || !r->params || !r->heard || !r->tiny || !r->disjoint || !r->from || !r->to) { vd_close((uint64_t)(uintptr_t)r); return 0; }
    return (uint64_t)(uintptr_t)r;
}

static Room *of(uint64_t r) { return (Room *)(uintptr_t)r; }

// 0 when it is refused; `why` then says so, ended by a 0.
uint64_t vd_shader(uint64_t room, const uint8_t *text, size_t n, uint8_t *why, size_t cap) {
    const char *t = (const char *)text;
    ID3D11PixelShader *p = NULL;
    ID3DBlob *b = kept(t, n);
    // A damaged one is made anew.
    if (b) { ID3D11Device_CreatePixelShader(of(room)->d, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &p); ID3D10Blob_Release(b); }
    if (p) { if (cap) why[0] = 0; return (uint64_t)(uintptr_t)p; }
    b = compiled(t, n, "ps_5_0", D3DCOMPILE_IEEE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, why, cap);
    if (!b) return 0;
    ID3D11Device_CreatePixelShader(of(room)->d, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &p);
    if (p) keep(t, n, b);
    ID3D10Blob_Release(b);
    return (uint64_t)(uintptr_t)p;
}
void vd_shader_free(uint64_t p) { if (p) ID3D11PixelShader_Release((ID3D11PixelShader *)(uintptr_t)p); }

uint64_t vd_picture(uint64_t room, uint32_t w, uint32_t h, int32_t mips) {
    Picture *p = calloc(1, sizeof *p);
    if (p && !make_picture(of(room), p, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, mips != 0)) { free(p); p = NULL; }
    return (uint64_t)(uintptr_t)p;
}
void vd_picture_free(uint64_t p) { if (p) { drop_picture((Picture *)(uintptr_t)p); free((Picture *)(uintptr_t)p); } }

// The picture that is shown, 8 bits a colour. 0 when there is no room; the old one stays then.
int32_t vd_out(uint64_t room, uint32_t w, uint32_t h) {
    Room *r = of(room);
    Picture p;
    ID3D11Texture2D *fresh = NULL;
    D3D11_TEXTURE2D_DESC d = { .Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = { 1, 0 }, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ };
    if (!make_picture(r, &p, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, false)) return 0;
    if (FAILED(ID3D11Device_CreateTexture2D(r->d, &d, NULL, &fresh))) { drop_picture(&p); return 0; }
    drop_picture(&r->out);
    GONE(r->staging);
    r->out = p;
    r->staging = fresh;
    return 1;
}

void vd_black(uint64_t room, uint64_t picture) {
    const float none[4] = { 0, 0, 0, 0 };
    Picture *p = (Picture *)(uintptr_t)picture;
    ID3D11DeviceContext_ClearRenderTargetView(of(room)->c, p->to, none);
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(p->t, &d);
    if (d.MipLevels > 1) ID3D11DeviceContext_GenerateMips(of(room)->c, p->from);
}
void vd_mips(uint64_t room, uint64_t picture) { ID3D11DeviceContext_GenerateMips(of(room)->c, ((Picture *)(uintptr_t)picture)->from); }

// What the ear packs, and the visual's frame and settings: read by every `vd_piece` after it.
void vd_heard(uint64_t room, const float *heard, size_t n) { put(of(room), of(room)->heard, heard, n * 4, PACKED * 4); }
void vd_given(uint64_t room, const uint8_t *frame, size_t fn, const uint8_t *params, size_t pn) {
    put(of(room), of(room)->frame, frame, fn, 32);
    put(of(room), of(room)->params, params, pn, 65536);
}

static HRESULT answer(Room *r, ID3D11Query *q, void *out, UINT n) {
    HRESULT e;
    // A picture is done in a few ms: asked often at first, then with rests.
    for (int i = 0; (e = ID3D11DeviceContext_GetData(r->c, (ID3D11Asynchronous *)q, out, n, 0)) == S_FALSE; i++) if (i < 50) SwitchToThread(); else Sleep(1);
    return e;
}

// Draws the part of `onto` and waits. Answers the seconds the GPU took, or -1 when the device is gone.
static double draw(Room *r, Picture *onto, ID3D11PixelShader *p, ID3D11ShaderResourceView *from, ID3D11Buffer *const *buffers, UINT count, D3D11_RECT part) {
    D3D11_VIEWPORT all = { 0, 0, (float)onto->w, (float)onto->h, 0, 1 };
    ID3D11ShaderResourceView *none = NULL;
    // What is drawn on can't be read meanwhile, and was perhaps read just now.
    ID3D11DeviceContext_PSSetShaderResources(r->c, 0, 1, &none);
    ID3D11DeviceContext_Begin(r->c, (ID3D11Asynchronous *)r->disjoint);
    ID3D11DeviceContext_End(r->c, (ID3D11Asynchronous *)r->from);
    ID3D11DeviceContext_OMSetRenderTargets(r->c, 1, &onto->to, NULL);
    ID3D11DeviceContext_RSSetViewports(r->c, 1, &all);
    ID3D11DeviceContext_RSSetScissorRects(r->c, 1, &part);
    ID3D11DeviceContext_RSSetState(r->c, r->cut);
    ID3D11DeviceContext_IASetPrimitiveTopology(r->c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(r->c, r->all, NULL, 0);
    ID3D11DeviceContext_PSSetShader(r->c, p, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(r->c, 0, 1, &r->smooth);
    ID3D11DeviceContext_PSSetShaderResources(r->c, 0, 1, &from);
    ID3D11DeviceContext_PSSetConstantBuffers(r->c, 0, count, buffers);
    ID3D11DeviceContext_Draw(r->c, 3, 0);
    ID3D11DeviceContext_OMSetRenderTargets(r->c, 0, NULL, NULL);
    ID3D11DeviceContext_End(r->c, (ID3D11Asynchronous *)r->to);
    ID3D11DeviceContext_End(r->c, (ID3D11Asynchronous *)r->disjoint);
    ID3D11DeviceContext_Flush(r->c);
    UINT64 a = 0, b = 0;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d = { 0 };
    if (answer(r, r->disjoint, &d, sizeof d) != S_OK || answer(r, r->from, &a, sizeof a) != S_OK || answer(r, r->to, &b, sizeof b) != S_OK) return -1;
    return d.Disjoint || !d.Frequency || b < a ? 0 : (double)(b - a) / (double)d.Frequency;
}

double vd_piece(uint64_t room, uint64_t next, uint64_t last, uint64_t shader, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    Room *r = of(room);
    ID3D11Buffer *b[3] = { r->frame, r->params, r->heard };
    D3D11_RECT part = { (LONG)x, (LONG)y, (LONG)(x + w), (LONG)(y + h) };
    return draw(r, (Picture *)(uintptr_t)next, (ID3D11PixelShader *)(uintptr_t)shader, ((Picture *)(uintptr_t)last)->from, b, 3, part);
}

// Puts `from` on the picture that is shown.
double vd_show(uint64_t room, uint64_t from, uint32_t count) {
    Room *r = of(room);
    uint32_t c[4] = { count };
    put(r, r->tiny, c, 16, 16);
    return draw(r, &r->out, r->shows, ((Picture *)(uintptr_t)from)->from, &r->tiny, 1, (D3D11_RECT){ 0, 0, (LONG)r->out.w, (LONG)r->out.h });
}

void vd_stretch(uint64_t room, uint64_t from, uint64_t to) {
    Room *r = of(room);
    Picture *p = (Picture *)(uintptr_t)to;
    float c[4] = { (float)p->w, (float)p->h };
    put(r, r->tiny, c, 16, 16);
    draw(r, p, r->copies, ((Picture *)(uintptr_t)from)->from, &r->tiny, 1, (D3D11_RECT){ 0, 0, (LONG)p->w, (LONG)p->h });
}

// The picture that is shown: rows from the top, blue, green, red, 255. 0 when it doesn't fit or can't be read.
int32_t vd_read(uint64_t room, uint8_t *out, size_t n) {
    Room *r = of(room);
    size_t row = (size_t)r->out.w * 4;
    if (!r->staging || n < row * r->out.h) return 0;
    ID3D11DeviceContext_CopyResource(r->c, (ID3D11Resource *)r->staging, (ID3D11Resource *)r->out.t);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(r->c, (ID3D11Resource *)r->staging, 0, D3D11_MAP_READ, 0, &m))) return 0;
    for (UINT y = 0; y < r->out.h; y++) memcpy(out + y * row, (const uint8_t *)m.pData + (size_t)y * m.RowPitch, row);
    ID3D11DeviceContext_Unmap(r->c, (ID3D11Resource *)r->staging, 0);
    return 1;
}

void vd_nap(uint32_t microseconds) { Sleep((microseconds + 999) / 1000); }
