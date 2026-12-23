// CoreUnpin: dinput8.dll proxy for Elden Ring, on Windows and on Linux through Proton/Wine.
// Lets three HIGHEST job workers leave logical CPU 0. Draws an FPS counter, a menu and optional FSR 1 sharpening
// inside the game's own frame.
// It changes thread affinity and hooks DXGI method tables. The game's own code is only touched by the FPS limit option,
// which is off by default and replaces one number in memory.
#include <windows.h>
#include <tlhelp32.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>
#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "iosevka.h"
#include "rcas.h"

using Microsoft::WRL::ComPtr;

namespace {
HMODULE g_self;
std::atomic<const char*> g_status{"FIX ..."};
std::atomic<bool> g_visible{true}, g_menu{false}, g_canSharpen{false};
std::atomic<int> g_sharpness{0}; // percent, 0 = off
std::atomic<int> g_fpsLimit{60}; // 60 = the game's own limit, 0 = option unavailable

std::wstring Beside(const wchar_t* name) { // files live next to the DLL
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(g_self, path, MAX_PATH);
    std::wstring file(path);
    return file.substr(0, file.find_last_of(L"\\/") + 1) + name;
}
void Log(const std::string& text) {
    HANDLE h = CreateFileW(Beside(L"core_unpin.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    char stamp[64];
    snprintf(stamp, sizeof stamp, "%04d-%02d-%02d %02d:%02d:%02d.%03d PID %lu ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             t.wSecond, t.wMilliseconds, GetCurrentProcessId());
    std::string line = stamp + text + "\r\n";
    DWORD written;
    WriteFile(h, line.data(), DWORD(line.size()), &written, nullptr);
    CloseHandle(h);
}

bool IsSupportedGame() {
#ifdef TESTING
    return true;
#else
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring name(path);
    if (_wcsicmp(name.substr(name.find_last_of(L"\\/") + 1).c_str(), L"eldenring.exe")) return false;
    auto* base = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    return nt->FileHeader.TimeDateStamp == 0x6aabf7e7 && nt->OptionalHeader.CheckSum == 0x52f834f; // 2.7.2.0
#endif
}

// ---------------------------------------------------------------- affinity fix
constexpr DWORD_PTR kPinned = 1, kFree = 0xff;

struct Worker { DWORD tid; ULONGLONG created; int index; DWORD_PTR mask; };
HANDLE g_target[3]{};

DWORD_PTR MaskOf(HANDLE h) {
    GROUP_AFFINITY a{};
    return GetThreadGroupAffinity(h, &a) && !a.Group ? a.Mask : 0;
}
bool Swap(HANDLE h, DWORD_PTR from, DWORD_PTR to) {
    return MaskOf(h) == from && SetThreadAffinityMask(h, to) == from && MaskOf(h) == to;
}
bool SwapAll(DWORD_PTR from, DWORD_PTR to) {
    for (int i = 0; i < 3; ++i)
        if (!Swap(g_target[i], from, to)) {
            while (i--) Swap(g_target[i], to, from);
            return false;
        }
    return true;
}

// The game creates three HIGHEST pools of six threads with the same names. Only the creation order and
// the exact masks tell them apart, so anything but the known 8-logical-processor layout is left alone.
bool FindWorkers() {
    DWORD_PTR process = 0, system = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &process, &system) || process != kFree) return false;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    std::vector<Worker> w;
    THREADENTRY32 e{};
    e.dwSize = sizeof e;
    for (BOOL ok = Thread32First(snapshot, &e); ok; ok = Thread32Next(snapshot, &e)) {
        if (e.th32OwnerProcessID != GetCurrentProcessId()) continue;
        HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, e.th32ThreadID);
        if (!h) continue;
        PWSTR text = nullptr;
        FILETIME c, x, k, u;
        if (SUCCEEDED(GetThreadDescription(h, &text)) && text) {
            std::wstring name(text);
            LocalFree(text);
            if (name.size() == 20 && !name.compare(0, 19, L"EzWorkPool_HIGHEST_") && name[19] >= L'0' && name[19] <= L'5' &&
                GetThreadTimes(h, &c, &x, &k, &u))
                w.push_back({e.th32ThreadID, (ULONGLONG(c.dwHighDateTime) << 32) | c.dwLowDateTime, name[19] - L'0', MaskOf(h)});
        }
        CloseHandle(h);
    }
    CloseHandle(snapshot);
    if (w.size() != 18) return false;
    std::sort(w.begin(), w.end(), [](const Worker& a, const Worker& b) { return a.created < b.created; });
    for (int i = 1; i < 18; ++i)
        if (w[i].created == w[i - 1].created) return false;

    constexpr DWORD_PTR layout[3][6] = {{1, 3, 5, 9, 1, 1}, {1, 0xff, 0xff, 0xff, 1, 1}, {1, 1, 0xd, 1, 1, 1}};
    int pool[3] = {-1, -1, -1};
    for (int g = 0; g < 3; ++g)
        for (int p = 0; p < 3; ++p) {
            bool same = true;
            for (int i = 0; i < 6; ++i) same = same && w[g * 6 + i].index == i && w[g * 6 + i].mask == layout[p][i];
            if (same) pool[p] = g;
        }
    if (pool[0] < 0 || pool[1] < 0 || pool[2] < 0) return false;

    constexpr int pinned[3] = {0, 4, 5};
    for (int i = 0; i < 3; ++i)
        g_target[i] = OpenThread(THREAD_QUERY_LIMITED_INFORMATION | THREAD_QUERY_INFORMATION | THREAD_SET_INFORMATION, FALSE,
                                 w[pool[1] * 6 + pinned[i]].tid);
    if (g_target[0] && g_target[1] && g_target[2]) return true;
    for (auto& h : g_target) {
        if (h) CloseHandle(h);
        h = nullptr;
    }
    return false;
}

// ---------------------------------------------------------------- FPS limit
// The game stores its target frame time with "mov dword ptr [rbx+1Ch], 1/60". Only that number is replaced.
constexpr int kLimits[] = {60, 75, 90, 120, 144, 165, 240};

BYTE* LimitCode() {
#ifdef TESTING
    auto* fake = reinterpret_cast<BYTE*>(GetProcAddress(GetModuleHandleW(nullptr), "fake_limit_code"));
    return fake ? fake + 1 : nullptr;
#else
    return reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr)) + 0xe860ad;
