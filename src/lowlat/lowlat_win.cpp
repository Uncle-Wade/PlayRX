// AnalogRX low latency mode: the Direct3D 11 window (see lowlat.h).
//
// The window thread waits for lines (an event set every few lines by line()), uploads just the rows that changed
// into a texture, draws it (fit, stretched or zoomed: set_scale()) and presents at once (sync interval 0, tearing
// allowed). The swap chain is flip model with a frame latency of 1, waited on before each frame, so presents never
// queue up behind the display: when the compositor is in the way (a window) it is one refresh behind at most; full
// screen, the display shows each present as it scans.
//
// No tearing (set_vsync()): line() wakes the thread only when a field has finished (its last line in, or the next
// field starting); the thread puts in the lines up to there (not the next field's first lines) and presents with
// sync interval 1, so the screen shows each finished picture whole at its next refresh. Presenting lines as they
// come, even in step with the refreshes, can't do that: the camera (59.94 pictures a second) and the screen (~60)
// aren't in step, so any refresh would show the top of one picture over the bottom of the one before, with the seam
// rolling slowly through the picture. The cost: a line waits for the rest of its picture and then for the refresh,
// about one refresh more on average than tearing full screen (~17 ms at 60 Hz), half that in a window. Once in a
// while a refresh has no new picture (the screen a little faster than the camera: one picture shown twice) or a
// picture is passed over (slower). Nothing presented when nothing changed, in either mode.
#include "lowlat.h"
#include "perf.h"

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <mmsystem.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>

#include "log.h"
#include "mmcss.h"
#include "watchdog.h"

namespace arx {
namespace {

template <class T>
void release(T *&p) {
  if (p) p->Release();
  p = nullptr;
}

std::wstring wide(const std::string &s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

const char kShader[] = R"(
Texture2D pic : register(t0);
SamplerState smp : register(s0);
struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) {
  V o;
  o.uv = float2((id << 1) & 2, id & 2);
  o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
  return o;
}
float4 ps(V i) : SV_Target { return float4(pic.Sample(smp, i.uv).rgb, 1); }
// Sharp scaling (Settings -> Picture): Catmull-Rom bicubic, the 4 x 4 texels round the point in 9 bilinear taps
// (the two middle taps of each row / column merged into one, placed between them by their weights). Sharper than
// bilinear on an upscale without visible ringing. smp must be the linear sampler.
float4 ps_hq(V i) : SV_Target {
  float tw, th;
  pic.GetDimensions(tw, th);
  const float2 size = float2(tw, th), inv = 1 / size;
  const float2 at = i.uv * size, t1 = floor(at - 0.5) + 0.5, f = at - t1;
  const float2 w0 = f * (-0.5 + f * (1 - 0.5 * f)), w1 = 1 + f * f * (-2.5 + 1.5 * f);
  const float2 w2 = f * (0.5 + f * (2 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
  const float2 w12 = w1 + w2;
  const float2 p0 = (t1 - 1) * inv, p3 = (t1 + 2) * inv, p12 = (t1 + w2 / w12) * inv;
  float3 c = 0;
  c += pic.SampleLevel(smp, float2(p0.x, p0.y), 0).rgb * (w0.x * w0.y);
  c += pic.SampleLevel(smp, float2(p12.x, p0.y), 0).rgb * (w12.x * w0.y);
  c += pic.SampleLevel(smp, float2(p3.x, p0.y), 0).rgb * (w3.x * w0.y);
  c += pic.SampleLevel(smp, float2(p0.x, p12.y), 0).rgb * (w0.x * w12.y);
  c += pic.SampleLevel(smp, float2(p12.x, p12.y), 0).rgb * (w12.x * w12.y);
  c += pic.SampleLevel(smp, float2(p3.x, p12.y), 0).rgb * (w3.x * w12.y);
  c += pic.SampleLevel(smp, float2(p0.x, p3.y), 0).rgb * (w0.x * w3.y);
  c += pic.SampleLevel(smp, float2(p12.x, p3.y), 0).rgb * (w12.x * w3.y);
  c += pic.SampleLevel(smp, float2(p3.x, p3.y), 0).rgb * (w3.x * w3.y);
  return float4(saturate(c), 1);
}
// the scaled picture (already window-sized) onto the window, pixel for pixel
float4 ps_copy(V i) : SV_Target {
  float tw, th;
  pic.GetDimensions(tw, th);
  return float4(pic.Load(int3(min(int2(i.uv * float2(tw, th)), int2(tw, th) - 1), 0)).rgb, 1);
}
// the record button, drawn in its own viewport: a white ring round a red dot; recording, a solid red dot in the ring
float4 btn(float2 uv, bool on) {
  float r = length(uv * 2 - 1);
  if (r > 1) discard;
  if (r > 0.84) return float4(1, 1, 1, 1);
  if (r < (on ? 0.84 : 0.56)) return float4(0.9, 0.08, 0.08, 1);
  discard;
  return float4(0, 0, 0, 1);
}
float4 ps_idle(V i) : SV_Target { return btn(i.uv, false); }
float4 ps_rec(V i) : SV_Target { return btn(i.uv, true); }
)";

// The record button: how long it stays after the mouse last moved, and its size (a share of the window's height,
// with a floor) and margin, in pixels.
constexpr int kBtnShowMs = 3000;
int btn_size(LONG h) { return std::max<int>(36, static_cast<int>(h / 18)); }

constexpr wchar_t kClass[] = L"PlayLowLatency";

// Smooth lines (the decoder's build_field, one line): the line between field lines p (above) and q (below), each
// pixel averaged along whichever of 5 directions matches best, so a diagonal edge stays a clean diagonal.
// (Each row's brightness worked out once, not ten times per pixel: the same result, several times less work.)
void edge_interp(uint8_t *dst, const uint8_t *p, const uint8_t *q, int W) {
  thread_local std::vector<int> lp, lq;
  if (static_cast<int>(lp.size()) < W) lp.resize(W), lq.resize(W);
  for (int x = 0; x < W; x++) {
    lp[x] = p[x * 4] + 2 * p[x * 4 + 1] + p[x * 4 + 2];
    lq[x] = q[x * 4] + 2 * q[x * 4 + 1] + q[x * 4 + 2];
  }
  static constexpr int kPen[5] = {40, 32, 0, 32, 40};  // prefer straight down (24 + 8 |d|)
  for (int x = 0; x < W; x++) {
    int best = 0, bc = 1 << 30;
    const int dmax = std::min({2, x, W - 1 - x});
    for (int d = -dmax; d <= dmax; d++) {
      const int c = std::abs(lp[x + d] - lq[x - d]) + kPen[d + 2];
      if (c < bc) bc = c, best = d;
    }
    const uint8_t *a = p + (x + best) * 4, *b = q + (x - best) * 4;
    for (int k = 0; k < 4; k++) dst[x * 4 + k] = static_cast<uint8_t>((a[k] + b[k] + 1) >> 1);
  }
}

// the refresh rate of the screen a window is on, as Windows reports it (whole Hz: 59 for 59.94); 60 if unknown
double screen_hz(HWND h) {
  MONITORINFOEXW mi{};
  mi.cbSize = sizeof(mi);
  DEVMODEW dm{};
  dm.dmSize = sizeof(dm);
  if (GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi) &&
      EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 20 &&
      dm.dmDisplayFrequency <= 500)
    return dm.dmDisplayFrequency == 59 ? 59.94 : dm.dmDisplayFrequency;
  return 60;
}

// Where the screen is in its scan (gdi32's D3DKMTGetScanLine, Windows 7 and newer), for tearing: see
// the "beam" in run(). Its own copies of the D3DKMT structures (the same layout), so no driver kit header is needed.
struct Beam {
  struct Open {
    HDC hdc;
    UINT adapter;
    LUID luid;
    UINT source;
  };
  struct Scan {
    UINT adapter, source;
    BOOLEAN vblank;
    UINT line;
  };
  struct Close {
    UINT adapter;
  };
  using Fn = LONG(APIENTRY *)(void *);
  Fn open_ = nullptr, scan_ = nullptr, close_ = nullptr;
  UINT adapter = 0, source = 0;
  int height = 0;
  HMONITOR mon = nullptr;
  bool ok = false;
  Beam() {
    HMODULE g = GetModuleHandleW(L"gdi32.dll");
    if (!g) g = LoadLibraryW(L"gdi32.dll");
    if (!g) return;
    open_ = reinterpret_cast<Fn>(reinterpret_cast<void *>(GetProcAddress(g, "D3DKMTOpenAdapterFromHdc")));
    scan_ = reinterpret_cast<Fn>(reinterpret_cast<void *>(GetProcAddress(g, "D3DKMTGetScanLine")));
    close_ = reinterpret_cast<Fn>(reinterpret_cast<void *>(GetProcAddress(g, "D3DKMTCloseAdapter")));
  }
  ~Beam() { detach(); }
  void detach() {
    if (ok && close_) {
      Close c{adapter};
      close_(&c);
    }
    ok = false;
  }
  // the screen the window is on (again only when it changed)
  void attach(HMONITOR m) {
    if (m == mon) return;
    detach();
    mon = m;
    if (!open_ || !scan_) return;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m, &mi)) return;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) || dm.dmPelsHeight < 100) return;
    height = static_cast<int>(dm.dmPelsHeight);
    HDC dc = CreateDCW(nullptr, mi.szDevice, nullptr, nullptr);
    if (!dc) return;
    Open o{dc, 0, {}, 0};
    if (open_(&o) == 0) adapter = o.adapter, source = o.source, ok = true;
    DeleteDC(dc);
  }
  // how far down its picture the screen is scanning (0 .. 1), or -1 in the vertical blank; false: not known
  bool where(double &f) {
    if (!ok) return false;
    Scan sc{adapter, source, 0, 0};
    if (scan_(&sc) != 0) return false;
    f = sc.vblank ? -1.0 : std::min(1.0, static_cast<double>(sc.line) / height);
    return true;
  }
};

