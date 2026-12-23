// Stand-in for the game: D3D12, the same 18 worker names and masks, an off-screen window. Exit code 0 = all checks passed.
// Usage: fake_game [normal|unknown|plain]   (plain = no mod next to it, for an FPS baseline)
#include <windows.h>
#include <tlhelp32.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <dinput.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
using Microsoft::WRL::ComPtr;
#define HR(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { printf("FAILED %s %08lX\n", #x, (unsigned long)hr_); return 1; } } while (0)

// Same bytes as the game's frame limit, in read-only memory. One byte of padding gives the number the game's alignment.
extern "C" __declspec(dllexport) alignas(4) const volatile unsigned char fake_limit_code[16] = {
    0xcc, 0xc7, 0x43, 0x1c, 0x89, 0x88, 0x88, 0x3c, 0xeb, 0x6d, 0x89, 0x73, 0x18};
LONG LimitBits() { return *reinterpret_cast<const volatile LONG*>(fake_limit_code + 4); }
LONG Bits(float f) { LONG l; memcpy(&l, &f, 4); return l; }
int g_failures = 0;
void Check(bool ok, const char* what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); g_failures += !ok; }

struct Start { int index; DWORD_PTR mask; HANDLE ready; };
DWORD WINAPI Worker(void* p) {
    auto s = *static_cast<Start*>(p);
    SetThreadDescription(GetCurrentThread(), (L"EzWorkPool_HIGHEST_" + std::to_wstring(s.index)).c_str());
    SetThreadAffinityMask(GetCurrentThread(), s.mask);
    SetEvent(s.ready);
    Sleep(INFINITE);
    return 0;
}
void PressHotkey(int id) { // posted to the mod's thread, so the real keyboard is never touched
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 e{};
    e.dwSize = sizeof e;
    for (BOOL ok = Thread32First(snap, &e); ok; ok = Thread32Next(snap, &e)) {
        if (e.th32OwnerProcessID != GetCurrentProcessId()) continue;
        HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, e.th32ThreadID);
        PWSTR name = nullptr;
        if (h && SUCCEEDED(GetThreadDescription(h, &name)) && name) {
            if (!wcscmp(name, L"CoreUnpin")) PostThreadMessageW(e.th32ThreadID, WM_HOTKEY, id, 0);
            LocalFree(name);
        }
        if (h) CloseHandle(h);
    }
    CloseHandle(snap);
}