#endif
}
bool SetFpsLimit(int fps) {
    static bool known = false;
    static LONG current = 0x3c888889; // 1/60 as the game wrote it
    constexpr BYTE original[] = {0xc7, 0x43, 0x1c, 0x89, 0x88, 0x88, 0x3c, 0xeb, 0x6d, 0x89, 0x73, 0x18};
    BYTE* code = LimitCode();
    if (!code || (!known && std::memcmp(code, original, sizeof original))) return false;
    known = true;
    auto* number = reinterpret_cast<volatile LONG*>(code + 3); // 4-byte aligned, so the swap is atomic for the game
    LONG wanted = 0x3c888889;
    const float seconds = 1.0f / fps;
    if (fps != 60) std::memcpy(&wanted, &seconds, sizeof wanted);
    if (*number != current) return false; // another mod owns it
    if (wanted == current) return true;
    DWORD protection, unused;
    if (!VirtualProtect(code + 3, 4, PAGE_EXECUTE_READWRITE, &protection)) return false;
    const bool ok = InterlockedCompareExchange(number, wanted, current) == current;
    VirtualProtect(code + 3, 4, protection, &unused);
    FlushInstructionCache(GetCurrentProcess(), code, sizeof original);
    if (ok) current = wanted;
    return ok;
}

// ---------------------------------------------------------------- overlay (game's present thread only)
// The swap chain carries its own queue, so the overlay always submits where the game presents.
constexpr GUID kQueueId = {0x5b0f6c1e, 0x3a52, 0x4c1b, {0x9d, 0x0e, 0x61, 0x2f, 0x8c, 0x47, 0xa3, 0xd1}};
constexpr unsigned kHistory = 8192, kSlots = 8, kDescriptors = 32;

float g_frames[kHistory];
unsigned g_count = 0;

struct Overlay {
    bool failed = false, imgui = false;
    float scale = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12DescriptorHeap> rtv, srv;
    ComPtr<ID3D12CommandAllocator> allocator[kSlots];
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    UINT64 slotFence[kSlots]{}, submitted = 0;
    std::vector<UINT> freeSrv;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> sharpen;
    ComPtr<ID3D12Resource> copy;
    D3D12_CPU_DESCRIPTOR_HANDLE copyCpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE copyGpu{};
};
Overlay& O() { static auto* o = new Overlay; return *o; } // never destroyed: the game may still present during exit