// the window procedure's state (one window per thread)
struct Win {
  bool resized = false, closed = false, toggle_fs = false, leave_fs = false;
  bool record = false;     // R, or a click on the record button
  bool scale = false;      // A: the next picture size
  bool vsync = false;      // V: No tearing on / off
  bool moved = false;      // the mouse moved (the record button shows)
  RECT btn{};              // where the record button is drawn (empty: not shown)
};

bool in_btn(const Win *w, LPARAM lp) {
  const POINT p{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
  return w && w->btn.right > w->btn.left && PtInRect(&w->btn, p);
}

LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
  Win *w = reinterpret_cast<Win *>(GetWindowLongPtrW(h, GWLP_USERDATA));
  switch (m) {
    case WM_SIZE:
      if (w) w->resized = true;
      return 0;
    case WM_MOUSEMOVE:
      if (w) w->moved = true;
      return 0;
    case WM_LBUTTONDOWN:
      if (in_btn(w, lp)) w->record = true;
      return 0;
    case WM_LBUTTONDBLCLK:  // (the second click of a double-click on the button is another press of it)
      if (in_btn(w, lp)) w->record = true;
      else if (w) w->toggle_fs = true;
      return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
      if (w && (wp == VK_F11 || (wp == VK_RETURN && (GetKeyState(VK_MENU) & 0x8000)))) {
        w->toggle_fs = true;
        return 0;
      }
      if (w && wp == VK_ESCAPE) {
        w->leave_fs = true;
        return 0;
      }
      if (w && wp == 'R' && !(lp & (1 << 30))) {  // not the key's auto-repeat
        w->record = true;
        return 0;
      }
      if (w && wp == 'A' && !(lp & (1 << 30))) {
        w->scale = true;
        return 0;
      }
      if (w && wp == 'V' && !(lp & (1 << 30))) {
        w->vsync = true;
        return 0;
      }
      break;
    case WM_CLOSE:
      if (w) w->closed = true;
      return 0;
    case WM_ERASEBKGND:
      return 1;
  }
  return DefWindowProcW(h, m, wp, lp);
}

}  // namespace