constexpr UINT W = 640, H = 360, kPitch = 2560; // 640 * 4, already 256-aligned
struct Renderer {
    ComPtr<ID3D12Device> device; ComPtr<ID3D12CommandQueue> queue; ComPtr<IDXGISwapChain3> chain;
    ComPtr<ID3D12CommandAllocator> allocator; ComPtr<ID3D12GraphicsCommandList> list; ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12DescriptorHeap> rtv; ComPtr<ID3D12Resource> readback; UINT64 value = 0;
    void Idle() { queue->Signal(fence.Get(), ++value); fence->SetEventOnCompletion(value, nullptr); }
    void Submit() { list->Close(); ID3D12CommandList* l[] = {list.Get()}; queue->ExecuteCommandLists(1, l); Idle(); }
    void Move(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        D3D12_RESOURCE_BARRIER x{}; x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b}; list->ResourceBarrier(1, &x);
    }
    void Clear() {
        ComPtr<ID3D12Resource> b; chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&b));
        allocator->Reset(); list->Reset(allocator.Get(), nullptr);
        auto h = rtv->GetCPUDescriptorHandleForHeapStart(); device->CreateRenderTargetView(b.Get(), nullptr, h);
        Move(b.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const float blue[4] = {.05f, .1f, .3f, 1}; list->ClearRenderTargetView(h, blue, 0, nullptr);
        const float dark[4] = {.4f, .4f, .4f, 1}, light[4] = {.6f, .6f, .6f, 1}; // an edge at x = 500 for the sharpening check
        const D3D12_RECT left{400, 200, 500, 300}, right{500, 200, 600, 300};
        list->ClearRenderTargetView(h, dark, 1, &left); list->ClearRenderTargetView(h, light, 1, &right);
        Move(b.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT); Submit();
    }
    // Copies the frame just presented (flip-sequential keeps it), saves a BMP and counts bright text pixels.
    std::vector<UINT> last;
    int Red(int x) { return last[250 * W + x] >> 16 & 255; }
    int Shot(const char* file) {
        DXGI_SWAP_CHAIN_DESC1 d; chain->GetDesc1(&d);
        ComPtr<ID3D12Resource> b; chain->GetBuffer((chain->GetCurrentBackBufferIndex() + d.BufferCount - 1) % d.BufferCount, IID_PPV_ARGS(&b));
        allocator->Reset(); list->Reset(allocator.Get(), nullptr);
        Move(b.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION from{}, to{};
        from.pResource = b.Get(); from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.pResource = readback.Get(); to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint.Footprint = {d.Format, W, H, 1, kPitch};
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        Move(b.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT); Submit();
        UINT* px; if (FAILED(readback->Map(0, nullptr, reinterpret_cast<void**>(&px)))) return -1;
        std::vector<UINT> out(W * H); int bright = 0;
        for (UINT i = 0; i < W * H; ++i) {
            UINT v = px[i], r, g, bl;
            if (d.Format == DXGI_FORMAT_R10G10B10A2_UNORM) { r = (v & 1023) >> 2; g = (v >> 10 & 1023) >> 2; bl = (v >> 20 & 1023) >> 2; }
            else { r = v & 255; g = v >> 8 & 255; bl = v >> 16 & 255; }
            bright += r > 200 || g > 200; out[i] = r << 16 | g << 8 | bl;
        }
        readback->Unmap(0, nullptr);
        BITMAPFILEHEADER fh{0x4d42, DWORD(54 + W * H * 4), 0, 0, 54}; BITMAPINFOHEADER ih{40, LONG(W), -LONG(H), 1, 32, 0, 0, 0, 0, 0, 0};
        if (FILE* f = fopen(file, "wb")) { fwrite(&fh, 14, 1, f); fwrite(&ih, 40, 1, f); fwrite(out.data(), 4, out.size(), f); fclose(f); }
        last = out;
        return bright;
    }
};

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string mode = argc > 1 ? argv[1] : "normal";
    const bool mod = mode != "plain", unknown = mode == "unknown";
    DeleteFileA("core_unpin.ini"); // start from defaults
    ComPtr<IDirectInput8W> input;
    Check(SUCCEEDED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W, &input, nullptr)) && input, "DirectInput works");

    DWORD_PTR process, system;
    GetProcessAffinityMask(GetCurrentProcess(), &process, &system);
    const bool eight = system == 0xff;
    DWORD_PTR masks[18] = {1, 3, 5, 9, 1, 1, 1, 255, 255, 255, 1, 1, 1, 1, 13, 1, 1, 1};
    if (unknown) masks[10] = 255;
    static HANDLE threads[18];
    for (int i = 0; i < 18; ++i) {
        masks[i] &= system;
        Start s{i % 6, masks[i], CreateEventW(nullptr, FALSE, FALSE, nullptr)};
        threads[i] = CreateThread(nullptr, 0, Worker, &s, 0, nullptr);
        WaitForSingleObject(s.ready, INFINITE);
        Sleep(20);
    }
    auto fixed = [&](bool on) { // every one of the 18 masks must be exactly as expected
        for (int i = 0; i < 18; ++i) {
            GROUP_AFFINITY a{};
            GetThreadGroupAffinity(threads[i], &a);
            if (a.Mask != (on && (i == 6 || i == 10 || i == 11) ? 0xff : masks[i])) return false;
        }
        return true;
    };

    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"fake_game";
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"fake_game", L"fake_game", WS_POPUP, -4000, -4000, W, H, nullptr, nullptr, nullptr, nullptr);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    Renderer r;
    ComPtr<IDXGIFactory4> factory;
    HR(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    HR(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&r.device)));
    D3D12_COMMAND_QUEUE_DESC qd{};
    HR(r.device->CreateCommandQueue(&qd, IID_PPV_ARGS(&r.queue)));
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = W; sd.Height = H; sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.BufferCount = 3; sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    ComPtr<IDXGISwapChain1> chain1;
    HR(factory->CreateSwapChainForHwnd(r.queue.Get(), window, &sd, nullptr, nullptr, &chain1));
    HR(chain1.As(&r.chain));
    HR(r.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&r.allocator)));
    HR(r.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, r.allocator.Get(), nullptr, IID_PPV_ARGS(&r.list)));
    HR(r.list->Close());
    HR(r.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&r.fence)));
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    HR(r.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&r.rtv)));
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = kPitch * H; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
    rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    HR(r.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r.readback)));

    LARGE_INTEGER freq, begin, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&begin);
    auto time = [&] { QueryPerformanceCounter(&now); return double(now.QuadPart - begin.QuadPart) / freq.QuadPart; };
    const bool expect = mod && !unknown && eight;
    int step = 0;
    long frames = 0;
    for (double t; (t = time()) < 12; ++frames) {
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
        r.Clear();
        DXGI_PRESENT_PARAMETERS pp{};
        HR(frames & 1 ? r.chain->Present(0, 0) : r.chain->Present1(0, 0, &pp)); // both paths, alternating
        if (step == 0 && t > 4) { Check(fixed(expect), "masks after start"); Check((r.Shot("1_start.bmp") > 200) == mod, "counter drawn in the frame"); Check(r.Red(500) == r.Red(550), "no sharpening by default"); PressHotkey(1);
            Check(LimitBits() == 0x3c888889, "FPS limit untouched by default");
            if (unknown) { // another mod changed the limit first
                DWORD old;
                VirtualProtect(const_cast<unsigned char*>(fake_limit_code), 16, PAGE_READWRITE, &old);
                *reinterpret_cast<LONG*>(const_cast<unsigned char*>(fake_limit_code) + 4) = Bits(1.0f / 30);
                VirtualProtect(const_cast<unsigned char*>(fake_limit_code), 16, old, &old);
            }
            PressHotkey(6); ++step; }
        else if (step == 1 && t > 5) { Check(fixed(false), "Ctrl+F9 restores the masks"); r.Shot("2_off.bmp"); PressHotkey(1); PressHotkey(2); ++step; }
        else if (step == 2 && t > 6) { Check(fixed(expect), "Ctrl+F9 applies them again"); Check(r.Shot("3_hidden.bmp") == 0, "Ctrl+F10 hides the counter"); PressHotkey(2);
            Check(LimitBits() == (unknown ? Bits(1.0f / 30) : mod ? Bits(1.0f / 75) : 0x3c888889), unknown ? "a limit set by another mod is left alone" : "Ctrl+F6 raises the FPS limit");
            Check(!mod || unknown || GetPrivateProfileIntA("CoreUnpin", "FpsLimit", -1, ".\\core_unpin.ini") == 75, "FPS limit is saved");
            for (int i = 0; i < 6; ++i) PressHotkey(6);
            ++step; }
        else if (step == 3 && t > 7) { Check(LimitBits() == (unknown ? Bits(1.0f / 30) : 0x3c888889), "FPS limit cycles back to the original number"); r.Idle(); HR(r.chain->ResizeBuffers(3, W, H, DXGI_FORMAT_R10G10B10A2_UNORM, 0)); puts("ok   ResizeBuffers to 10-bit"); Sleep(150); ++step; }
        else if (step == 4 && t > 9) { Check((r.Shot("4_10bit_spike.bmp") > 200) == mod, "counter survives a format change"); PressHotkey(3); for (int i = 0; i < 12; ++i) PressHotkey(5); ++step; }
        else if (step == 5 && t > 10) {
            r.Shot("5_menu_sharp.bmp");
            printf("     edge %d|%d, flat %d|%d\n", r.Red(499), r.Red(500), r.Red(450), r.Red(550));
            Check(!mod || (r.Red(500) > r.Red(550) + 15 && r.Red(499) < r.Red(450) - 15), "sharpening raises edge contrast");
            Check(std::abs(r.Red(550) - 153) <= 1 && std::abs(r.Red(450) - 102) <= 1, "flat areas keep their colour");
            Check(!mod || GetPrivateProfileIntA("CoreUnpin", "Sharpness", -1, ".\\core_unpin.ini") == 100, "sharpness is saved and stops at 100");
            for (int i = 0; i < 12; ++i) PressHotkey(4);
            ++step;
        }
        else if (step == 6 && t > 11) { r.Shot("6_menu.bmp"); Check(r.Red(500) == r.Red(550), "sharpening turns off"); ++step; }
        const double left = t + .02 - time();
        if (left > 0) Sleep(DWORD(left * 1000));
    }
    Check(step == 7, "all steps ran");
    printf("%.1f FPS, %d logical processors, %d failure(s)\n", frames / time(), eight ? 8 : -1, g_failures);
    return g_failures ? 1 : 0;
}