void AllocSrv(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    auto& o = O();
    IM_ASSERT(!o.freeSrv.empty());
    UINT offset = o.freeSrv.back() * o.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    o.freeSrv.pop_back();
    *cpu = o.srv->GetCPUDescriptorHandleForHeapStart();
    *gpu = o.srv->GetGPUDescriptorHandleForHeapStart();
    cpu->ptr += offset;
    gpu->ptr += offset;
}
void FreeSrv(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
    auto& o = O();
    o.freeSrv.push_back(UINT((cpu.ptr - o.srv->GetCPUDescriptorHandleForHeapStart().ptr) /
                             o.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)));
}

void WaitForGpu() {
    auto& o = O();
    if (o.fence->GetCompletedValue() < o.submitted) o.fence->SetEventOnCompletion(o.submitted, nullptr);
}

bool SetupSharpen(DXGI_FORMAT format) {
    // RCAS needs 0..1 perceptual colour, so floating-point HDR back buffers are left alone.
    if (format != DXGI_FORMAT_R8G8B8A8_UNORM && format != DXGI_FORMAT_B8G8R8A8_UNORM && format != DXGI_FORMAT_R10G10B10A2_UNORM) return false;
    auto& o = O();
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &range};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0, 0, 1};
    params[0].ShaderVisibility = params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rs{2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob, vs, ps;
    if (FAILED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr)) ||
        FAILED(o.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&o.root))) ||
        FAILED(D3DCompile(kRcasHlsl, sizeof kRcasHlsl - 1, nullptr, nullptr, nullptr, "VS", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs, nullptr)) ||
        FAILED(D3DCompile(kRcasHlsl, sizeof kRcasHlsl - 1, nullptr, nullptr, nullptr, "PS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps, nullptr)))
        return false;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = o.root.Get();
    d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = format;
    d.SampleDesc.Count = 1;
    AllocSrv(nullptr, &o.copyCpu, &o.copyGpu);
    return SUCCEEDED(o.device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&o.sharpen)));
}

// Runs once, and again if the game changes queue or back buffer format (HDR toggle).
bool Setup(ID3D12CommandQueue* queue, DXGI_FORMAT format) {
    auto& o = O();
    if (o.imgui) {
        WaitForGpu();
        ImGui_ImplDX12_Shutdown();
        ImGui::DestroyContext();
        o = Overlay{};
    }
    o.queue = queue;
    o.format = format;
    D3D12_DESCRIPTOR_HEAP_DESC rtv{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    D3D12_DESCRIPTOR_HEAP_DESC srv{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kDescriptors, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(queue->GetDevice(IID_PPV_ARGS(&o.device))) || FAILED(o.device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&o.rtv))) ||
        FAILED(o.device->CreateDescriptorHeap(&srv, IID_PPV_ARGS(&o.srv))) ||
        FAILED(o.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&o.fence))))
        return false;
    for (auto& a : o.allocator)
        if (FAILED(o.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) return false;
    if (FAILED(o.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, o.allocator[0].Get(), nullptr, IID_PPV_ARGS(&o.list))) ||
        FAILED(o.list->Close()))
        return false;
    for (UINT i = kDescriptors; i--;) o.freeSrv.push_back(i);

    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImFontConfig font;
    font.FontDataOwnedByAtlas = false;
    ImGui::GetIO().Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(kIosevka), sizeof kIosevka, 0, &font);
    ImGui_ImplDX12_InitInfo info;
    info.Device = o.device.Get();
    info.CommandQueue = queue;
    info.NumFramesInFlight = kSlots;
    info.RTVFormat = format;
    info.SrvDescriptorHeap = o.srv.Get();
    info.SrvDescriptorAllocFn = AllocSrv;
    info.SrvDescriptorFreeFn = FreeSrv;
    if (!(o.imgui = ImGui_ImplDX12_Init(&info))) return false;
    g_canSharpen = SetupSharpen(format);
    if (!g_canSharpen) Log("Sharpening unavailable for this back buffer format or device");
    return true;
}