LowLatWindow::~LowLatWindow() { show(0, ""); }

void LowLatWindow::show(int n, const std::string &title) {
  if (n <= 0) {
    _slot = 0;
    _quit = true;
    if (_event) SetEvent(_event);
    if (_th.joinable()) _th.join();
    return;
  }
  if (!_event) _event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  const int was = _slot.exchange(n);
  set_title(title);
  if (was != n) clear();
  if (_running) return;           // already open: it shows slot n from now on
  if (_th.joinable()) _th.join();     // the user closed it
  _quit = false;
  {
    std::lock_guard<std::mutex> l(_m);
    _err.clear();
    _st = Stats{};
    _title_dirty = true;
  }
  _running = true;
  _th = std::thread([this] { run(); });
}

int64_t LowLatWindow::stalled_ms() const {
  const int64_t b = _beat.load();
  return _running && b ? std::max<int64_t>(0, watchdog::mono_ms() - b) : 0;
}

void LowLatWindow::set_title(const std::string &title) {
  std::lock_guard<std::mutex> l(_m);
  if (_title != title) _title = title, _title_dirty = true;
}

void LowLatWindow::clear() {
  {
    std::lock_guard<std::mutex> l(_m);
    _clear_req = true;
    _pend.clear();
    _cut = 0;
    for (auto &s : _stamp) std::fill(s.begin(), s.end(), 0);
  }
  if (_event) SetEvent(_event);
}

void LowLatWindow::line(int n, const kp::Line &ln) {
  if (n != _slot.load(std::memory_order_relaxed) || n == 0) return;
  bool signal = false;
  {
    std::lock_guard<std::mutex> l(_m);
    const int W = ln.width, A = ln.active, H = 2 * A;
    if (W != _w || H != _h) {
      _w = W;
      _h = H;
      for (int f = 0; f < 2; f++) {
        _fld[f].assign(static_cast<size_t>(W) * A * 4, 0);
        _stamp[f].assign(A, 0);
      }
      _pend.clear();
      _cut = 0;
      _resized = true;
    }
    if (ln.row < 0 || ln.row >= A) return;
    // a new pass of a field: the other field came in between, or the lines started again from the top. The field
    // before has finished, if its last line didn't say so (a weak signal can lose it)
    const int f = ln.field ? 1 : 0, k = ln.row;
    const bool vsync = _vsync.load(std::memory_order_relaxed);
    if (f != _lastf || k + 8 < _lastk) {
      _pass[f]++;
      if (!_done && !_pend.empty()) _cut = _pend.size(), _finished++, signal = vsync;
      _done = false;
    }
    _lastf = f;
    _lastk = k;
    const size_t rowb = static_cast<size_t>(W) * 4;
    std::memcpy(_fld[f].data() + k * rowb, ln.data, rowb);
    _stamp[f][k] = _pass[f];
    _pend.push_back({f, k, ln.t_s});
    _lines++;
    if (k == A - 1 && !_done) _done = true, _cut = _pend.size(), _finished++, signal = vsync;  // the field's last line
    if (++_since_signal >= 8) {  // ~0.5 ms of picture: present it (No tearing: only when a picture finishes)
      _since_signal = 0;
      signal = signal || !vsync;
    }
  }
  if (signal) SetEvent(_event);
}

LowLatWindow::Stats LowLatWindow::stats() {
  std::lock_guard<std::mutex> l(_m);
  Stats s = _st;
  s.error = _err;
  return s;
}