// The back buffer cannot be read while it is written, so the frame is copied first. Leaves it as a render target.
void Sharpen(ID3D12Resource* buffer, const D3D12_RESOURCE_DESC& desc, float amount) {
    auto& o = O();
    auto* list = o.list.Get();
    D3D12_RESOURCE_BARRIER b[2]{};
    b[0].Transition = {buffer, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE};
    b[1].Transition = {o.copy.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST};
    list->ResourceBarrier(2, b);
    list->CopyResource(o.copy.Get(), buffer);
    b[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    std::swap(b[1].Transition.StateBefore, b[1].Transition.StateAfter);
    list->ResourceBarrier(2, b);
    const D3D12_VIEWPORT viewport{0, 0, float(desc.Width), float(desc.Height), 0, 1};
    const D3D12_RECT scissor{0, 0, LONG(desc.Width), LONG(desc.Height)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->SetGraphicsRootSignature(o.root.Get());
    list->SetPipelineState(o.sharpen.Get());
    list->SetGraphicsRootDescriptorTable(0, o.copyGpu);
    list->SetGraphicsRoot32BitConstants(1, 1, &amount, 0);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
}
bool EnsureCopy(const D3D12_RESOURCE_DESC& frame) {
    auto& o = O();
    if (o.copy && o.copy->GetDesc().Width == frame.Width && o.copy->GetDesc().Height == frame.Height) return true;
    WaitForGpu();
    o.copy.Reset();
    D3D12_RESOURCE_DESC d = frame;
    d.Flags = D3D12_RESOURCE_FLAG_NONE;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (FAILED(o.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&o.copy))))
        return false;
    o.device->CreateShaderResourceView(o.copy.Get(), nullptr, o.copyCpu);
    return true;
}

void BuildText(UINT width, UINT height) {
    static double fps, ms, worst;
    static ULONGLONG next;
    if (GetTickCount64() >= next) { // four updates per second keep the digits readable
        next = GetTickCount64() + 250;
        double total = 0, second = 0;
        int n = 0;
        worst = 0;
        for (unsigned i = 0; i < std::min(g_count, kHistory) && total < 10000; ++i) {
            double f = g_frames[(g_count - 1 - i) % kHistory];
            if (second < 1000) { second += f; ++n; }
            total += f;
            worst = std::max(worst, f);
        }
        ms = n ? second / n : 0;
        fps = ms > 0 ? 1000 / ms : 0;
    }
    auto& o = O();
    const float scale = std::max(1.0f, height / 1080.0f), sizes[2] = {40 * scale, 20 * scale};
    ImGui::GetIO().DisplaySize = {float(width), float(height)};
    ImGui_ImplDX12_NewFrame();
    ImGui::NewFrame();
    if (scale != o.scale) { // bake every glyph now: a new one later would upload a texture and stall the game
        o.scale = scale;
        for (float size : sizes) {
            ImGui::PushFont(nullptr, size);
            for (ImWchar c = 32; c < 127; ++c) ImGui::GetFontBaked()->FindGlyph(c);
            ImGui::PopFont();
        }
    }
    constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
                           ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing;
    if (g_menu) { // keyboard only: a mouse menu would also turn the game camera
        ImGui::SetNextWindowPos({12 * scale, 100 * scale});
        ImGui::SetNextWindowBgAlpha(.85f);
        ImGui::Begin("Menu", nullptr, flags);
        ImGui::PushFont(nullptr, sizes[1]);
        char sharp[16];
        if (!g_canSharpen) snprintf(sharp, sizeof sharp, "N/A");
        else if (!g_sharpness) snprintf(sharp, sizeof sharp, "OFF");
        else snprintf(sharp, sizeof sharp, "%d%%", g_sharpness.load());
        ImGui::TextUnformatted("CoreUnpin");
        ImGui::Separator();
        ImGui::Text("%-16s %-6s %s", "Affinity fix", g_status.load() + 4, "Ctrl+F9");
        ImGui::Text("%-16s %-6s %s", "FPS counter", g_visible ? "ON" : "OFF", "Ctrl+F10");
        char limit[16];
        if (g_fpsLimit) snprintf(limit, sizeof limit, "%d", g_fpsLimit.load());
        else snprintf(limit, sizeof limit, "N/A");
        ImGui::Text("%-16s %-6s %s", "FPS limit", limit, "Ctrl+F6");
        ImGui::Text("%-16s %-6s %s", "FSR 1 sharpness", sharp, "Ctrl+F7 -  Ctrl+F8 +");
        ImGui::Text("%-16s %-6s %s", "Close menu", "", "Ctrl+F11");
        ImGui::PopFont();
        ImGui::End();
    }
    if (!g_visible) {
        ImGui::Render();
        return;
    }
    ImGui::SetNextWindowPos({12 * scale, 12 * scale});
    ImGui::SetNextWindowBgAlpha(.75f);
    ImGui::Begin("CoreUnpin", nullptr, flags);
    ImVec4 color = fps >= 55 ? ImVec4(.4f, 1, .4f, 1) : fps >= 40 ? ImVec4(1, .85f, .3f, 1) : ImVec4(1, .4f, .4f, 1);
    ImGui::PushFont(nullptr, sizes[0]);
    ImGui::TextColored(color, "%3.0f FPS", fps);
    ImGui::PopFont();
    ImGui::PushFont(nullptr, sizes[1]);
    ImGui::SameLine();
    ImGui::TextUnformatted(g_status);
    ImGui::Text("%.1f ms | worst 10s: %.0f ms", ms, worst);
    ImGui::PopFont();
    ImGui::End();
    ImGui::Render();
}

bool Draw(IDXGISwapChain* chain) {
    auto& o = O();
    ComPtr<ID3D12CommandQueue> queue;
    UINT size = sizeof(void*);
    if (FAILED(chain->GetPrivateData(kQueueId, &size, queue.GetAddressOf())) || !queue) return true; // not a D3D12 chain we saw
    ComPtr<IDXGISwapChain3> chain3;
    ComPtr<ID3D12Resource> buffer; // released before Present, so ResizeBuffers never finds a leftover reference
    if (FAILED(chain->QueryInterface(IID_PPV_ARGS(&chain3))) ||
        FAILED(chain->GetBuffer(chain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&buffer))))
        return false;
    const auto desc = buffer->GetDesc();
    if ((queue != o.queue || desc.Format != o.format) && !Setup(queue.Get(), desc.Format)) return false;

    const bool sharpen = g_canSharpen && g_sharpness > 0;
    const bool text = g_visible || g_menu || !o.scale; // the first frame always uploads the font, so opening the menu never stalls
    if (!sharpen && !text) return true;
    if (sharpen && !EnsureCopy(desc)) return false;
    const unsigned slot = unsigned(o.submitted % kSlots);
    if (o.fence->GetCompletedValue() < o.slotFence[slot]) return true; // GPU far behind: skip rather than wait
    if (text) BuildText(UINT(desc.Width), desc.Height);
    if (FAILED(o.allocator[slot]->Reset()) || FAILED(o.list->Reset(o.allocator[slot].Get(), nullptr))) return false;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {buffer.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
    if (!sharpen) o.list->ResourceBarrier(1, &barrier);
    const auto rtv = o.rtv->GetCPUDescriptorHandleForHeapStart();
    o.device->CreateRenderTargetView(buffer.Get(), nullptr, rtv);
    o.list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[] = {o.srv.Get()};
    o.list->SetDescriptorHeaps(1, heaps);
    if (sharpen) Sharpen(buffer.Get(), desc, g_sharpness / 100.0f);
    if (text) ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), o.list.Get()); // after sharpening, so the text stays clean
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    o.list->ResourceBarrier(1, &barrier);
    if (FAILED(o.list->Close())) return false;
    ID3D12CommandList* lists[] = {o.list.Get()};
    queue->ExecuteCommandLists(1, lists);
    o.slotFence[slot] = ++o.submitted;
    return SUCCEEDED(queue->Signal(o.fence.Get(), o.submitted));
}

void OnPresent(IDXGISwapChain* chain, UINT flags) {
    if (flags & DXGI_PRESENT_TEST) return;
    static LARGE_INTEGER last{}, frequency{};
    LARGE_INTEGER now;
    if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    if (last.QuadPart) g_frames[g_count++ % kHistory] = float((now.QuadPart - last.QuadPart) * 1000.0 / frequency.QuadPart);
    last = now;
    auto& o = O();
    if (o.failed) return;
    if (!Draw(chain)) {
        o.failed = true;
        Log("Overlay failed and is off (counter, menu, sharpening); the affinity fix is unaffected");
    }
}

// ---------------------------------------------------------------- DXGI hooks
using CreateSwapChain_t = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using CreateForHwnd_t = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
using Present_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
CreateSwapChain_t g_createSwapChain;
CreateForHwnd_t g_createForHwnd;
Present_t g_present;
Present1_t g_present1;
thread_local int t_depth = 0; // Present may call Present1 internally