void LowLatWindow::run() {
  arx::perf::name_thread("low latency window");
  auto fail = [this](const std::string &e) {
    KP_LOGE("low latency window: %s", e.c_str());
    std::lock_guard<std::mutex> l(_m);
    _err = e;
  };
  HINSTANCE inst = GetModuleHandleW(nullptr);
  static bool registered = false;
  if (!registered) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = kClass;
    registered = RegisterClassExW(&wc) != 0;
  }
  arx::mmcss_thread(true);  // the window thread ahead of ordinary threads too
  timeBeginPeriod(1);  // 1 ms timer resolution while low latency is on (sleeps and timeouts wake on time)
  Win win;
  RECT r{0, 0, 960, 720};
  AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
  HWND hwnd = CreateWindowExW(0, kClass, L"Low latency", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                              r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
  if (!hwnd) {
    fail("could not create the window");
    _slot = 0;
    return;
  }
  SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&win));
  _hwnd = hwnd;
  if (_aset.exchange(false)) {  // (a restart: where the old window was, if that is still on a screen)
    const int w = _aw, h = _ah;
    const RECT a{_ax, _ay, _ax + w, _ay + h};
    if (w > 100 && h > 100 && MonitorFromRect(&a, MONITOR_DEFAULTTONULL))
      SetWindowPos(hwnd, nullptr, a.left, a.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
  }

  ID3D11Device *dev = nullptr;
  ID3D11DeviceContext *ctx = nullptr;
  IDXGISwapChain1 *sc = nullptr;
  ID3D11RenderTargetView *rtv = nullptr;
  ID3D11VertexShader *vs = nullptr;
  ID3D11PixelShader *ps = nullptr, *ps_idle = nullptr, *ps_rec = nullptr, *ps_hq = nullptr, *ps_copy = nullptr;
  ID3D11SamplerState *smp = nullptr;
  ID3D11Texture2D *tex = nullptr;
  ID3D11ShaderResourceView *srv = nullptr;
  // Sharp scaling: the picture scaled to the window's size once, into a texture of its own (only the rows that
  // changed are scaled again, so the bicubic costs a band of the picture per present, not the whole of it), then
  // copied onto the window at every present. The scissor keeps each scaling pass to its band.
  ID3D11Texture2D *big = nullptr;
  ID3D11ShaderResourceView *big_srv = nullptr;
  ID3D11RenderTargetView *big_rtv = nullptr;
  ID3D11RasterizerState *scissor = nullptr;
  int bw = 0, bh = 0;
  bool big_stale = true;
  HANDLE waitable = nullptr;
  bool tearing = false, fullscreen = false;
  UINT sc_flags = 0;
  RECT saved{};
  LONG_PTR saved_style = 0;
  int tw = 0, th = 0;
  std::vector<uint8_t> up;

  auto setup = [&]() -> bool {
    const D3D_FEATURE_LEVEL fl[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, fl, 4, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fl, 4, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) return fail("no Direct3D 11 device"), false;
    IDXGIDevice *dd = nullptr;
    IDXGIAdapter *ad = nullptr;
    IDXGIFactory2 *f2 = nullptr;
    dev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dd));
    if (dd) dd->GetAdapter(&ad);
    if (ad) ad->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void **>(&f2));
    release(ad);
    release(dd);
    if (!f2) return fail("DXGI 1.2 is missing (Windows 8 or newer needed)"), false;
    IDXGIFactory5 *f5 = nullptr;
    if (SUCCEEDED(f2->QueryInterface(__uuidof(IDXGIFactory5), reinterpret_cast<void **>(&f5)))) {
      BOOL allow = FALSE;
      if (SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow)))) tearing = allow;
      release(f5);
    }
    sc_flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.Scaling = DXGI_SCALING_NONE;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    d.Flags = sc_flags;
    hr = f2->CreateSwapChainForHwnd(dev, hwnd, &d, nullptr, nullptr, &sc);
    if (FAILED(hr)) {  // before Windows 10: no flip discard
      d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
      hr = f2->CreateSwapChainForHwnd(dev, hwnd, &d, nullptr, nullptr, &sc);
    }
    f2->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);  // full screen is ours (borderless)
    release(f2);
    if (FAILED(hr) || !sc) return fail("could not create the swap chain"), false;
    IDXGISwapChain2 *sc2 = nullptr;
    if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain2), reinterpret_cast<void **>(&sc2)))) {
      sc2->SetMaximumFrameLatency(1);
      waitable = sc2->GetFrameLatencyWaitableObject();
      release(sc2);
    }
    // the shaders, compiled here (d3dcompiler_47.dll is part of Windows 10 and newer)
    HMODULE dc = LoadLibraryW(L"d3dcompiler_47.dll");
    auto compile = dc ? reinterpret_cast<pD3DCompile>(GetProcAddress(dc, "D3DCompile")) : nullptr;
    if (!compile) return fail("d3dcompiler_47.dll is missing"), false;
    ID3DBlob *bv = nullptr, *bp = nullptr, *err = nullptr;
    compile(kShader, sizeof(kShader) - 1, "lowlat", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &bv, &err);
    release(err);
    compile(kShader, sizeof(kShader) - 1, "lowlat", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &bp, &err);
    release(err);
    if (bv) dev->CreateVertexShader(bv->GetBufferPointer(), bv->GetBufferSize(), nullptr, &vs);
    if (bp) dev->CreatePixelShader(bp->GetBufferPointer(), bp->GetBufferSize(), nullptr, &ps);
    for (auto [name, out] : {std::pair<const char *, ID3D11PixelShader **>{"ps_idle", &ps_idle}, {"ps_rec", &ps_rec},
                             {"ps_hq", &ps_hq}, {"ps_copy", &ps_copy}}) {
      ID3DBlob *b = nullptr;
      compile(kShader, sizeof(kShader) - 1, "lowlat", nullptr, nullptr, name, "ps_4_0", 0, 0, &b, &err);
      release(err);
      if (b) dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, out);
      release(b);
    }
    release(bv);
    release(bp);
    if (!vs || !ps) return fail("could not compile the shaders"), false;
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sd, &smp);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = TRUE;
    dev->CreateRasterizerState(&rd, &scissor);
    if (!ps_hq || !ps_copy || !scissor) KP_LOGW("low latency window: sharp scaling unavailable, bilinear instead");
    return true;
  };
  auto make_rtv = [&] {
    release(rtv);
    ID3D11Texture2D *bb = nullptr;
    if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&bb)))) {
      dev->CreateRenderTargetView(bb, nullptr, &rtv);
      release(bb);
    }
  };
  bool cursor = true;  // full screen hides the mouse pointer, and shows it while the record button is up
  auto set_fullscreen = [&](bool on) {
    if (on == fullscreen) return;
    fullscreen = on;
    _fs = on;
    if (on) {
      GetWindowRect(hwnd, &saved);
      saved_style = GetWindowLongPtrW(hwnd, GWL_STYLE);
      MONITORINFO mi{sizeof(mi)};
      GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
      SetWindowLongPtrW(hwnd, GWL_STYLE, (saved_style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
      SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                   mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
      if (cursor) ShowCursor(FALSE), cursor = false;
    } else {
      SetWindowLongPtrW(hwnd, GWL_STYLE, saved_style);
      SetWindowPos(hwnd, nullptr, saved.left, saved.top, saved.right - saved.left, saved.bottom - saved.top,
                   SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOOWNERZORDER);
      if (!cursor) ShowCursor(TRUE), cursor = true;
    }
    win.resized = true;
  };

  const bool ok = setup();
  if (ok) {
    make_rtv();
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    KP_LOGI("low latency window: open (tearing %s)", tearing ? "allowed" : "not supported: one refresh behind");
  }
  using clk = std::chrono::steady_clock;

  auto pump = [&] {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  };
  double hz = screen_hz(hwnd);  // (for the UI)
  uint64_t finished_seen = 0;
  auto finished_at = clk::now();  // (No tearing: the last finished picture; lines with none for 100 ms go anyway)
  auto t0 = clk::now();
  uint64_t presents = 0, lines0 = 0, seen_lines = 0;
  double pend_old = 0, age_sum = 0, age_max = 0;
  uint64_t age_n = 0;
  auto last_line = clk::now();
  struct Job {
    int f, k;
    bool has[3];  // the line above / itself / below (same field, same pass)
  };
  std::vector<Job> jobs;
  std::vector<uint8_t> work, frame;  // the lines copied out; the picture (window thread only)
  bool first = true, blanked = false, was_vsync = false;
  bool have_slot = false;  // (waited the swap chain's waitable for the next present; see there)
  // Tearing, the beam: the screen scans down its picture at about the rate the camera's lines come in
  // (60 vs 59.94 a second), so where the two meet, a present every few lines raced the scan: each block of new
  // lines went up either just before the scan reached it (shown) or just after (the picture before shown there
  // instead), block after block, a stack of seams that rolled slowly through the picture. Now, once a present
  // would put new lines where the scan has already been, nothing more is presented until the scan starts again at
  // the top: one clean seam per refresh, and every line still on screen as soon as the scan can show it.
  Beam beam;
  beam.attach(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
  bool conceded = false;  // (the new lines wait for the next scan)
  double beam_last = -1;
  double mon_top = 0, mon_h = 0;  // the window's screen (window coordinates), for where its lines are on it
  auto find_mon = [&] {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi))
      mon_top = mi.rcMonitor.top, mon_h = mi.rcMonitor.bottom - mi.rcMonitor.top;
  };
  find_mon();
  auto last_present = clk::now();
  auto wake_at = clk::now();
  bool wake_set = false;  // (a window, tearing: when to wake for the present before the next refresh)
  auto beam_seen = clk::now();
  uint64_t held = 0;
  int acc_lo = 1 << 30, acc_hi = 0;  // the texture rows changed since the last present
  int last_look = -1, title_key = -1;  // (scale, shape, sharp scaling, the record button: drawn again when one changes)
  int stat_n = 0;  // (once-a-second rounds, for the log every 30)
  auto moved_at = clk::now() - std::chrono::hours(1);  // the mouse last moved (the record button)
  auto placed_at = clk::now() - std::chrono::hours(1);
  while (ok && !_quit && !win.closed) {
    _beat = watchdog::mono_ms();  // (the watchdog: this thread is alive)
    if (clk::now() - placed_at > std::chrono::milliseconds(200) && !IsIconic(hwnd)) {
      // where it is when not full screen, five times a second (the watchdog: a restart opens it there)
      placed_at = clk::now();
      RECT p = saved;
      if (!fullscreen) GetWindowRect(hwnd, &p);
      if (p.right > p.left && p.bottom > p.top) _px = p.left, _py = p.top, _pw = p.right - p.left, _ph = p.bottom - p.top, _pok = true;
    }
    // window messages, then wait for lines (or a message, or 100 ms); No tearing: for a finished picture
    pump();
    if (win.toggle_fs) win.toggle_fs = false, set_fullscreen(!fullscreen);
    if (win.leave_fs) win.leave_fs = false, set_fullscreen(false);
    if (_want_fs.exchange(false)) set_fullscreen(true);  // (a restart: the pilot was full screen)
    if (_want_front.exchange(false)) watchdog::bring_to_front(hwnd);  // (a restart: in front of the others)
    if (win.record) win.record = false, _rec_req = true, moved_at = clk::now();
    if (win.scale) win.scale = false, _scale_req = true;
    if (win.vsync) win.vsync = false, _vsync_req = true;
    if (win.moved) win.moved = false, moved_at = clk::now();
    const bool btn_up = clk::now() - moved_at < std::chrono::milliseconds(kBtnShowMs);
    if (fullscreen && btn_up != cursor) ShowCursor(btn_up ? TRUE : FALSE), cursor = btn_up;
    if (win.closed || _quit) break;
    const bool vsync = _vsync.load(std::memory_order_relaxed);
    bool redraw = first;  // the whole window to be drawn again even with no new lines
    if (win.resized) {
      win.resized = false;
      release(rtv);
      ctx->ClearState();
      RECT cr;
      GetClientRect(hwnd, &cr);
      sc->ResizeBuffers(0, std::max<LONG>(cr.right, 1), std::max<LONG>(cr.bottom, 1), DXGI_FORMAT_UNKNOWN, sc_flags);
      make_rtv();
      redraw = true;
    } else if (!first) {
      HANDLE hs[1] = {static_cast<HANDLE>(_event)};
      // (a window, tearing: woken for its one present a refresh even when no lines come, as in the camera's blank)
      DWORD ms = 100;
      if (wake_set) {
        const auto left = std::chrono::duration_cast<std::chrono::microseconds>(wake_at - clk::now()).count();
        ms = left <= 0 ? 0 : static_cast<DWORD>(std::min<int64_t>(100, (left + 999) / 1000));
      }
      MsgWaitForMultipleObjects(1, hs, FALSE, ms, QS_ALLINPUT);
    }
    if (vsync != was_vsync) {
      was_vsync = vsync;
      redraw = true;
      KP_LOGI("low latency window: %s", vsync ? "no tearing (finished pictures, at the screen's refresh)" : "tearing allowed (lowest delay)");
    }
    // the swap chain is ready for another frame (returns at once unless the display is behind). The waitable is a
    // count, one per frame the display has taken: waited on once per present, no more. A round that presents nothing
    // keeps the one it has for the next (waiting again then found none, and sat out the 50 ms: a stall each time)
    if (waitable && !have_slot) have_slot = WaitForSingleObjectEx(waitable, 50, TRUE) == WAIT_OBJECT_0;
    first = false;

    // the rows that changed since the last frame, into the texture
    int dlo = 1 << 30, dhi = 0;
    bool smooth = true;
    {
      std::lock_guard<std::mutex> l(_m);
      if (_clear_req) {
        _clear_req = false;
        std::fill(frame.begin(), frame.end(), 0);
        dlo = 0;
        dhi = th;
      }
      // no lines for half a second (no signal, a retune, a spare): black, not a frozen picture
      if (_lines != seen_lines) {
        seen_lines = _lines;
        last_line = clk::now();
        blanked = false;
      } else if (!blanked && clk::now() - last_line > std::chrono::milliseconds(500)) {
        std::fill(frame.begin(), frame.end(), 0);
        dlo = 0;
        dhi = th;
        blanked = true;
      }
      if (_resized || _w != tw || _h != th) {
        _resized = false;
        release(srv);
        release(tex);
        tw = _w;
        th = _h;
        if (tw > 0 && th > 0) {
          D3D11_TEXTURE2D_DESC td{};
          td.Width = tw;
          td.Height = th;
          td.MipLevels = td.ArraySize = 1;
          td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
          td.SampleDesc.Count = 1;
          td.Usage = D3D11_USAGE_DEFAULT;
          td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
          if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &tex))) dev->CreateShaderResourceView(tex, nullptr, &srv);
        }
        frame.assign(static_cast<size_t>(tw) * th * 4, 0);
        dlo = 0;
        dhi = th;
      }
      // the new lines, each with the lines either side of it in its field when they are from the same pass
      // (copied out, so the picture is built without holding up the decoder)
      const int A = th / 2;
      const size_t rowb = static_cast<size_t>(tw) * 4;
      jobs.clear();
      // No tearing: the lines up to the end of the newest finished picture (none if none has finished since, unless
      // nothing has for 100 ms: a signal too broken to finish one still shows)
      size_t take = _pend.size();
      if (vsync) {
        if (_finished != finished_seen) finished_seen = _finished, finished_at = clk::now(), take = _cut;
        else if (clk::now() - finished_at < std::chrono::milliseconds(100)) take = 0;
      }
      take = std::min(take, _pend.size());
      if (A > 0) {
        if (work.size() < take * 3 * rowb) work.resize(take * 3 * rowb);
        for (size_t pi = 0; pi < take; pi++) {
          const Pend &p = _pend[pi];
          Job j{p.f, p.k, {false, true, false}};
          uint8_t *dst = work.data() + jobs.size() * 3 * rowb;
          for (int d = -1; d <= 1; d++) {
            const int kk = p.k + d;
            const bool ok = kk >= 0 && kk < A && (d == 0 || _stamp[p.f][kk] == _pass[p.f]);
            j.has[d + 1] = ok;
            if (ok) std::memcpy(dst + (d + 1) * rowb, _fld[p.f].data() + kk * rowb, rowb);
          }
          jobs.push_back(j);
        }
      }
      // (kept over rounds that present nothing: the beam's held lines count from when they came in)
      for (size_t pi = 0; pi < take; pi++)
        if (_pend[pi].t > 0 && (pend_old == 0 || _pend[pi].t < pend_old)) pend_old = _pend[pi].t;
      _pend.erase(_pend.begin(), _pend.begin() + static_cast<std::ptrdiff_t>(take));
      _cut = _cut > take ? _cut - take : 0;
      smooth = kp::smooth_lines_on();
      // the caption: the pilot, and how the window is set (both switch from the keyboard here)
      const int set_key = std::clamp(_scale.load(std::memory_order_relaxed), 0, 2) * 2 + (vsync ? 1 : 0);
      if (_title_dirty || set_key != title_key) {
        _title_dirty = false;
        title_key = set_key;
        static const char *const kSize[] = {"fit", "stretch", "zoom"};
        SetWindowTextW(hwnd, wide(_title + "  —  low latency  ·  Tearing (V): " + (vsync ? "off" : "on") +
                                  "  ·  Picture size (A): " + kSize[set_key / 2] +
                                  "  ·  F11 / double-click: full screen  ·  R: record").c_str());
      }
    }

    // the picture: each new line in its own place (field 1 the upper lines, 0 the lower). Smooth lines (the app's
    // setting): the line between it and its neighbour above / below in the field, filled along edges as the normal
    // picture does; off: the line twice, as the normal picture does then.
    if (tex && !jobs.empty()) {
      const int A = th / 2;
      const size_t rowb = static_cast<size_t>(tw) * 4;
      auto put = [&](int y, const uint8_t *src) {
        std::memcpy(frame.data() + y * rowb, src, rowb);
        dlo = std::min(dlo, y);
        dhi = std::max(dhi, y + 1);
      };
      auto between = [&](int y, const uint8_t *p, const uint8_t *q) {
        edge_interp(frame.data() + y * rowb, p, q, tw);
        dlo = std::min(dlo, y);
        dhi = std::max(dhi, y + 1);
      };
      for (size_t i = 0; i < jobs.size(); i++) {
        const Job &j = jobs[i];
        const uint8_t *r = work.data() + i * 3 * rowb, *above = r, *cur = r + rowb, *below = r + 2 * rowb;
        const bool upper = j.f == 1;
        const int y = upper ? 2 * j.k : 2 * j.k + 1;
        put(y, cur);
        if (!smooth) {
          put(y ^ 1, cur);
          continue;
        }
        if (y > 0) {
          if (j.has[0]) between(y - 1, above, cur);
          else if (!upper && j.k == 0) put(0, cur);
        }
        if (y + 1 < th) {
          // (when the line below is in this round too, it fills the line between: the same result, done once)
          const bool next_does_it = i + 1 < jobs.size() && jobs[i + 1].f == j.f && jobs[i + 1].k == j.k + 1;
          if (j.has[2]) {
            if (!next_does_it) between(y + 1, cur, below);
          }
          else if (upper && j.k == A - 1) put(th - 1, cur);
        }
      }
    }
    if (tex && dhi > dlo) {
      const int lo = std::max(dlo, 0), hi = std::min(dhi, th);
      if (hi > lo) {
        acc_lo = std::min(acc_lo, lo), acc_hi = std::max(acc_hi, hi);
        const D3D11_BOX box{0, static_cast<UINT>(lo), 0, static_cast<UINT>(tw), static_cast<UINT>(hi), 1};
        ctx->UpdateSubresource(tex, 0, &box, frame.data() + static_cast<size_t>(lo) * tw * 4, tw * 4, 0);
      }
    }

    // draw: the picture 4:3 (a 16:9 camera: 16:9) in the middle, black around it; stretched to the window; or
    // zoomed to fill it, cut off where it doesn't fit (set_scale()). Only when something changed.
    const int scale = std::clamp(_scale.load(std::memory_order_relaxed), 0, 2);
    const bool wide16 = _wide.load(), hq_on = _hq.load(std::memory_order_relaxed);
    const bool rec = _recording.load();
    const bool show_btn = rec || clk::now() - moved_at < std::chrono::milliseconds(kBtnShowMs);
    const int look = scale | (wide16 ? 4 : 0) | (hq_on ? 8 : 0) | (show_btn ? 16 : 0) | (rec ? 32 : 0);
    if (look != last_look) last_look = look, redraw = true;
    RECT cr;
    GetClientRect(hwnd, &cr);
    const float W = static_cast<float>(std::max<LONG>(cr.right, 1)), H = static_cast<float>(std::max<LONG>(cr.bottom, 1));
    const float a = wide16 ? 16.f / 9.f : 4.f / 3.f;
    float pw = W, ph = H;  // (1: stretched)
    if (scale == 0) pw = std::min(W, H * a), ph = pw / a;
    else if (scale == 2) pw = std::max(W, H * a), ph = pw / a;
    // the beam (see above): tearing full screen only. (Tried in a window too, 2026-12-14: it held nearly every
    // round there, lines ~13 ms old instead of ~1, and the blocks Wade sees in a window stayed. Why they happen in a
    // window is not known yet.)
    bool hold = false;
    if (fullscreen && !vsync && tearing && beam.ok && acc_hi > acc_lo && th > 0 && mon_h > 0) {
      double f;
      if (beam.where(f)) {
        const auto now = clk::now();
        // a new scan (the blank, back nearer the top, or long enough since the last look for one to have begun):
        // everything held goes up now, unchecked. (Checking it first held it again: the held lines start near the
        // top, where the new scan is, so it waited out scan after scan until a look happened to land in the blank,
        // and with no lines coming in the camera's own blank, that could take half a second.)
        const bool new_scan = f < 0 || f < beam_last || now - beam_seen > std::chrono::milliseconds(12);
        beam_last = f;
        beam_seen = now;
        if (new_scan) {
          conceded = false;
        } else if (!conceded) {
          // the first new line's place down the screen, against where the scan will be when the present is up
          // (~1.2 ms on: the drawing and the flip)
          // (as a share of the screen's height: the window's place on it counts)
          POINT org{0, 0};
          ClientToScreen(hwnd, &org);
          const double top = (org.y - mon_top + (H - ph) / 2 + static_cast<double>(acc_lo) * ph / th) / mon_h;
          if (top < f + 0.0012 * hz) conceded = true;
        }
        // never more than about a refresh without a present, whatever the scan seems to say
        hold = conceded && !redraw && now - last_present < std::chrono::microseconds(static_cast<int64_t>(1.1e6 / hz));
        if (hold) held++;
      }
    }
    // A window, tearing: the compositor takes the window's newest present once a refresh (Wade's Iris Xe: the beam
    // above made no difference there, so it is composed), at a moment that wobbles by a ms or two. With a present
    // every few lines, each refresh caught the seam a block or two up or down from the last: blocks that came and
    // went where the new lines met the old, rolling down the picture. Now one present a refresh, ~3 ms before the
    // scan reaches the bottom, so the compositor always takes the same moment's picture: one steady seam. Delay as
    // before (the compositor never took more than one a refresh), give or take that 3 ms.
    wake_set = false;
    if (!fullscreen && !vsync && tearing && beam.ok && acc_hi > acc_lo && th > 0 && !redraw) {
      double f;
      if (beam.where(f)) {
        const auto now = clk::now();
        const double per = 1 / hz;
        const double to_blank = f < 0 ? 0 : (1 - f) * per * 0.95;  // (the visible part, ~95 % of a refresh)
        const auto due = now + std::chrono::microseconds(static_cast<int64_t>((to_blank - 0.003) * 1e6));
        const bool already = last_present > due - std::chrono::milliseconds(4);  // (this refresh's present is up)
        const bool overdue = now - last_present > std::chrono::microseconds(static_cast<int64_t>(1.1e6 / hz));
        if ((now < due || already) && !overdue) {
          hold = true;
          held++;
          wake_at = now < due ? due : now + std::chrono::microseconds(static_cast<int64_t>(per * 0.5e6));
          wake_set = true;
        }
      }
    }
    if (rtv && !hold && (redraw || acc_hi > acc_lo)) {
      const int up_lo = acc_hi > acc_lo ? acc_lo : 0, up_hi = acc_hi > acc_lo ? acc_hi : 0;  // (since the last present)
      acc_lo = 1 << 30, acc_hi = 0;
      const float black[4] = {0, 0, 0, 1};
      ctx->OMSetRenderTargets(1, &rtv, nullptr);
      ctx->ClearRenderTargetView(rtv, black);
      const bool hq = hq_on && ps_hq && ps_copy && scissor;
      if (!hq && big) release(big_rtv), release(big_srv), release(big), bw = bh = 0;  // switched off: its memory back
      if (srv && hq) {
        // whole pixels, so the copy is pixel for pixel
        const int vw = std::max(1, static_cast<int>(pw + 0.5f)), vh = std::max(1, static_cast<int>(ph + 0.5f));
        const int vx = static_cast<int>((W - vw) / 2), vy = static_cast<int>((H - vh) / 2);
        if (vw != bw || vh != bh || !big) {
          release(big_rtv), release(big_srv), release(big);
          D3D11_TEXTURE2D_DESC td{};
          td.Width = vw;
          td.Height = vh;
          td.MipLevels = td.ArraySize = 1;
          td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
          td.SampleDesc.Count = 1;
          td.Usage = D3D11_USAGE_DEFAULT;
          td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
          if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &big))) {
            dev->CreateShaderResourceView(big, nullptr, &big_srv);
            dev->CreateRenderTargetView(big, nullptr, &big_rtv);
          }
          bw = vw, bh = vh;
          big_stale = true;
        }
        if (big_srv && big_rtv) {
          ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
          ctx->IASetInputLayout(nullptr);
          ctx->VSSetShader(vs, nullptr, 0);
          ctx->PSSetSamplers(0, 1, &smp);
          // the band of the scaled picture the new rows reach (the filter reads 2 rows either side)
          int y0 = 0, y1 = 0;
          if (big_stale) y0 = 0, y1 = vh;
          else if (up_hi > up_lo && th > 0)
            y0 = std::max(0, static_cast<int>(static_cast<double>(up_lo - 3) * vh / th)),
            y1 = std::min(vh, static_cast<int>(static_cast<double>(up_hi + 3) * vh / th) + 1);
          if (y1 > y0) {
            ID3D11ShaderResourceView *none = nullptr;
            ctx->PSSetShaderResources(0, 1, &none);  // (big may still be bound from the last copy)
            ctx->OMSetRenderTargets(1, &big_rtv, nullptr);
            const D3D11_VIEWPORT bvp{0, 0, static_cast<float>(vw), static_cast<float>(vh), 0, 1};
            const D3D11_RECT sr{0, y0, vw, y1};
            ctx->RSSetViewports(1, &bvp);
            ctx->RSSetState(scissor);
            ctx->RSSetScissorRects(1, &sr);
            ctx->PSSetShader(ps_hq, nullptr, 0);
            ctx->PSSetShaderResources(0, 1, &srv);
            ctx->Draw(3, 0);
            ctx->RSSetState(nullptr);
            big_stale = false;
          }
          ctx->OMSetRenderTargets(1, &rtv, nullptr);
          const D3D11_VIEWPORT vp{static_cast<float>(vx), static_cast<float>(vy), static_cast<float>(vw), static_cast<float>(vh), 0, 1};
          ctx->RSSetViewports(1, &vp);
          ctx->PSSetShader(ps_copy, nullptr, 0);
          ctx->PSSetShaderResources(0, 1, &big_srv);
          ctx->Draw(3, 0);
        }
      } else if (srv) {
        big_stale = true;
        const D3D11_VIEWPORT vp{(W - pw) / 2, (H - ph) / 2, pw, ph, 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->PSSetSamplers(0, 1, &smp);
        ctx->Draw(3, 0);
      }
      // the record button, top right: while the mouse moves, and as a red dot while recording
      win.btn = RECT{};
      if (show_btn && ps_idle && ps_rec) {
        const int s = btn_size(cr.bottom), m = s / 2;
        win.btn = RECT{cr.right - m - s, m, cr.right - m, m + s};
        const D3D11_VIEWPORT vp{static_cast<float>(win.btn.left), static_cast<float>(win.btn.top), static_cast<float>(s), static_cast<float>(s), 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(rec ? ps_rec : ps_idle, nullptr, 0);
        ctx->Draw(3, 0);
      }
      const HRESULT hr = vsync ? sc->Present(1, 0) : sc->Present(0, tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
      if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        fail("the graphics device was lost: open low latency again");
        break;
      }
      presents++;
      have_slot = false;
      last_present = clk::now();
      if (pend_old > 0) {
        const double age = std::chrono::duration<double>(clk::now().time_since_epoch()).count() - pend_old;
        age_sum += age;
        age_max = std::max(age_max, age);
        age_n++;
      }
      pend_old = 0;
    }

    // once a second: the numbers for the UI
    const auto now = clk::now();
    const double dt = std::chrono::duration<double>(now - t0).count();
    if (dt >= 1.0) {
      std::lock_guard<std::mutex> l(_m);
      _st.tearing = tearing;
      _st.direct = fullscreen;
      _st.vsync = vsync;
      hz = screen_hz(hwnd);
      _st.hz = static_cast<float>(hz);
      _st.presents_s = static_cast<float>(presents / dt);
      _st.lines_s = static_cast<float>((_lines - lines0) / dt);
      _st.age_ms = age_n ? static_cast<float>(age_sum / age_n * 1e3) : 0.f;
      _st.age_max_ms = static_cast<float>(age_max * 1e3);
      if (++stat_n % 30 == 0) {  // for the log: how hard the window is working (full screen with tearing presents
                                 // as often as lines come in, which the graphics chip shares the laptop's power for)
        char how[64];
        std::snprintf(how, sizeof(how), "%s, screen %.2f Hz", vsync ? "no tearing" : "tearing allowed", hz);
        char bm[64] = "";
        if (!vsync)
          std::snprintf(bm, sizeof(bm), beam.ok ? ", held for the next scan %llu times" : ", the scan position unknown",
                        static_cast<unsigned long long>(held));
        KP_LOGI("low latency window: %.0f presents/s, %s, %s, pictures %.1f ms old on average (at most %.1f ms)%s",
                _st.presents_s, fullscreen ? "full screen" : "in a window", how, _st.age_ms, _st.age_max_ms, bm);
      }
      age_sum = age_max = 0;
      age_n = 0;
      held = 0;
      beam.attach(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));  // (moved to another screen)
      find_mon();
      presents = 0;
      lines0 = _lines;
      t0 = now;
    }
  }
  if (!cursor) ShowCursor(TRUE);
  if (ctx) ctx->ClearState();
  release(big_rtv);
  release(big_srv);
  release(big);
  release(scissor);
  release(srv);
  release(tex);
  release(smp);
  release(ps);
  release(ps_hq);
  release(ps_copy);
  release(ps_idle);
  release(ps_rec);
  release(vs);
  release(rtv);
  if (waitable) CloseHandle(waitable);
  release(sc);
  release(ctx);
  release(dev);
  _hwnd = nullptr;
  DestroyWindow(hwnd);
  timeEndPeriod(1);
  if (win.closed || !ok) _slot = 0;  // the user closed it: the UI's button goes back to off
  _fs = false;
  _beat = 0;
  _pok = false;
  _running = false;
  KP_LOGI("low latency window: closed");
}

}  // namespace arx