template <class F> bool Hook(void* object, int index, F replacement, F& original) {
    void** slot = *static_cast<void***>(object) + index;
    if (*slot == reinterpret_cast<void*>(replacement)) return true;
    if (original) return false; // a second implementation would need its own original pointer
    DWORD protection, unused;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protection)) return false;
    original = reinterpret_cast<F>(*slot); // published first: another thread may call right after the swap
    InterlockedExchangePointer(slot, reinterpret_cast<void*>(replacement));
    VirtualProtect(slot, sizeof(void*), protection, &unused);
    return true;
}

HRESULT STDMETHODCALLTYPE HookedPresent(IDXGISwapChain* chain, UINT interval, UINT flags) {
    if (!t_depth) OnPresent(chain, flags);
    ++t_depth;
    HRESULT hr = g_present(chain, interval, flags);
    --t_depth;
    return hr;
}
HRESULT STDMETHODCALLTYPE HookedPresent1(IDXGISwapChain1* chain, UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* p) {
    if (!t_depth) OnPresent(chain, flags);
    ++t_depth;
    HRESULT hr = g_present1(chain, interval, flags, p);
    --t_depth;
    return hr;
}
void OnSwapChain(IUnknown* device, IDXGISwapChain* chain) {
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGISwapChain1> chain1;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&queue))) || FAILED(chain->QueryInterface(IID_PPV_ARGS(&chain1)))) return;
    const bool ok = SUCCEEDED(chain->SetPrivateDataInterface(kQueueId, queue.Get())) &&
                    Hook(chain1.Get(), 8, &HookedPresent, g_present) && Hook(chain1.Get(), 22, &HookedPresent1, g_present1);
    Log(ok ? "Overlay attached to the D3D12 swap chain" : "Overlay could not attach to the swap chain");
}
HRESULT STDMETHODCALLTYPE HookedCreateSwapChain(IDXGIFactory* f, IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc, IDXGISwapChain** out) {
    HRESULT hr = g_createSwapChain(f, device, desc, out);
    if (SUCCEEDED(hr) && device && out && *out) OnSwapChain(device, *out);
    return hr;
}
HRESULT STDMETHODCALLTYPE HookedCreateForHwnd(IDXGIFactory2* f, IUnknown* device, HWND window, const DXGI_SWAP_CHAIN_DESC1* desc,
                                              const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* full, IDXGIOutput* output, IDXGISwapChain1** out) {
    HRESULT hr = g_createForHwnd(f, device, window, desc, full, output, out);
    if (SUCCEEDED(hr) && device && out && *out) OnSwapChain(device, *out);
    return hr;
}

// ---------------------------------------------------------------- control thread
DWORD WINAPI Main(void*) {
    if (!IsSupportedGame()) {
        Log("Unsupported executable or game version: inactive");
        return 0;
    }
    SetThreadDescription(GetCurrentThread(), L"CoreUnpin");
    const std::wstring ini = Beside(L"core_unpin.ini");
    g_visible = GetPrivateProfileIntW(L"CoreUnpin", L"Counter", 1, ini.c_str()) != 0;
    g_sharpness = std::clamp(int(GetPrivateProfileIntW(L"CoreUnpin", L"Sharpness", 0, ini.c_str())), 0, 100);
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !Hook(factory.Get(), 10, &HookedCreateSwapChain, g_createSwapChain) ||
        !Hook(factory.Get(), 15, &HookedCreateForHwnd, g_createForHwnd))
        Log("Overlay unavailable: could not hook DXGI");
    factory.Reset();
    enum { kFix = 1, kCounter, kMenu, kLess, kMore, kLimit };
    for (auto [id, key] : {std::pair<int, UINT>{kFix, VK_F9}, {kCounter, VK_F10}, {kMenu, VK_F11}, {kLess, VK_F7}, {kMore, VK_F8}, {kLimit, VK_F6}})
        if (!RegisterHotKey(nullptr, id, MOD_CONTROL | MOD_NOREPEAT, key))
            Log("Ctrl+F" + std::to_string(key - VK_F1 + 1) + " is taken by another program");

    auto applyLimit = [](int fps) {
        const bool ok = SetFpsLimit(fps);
        g_fpsLimit = ok ? fps : 0;
        Log(ok ? "FPS limit " + std::to_string(fps) : "FPS limit unavailable: unexpected bytes in the game's code, nothing changed");
    };
    const int saved = int(GetPrivateProfileIntW(L"CoreUnpin", L"FpsLimit", 60, ini.c_str()));
    applyLimit(std::find(std::begin(kLimits), std::end(kLimits), saved) != std::end(kLimits) ? saved : 60);

    enum { Waiting, Ready, Stopped } state = Waiting;
    bool on = false;
    DWORD_PTR process = 0, system = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &process, &system);
    if (system != kFree) {
        state = Stopped;
        g_status = "FIX N/A";
        Log("Affinity fix inactive: it only knows the thread layout of CPUs with 8 logical processors");
    } else Log("Loaded, waiting for the HIGHEST worker pools");

    const ULONGLONG deadline = GetTickCount64() + 120000;
    for (unsigned tick = 0;; ++tick) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 250, QS_ALLINPUT);
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) {
            if (m.message != WM_HOTKEY) continue;
            if (m.wParam == kMenu) g_menu = !g_menu;
            else if (m.wParam == kCounter) {
                g_visible = !g_visible;
                WritePrivateProfileStringW(L"CoreUnpin", L"Counter", g_visible ? L"1" : L"0", ini.c_str());
            } else if (m.wParam == kLess || m.wParam == kMore) {
                g_sharpness = std::clamp(g_sharpness + (m.wParam == kMore ? 10 : -10), 0, 100);
                WritePrivateProfileStringW(L"CoreUnpin", L"Sharpness", std::to_wstring(g_sharpness).c_str(), ini.c_str());
            } else if (m.wParam == kLimit && g_fpsLimit) {
                auto* next = std::upper_bound(std::begin(kLimits), std::end(kLimits), g_fpsLimit.load());
                applyLimit(next == std::end(kLimits) ? 60 : *next);
                if (g_fpsLimit) WritePrivateProfileStringW(L"CoreUnpin", L"FpsLimit", std::to_wstring(g_fpsLimit).c_str(), ini.c_str());
            } else if (m.wParam == kFix && state == Ready) {
                if (SwapAll(on ? kFree : kPinned, on ? kPinned : kFree)) {
                    on = !on;
                    g_status = on ? "FIX ON" : "FIX OFF";
                    Log(on ? "Affinity fix ON (0x01 -> 0xFF)" : "Affinity fix OFF (0xFF -> 0x01)");
                } else {
                    state = Stopped;
                    g_status = "FIX ERROR";
                    Log("ERROR: unexpected mask while toggling");
                }
            }
        }
        if (state == Waiting && tick % 8 == 0) {
            if (FindWorkers()) {
                on = SwapAll(kPinned, kFree);
                state = on ? Ready : Stopped;
                g_status = on ? "FIX ON" : "FIX ERROR";
                Log(on ? "Affinity fix ON for HIGHEST_0/4/5 (0x01 -> 0xFF)" : "ERROR: could not change the masks");
            } else if (GetTickCount64() > deadline) {
                state = Stopped;
                g_status = "FIX N/A";
                Log("Affinity fix inactive: known worker layout not found in 120 s");
            }
        } else if (state == Ready && tick % 4 == 0) {
            for (auto h : g_target)
                if (MaskOf(h) != (on ? kFree : kPinned)) {
                    for (auto t : g_target) Swap(t, kFree, kPinned);
                    on = false;
                    state = Stopped;
                    g_status = "FIX ERROR";
                    Log("Masks were changed by something else: fix undone");
                    break;
                }
        }
    }
}
}

// The game imports only this function. The real DLL is loaded on first use, never inside DllMain.
extern "C" __declspec(dllexport) HRESULT WINAPI DirectInput8Create(HINSTANCE instance, DWORD version, REFIID iid, LPVOID* out, LPUNKNOWN outer) {
    using Create_t = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    static const Create_t real = [] {
        wchar_t path[MAX_PATH]{};
        const UINT n = GetSystemDirectoryW(path, MAX_PATH);
        HMODULE dll = n && n < MAX_PATH - 13 ? LoadLibraryW((std::wstring(path) + L"\\dinput8.dll").c_str()) : nullptr;
        auto f = dll && dll != g_self ? reinterpret_cast<Create_t>(reinterpret_cast<void*>(GetProcAddress(dll, "DirectInput8Create"))) : nullptr;
        if (!f) Log("ERROR: the system dinput8.dll could not be loaded");
        return f;
    }();
    return real ? real(instance, version, iid, out, outer) : E_FAIL;
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = self;
        if (HANDLE h = CreateThread(nullptr, 0, Main, nullptr, 0, nullptr)) CloseHandle(h);
    }
    return TRUE;
}
