// The terminal's side of the Vulkan switch (SwitchDisplay.hpp).

#include "bridges/gx/switch/SwitchDisplay.hpp"

#include "wxl/host/capture/NativePass.hpp"
#include "wxl/host/protocol/Protocol.gen.hpp"
#include "wxl/host/terminal/TerminalLink.hpp"
#include "wxl/host/transport/Atomic.hpp"

#include <d3d11_1.h>
#include <d3d11_4.h>
#include <dxgi1_5.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <format>

namespace gm = wxl::host::protocol::gxsession;

namespace wxl::host::terminal::gx::sw
{
    namespace
    {
        constexpr uint32_t    kReplyTimeoutMs   = 15000;  ///< the engine's answer (its probe may still run: 0.1 to 0.3 s)
        constexpr uint32_t    kFrameTimeoutMs   = 10000;  ///< a frame the engine does not publish (a guess)
        constexpr uint32_t    kAcquireStepMs    = 20;     ///< the image's key waited for in steps (a guess)
        constexpr DXGI_FORMAT kImageFormat      = DXGI_FORMAT_B8G8R8A8_UNORM;
        constexpr UINT        kSwapChainBuffers = 2;

        template <class T>
        void Release(T*& p)
        {
            if (p) p->Release();
            p = nullptr;
        }

        void Close(HANDLE& h)
        {
            if (h) CloseHandle(h);
            h = nullptr;
        }

        double NowUs()
        {
            static const double perUs = [] {
                LARGE_INTEGER f;
                QueryPerformanceFrequency(&f);
                return static_cast<double>(f.QuadPart) / 1e6;
            }();
            LARGE_INTEGER c;
            QueryPerformanceCounter(&c);
            return static_cast<double>(c.QuadPart) / perUs;
        }

        std::string Hr(const char* what, HRESULT hr) { return std::format("{} hr=0x{:08X}", what, static_cast<uint32_t>(hr)); }
    }

    void SwitchDisplay::Register()
    {
        if (!m_gpuEvent) m_gpuEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!m_statusEvent) m_statusEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

        m_link.OnMessage(protocol::MessageId::RenderGpuReply, [this](const transport::RecordView& record) {
            const auto* r = record.As<protocol::RenderGpuReply>();
            if (!r || record.size < sizeof(*r) + r->textBytes) return;
            {
                std::lock_guard guard(m_replyLock);
                m_gpu.floorMet   = r->floorMet != 0;
                m_gpu.keyedMutex = r->keyedMutex != 0;
                m_gpu.luidLow    = r->luidLow;
                m_gpu.luidHigh   = r->luidHigh;
                m_gpu.line.assign(reinterpret_cast<const char*>(record.payload + sizeof(*r)), r->textBytes);
            }
            SetEvent(m_gpuEvent);
        });

        m_link.OnMessage(protocol::MessageId::GxSwitchStatus, [this](const transport::RecordView& record) {
            const auto* r = record.As<protocol::GxSwitchStatus>();
            if (!r || record.size < sizeof(*r) + r->textBytes) return;
            {
                std::lock_guard guard(m_replyLock);
                // A failure's reason (state 2) is kept over the "stopped" (state 3) the engine sends after it,
                // so that the game's last line says why the stream ended.
                const bool keepReason = r->state == 3 && m_statusState == 2 && !m_statusText.empty();
                m_statusState = r->state;
                if (!keepReason) m_statusText.assign(reinterpret_cast<const char*>(record.payload + sizeof(*r)), r->textBytes);
            }
            // A stop or a refusal the engine sends on its own (its session failed) closes the stream: a frame waited
            // for in Show then ends at once with the reason instead of its timeout.
            if (r->state != 1 && m_control) transport::StoreRelease(m_control->closed, 1u);
            SetEvent(m_statusEvent);
        });
    }

    bool SwitchDisplay::QueryGpu(std::string& error)
    {
        ResetEvent(m_gpuEvent);
        protocol::RenderGpuQuery query{};
        if (!m_link.Post(query)) return error = "RenderGpuQuery not sent", false;
        if (WaitForSingleObject(m_gpuEvent, kReplyTimeoutMs) != WAIT_OBJECT_0)
            return error = std::format("no RenderGpuReply from the engine in {} ms", kReplyTimeoutMs), false;
        std::lock_guard guard(m_replyLock);
        if (!m_gpu.floorMet)
            return error = m_gpu.line.empty() ? std::string("no GPU meets the Vulkan 1.3 floor") : m_gpu.line, false;
        // Wine's keyed mutex is local to the process that made the image: the engine's acquire of it fails.
        const bool wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
        m_keyedMutex    = m_gpu.keyedMutex && (m_keyedMutexMode == 1 || (m_keyedMutexMode == 2 && !wine));
        return true;
    }

    bool SwitchDisplay::MakeDevice(std::string& error)
    {
        HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&m_factory));
        if (FAILED(hr)) return error = Hr("CreateDXGIFactory1", hr), false;
        IDXGIFactory5* factory5 = nullptr;
        if (SUCCEEDED(m_factory->QueryInterface(__uuidof(IDXGIFactory5), reinterpret_cast<void**>(&factory5))))
        {
            BOOL allowed = FALSE;
            m_tearing = SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowed, sizeof(allowed))) && allowed;
            factory5->Release();
        }
        for (UINT i = 0;; ++i)
        {
            IDXGIAdapter1* adapter = nullptr;
            if (m_factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 desc{};
            adapter->GetDesc1(&desc);
            if (!m_adapter && desc.AdapterLuid.LowPart == m_gpu.luidLow && desc.AdapterLuid.HighPart == m_gpu.luidHigh)
                m_adapter = adapter;
            else
                adapter->Release();
        }
        if (!m_adapter)
            return error = std::format("no DXGI adapter with the engine's LUID {:08x}:{:08x}", static_cast<uint32_t>(m_gpu.luidHigh),
                                       m_gpu.luidLow),
                   false;

        ID3D11Device* base = nullptr;
        hr = D3D11CreateDevice(m_adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &base, nullptr, &m_context);
        if (FAILED(hr)) return error = Hr("D3D11CreateDevice", hr), false;
        hr = base->QueryInterface(__uuidof(ID3D11Device1), reinterpret_cast<void**>(&m_device));
        base->Release();
        if (FAILED(hr)) return error = Hr("ID3D11Device1", hr), false;
        StartFence();
        return true;
    }

    void SwitchDisplay::StartFence()
    {
        // An instrument only; without ID3D11Device5 (before Windows 10 1703) the line says so.
        ID3D11Device5* device5 = nullptr;
        HRESULT        hr      = m_device->QueryInterface(__uuidof(ID3D11Device5), reinterpret_cast<void**>(&device5));
        if (FAILED(hr)) return void(m_fenceNote = Hr("no fence: ID3D11Device5", hr));
        hr = device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, __uuidof(ID3D11Fence), reinterpret_cast<void**>(&m_fence));
        device5->Release();
        if (FAILED(hr)) return void(m_fenceNote = Hr("no fence: CreateFence", hr));
        hr = m_context->QueryInterface(__uuidof(ID3D11DeviceContext4), reinterpret_cast<void**>(&m_context4));
        if (FAILED(hr))
        {
            Release(m_fence);
            return void(m_fenceNote = Hr("no fence: ID3D11DeviceContext4", hr));
        }
        m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        m_fenceStop  = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!m_fenceEvent || !m_fenceStop)
        {
            const DWORD err = GetLastError();
            StopFence();
            return void(m_fenceNote = std::format("no fence: CreateEvent error {}", err));
        }
        m_fenceValue = 0;
        m_fenceSignalled.store(0);
        for (uint32_t i = 0; i < kFenceHistory; ++i) m_fenceDone[i].store(0);
        m_fenceThread = std::thread([this] { FenceThread(); });
        m_fenceNote   = "a fence after each copy, its completion stamped by a thread of the display";
    }

    void SwitchDisplay::FenceThread()
    {
        uint64_t next = 1;
        for (;;)
        {
            if (FAILED(m_fence->SetEventOnCompletion(next, m_fenceEvent))) return;
            const HANDLE handles[2] = { m_fenceStop, m_fenceEvent };
            if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) return;
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            const uint64_t completed = m_fence->GetCompletedValue();
            if (completed == UINT64_MAX) return;  // a removed device completes every value
            const uint64_t done = (std::min)(completed, m_fenceSignalled.load(std::memory_order_acquire));
            for (; next <= done; ++next)
            {
                m_fenceDoneQpc[next % kFenceHistory].store(now.QuadPart, std::memory_order_relaxed);
                m_fenceDone[next % kFenceHistory].store(next, std::memory_order_release);
            }
        }
    }

    void SwitchDisplay::StopFence()
    {
        if (m_fenceThread.joinable())
        {
            SetEvent(m_fenceStop);
            m_fenceThread.join();
        }
        Close(m_fenceEvent);
        Close(m_fenceStop);
        Release(m_context4);
        Release(m_fence);
    }

    bool SwitchDisplay::GpuDoneQpc(uint64_t fence, int64_t& qpc) const
    {
        if (!fence) return false;
        if (m_fenceDone[fence % kFenceHistory].load(std::memory_order_acquire) != fence) return false;
        qpc = m_fenceDoneQpc[fence % kFenceHistory].load(std::memory_order_relaxed);
        return true;
    }

    std::string SwitchDisplay::DescribePresentPath() const
    {
        std::string   latency = "unknown";
        IDXGIDevice1* dxgi    = nullptr;
        if (m_device && SUCCEEDED(m_device->QueryInterface(__uuidof(IDXGIDevice1), reinterpret_cast<void**>(&dxgi))))
        {
            UINT frames = 0;
            if (SUCCEEDED(dxgi->GetMaximumFrameLatency(&frames))) latency = std::to_string(frames);
            dxgi->Release();
        }
        std::string  output = "-";
        IDXGIOutput* out    = nullptr;
        if (m_swapChain && SUCCEEDED(m_swapChain->GetContainingOutput(&out)) && out)
        {
            DXGI_OUTPUT_DESC desc{};
            out->GetDesc(&desc);
            char name[64] = {};
            WideCharToMultiByte(CP_UTF8, 0, desc.DeviceName, -1, name, sizeof(name) - 1, nullptr, nullptr);
            output = std::format("{} ({},{})-({},{})", name, desc.DesktopCoordinates.left, desc.DesktopCoordinates.top,
                                 desc.DesktopCoordinates.right, desc.DesktopCoordinates.bottom);
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            if (EnumDisplaySettingsW(desc.DeviceName, ENUM_CURRENT_SETTINGS, &mode))
                output += std::format(", current mode {}x{} at {} Hz (EnumDisplaySettings)", mode.dmPelsWidth, mode.dmPelsHeight,
                                      mode.dmDisplayFrequency);
            out->Release();
        }
        return std::format("swap chain {}, sync interval 0 presented {}; maximum frame latency of the D3D11 device {} (IDXGIDevice1, "
                           "left at its default; no waitable object); output {}; GPU time: {}",
                           m_swapChainNote.empty() ? std::string("none") : m_swapChainNote,
                           m_tearing ? "with DXGI_PRESENT_ALLOW_TEARING" : "without tearing", latency, output,
                           m_fenceNote.empty() ? std::string("no fence") : m_fenceNote);
    }

    namespace
    {
        std::string ModuleOf(const void* address)
        {
            HMODULE module = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    static_cast<LPCWSTR>(address), &module))
                return std::format("no module (0x{:X})", reinterpret_cast<uintptr_t>(address));
            wchar_t path[MAX_PATH] = {};
            GetModuleFileNameW(module, path, MAX_PATH);
            const wchar_t* name = wcsrchr(path, L'\\');
            char           text[MAX_PATH] = {};
            WideCharToMultiByte(CP_UTF8, 0, name ? name + 1 : path, -1, text, sizeof(text) - 1, nullptr, nullptr);
            return text;
        }

        bool ReadOwn(const void* at, void* out, size_t bytes)
        {
            SIZE_T read = 0;
            return ReadProcessMemory(GetCurrentProcess(), at, out, bytes, &read) && read == bytes;
        }

        /// The target of a jump written over a function's entry (x86): jmp rel32, jmp [abs32], push imm32 / ret, and
        /// the hot-patch form (jmp short -5 over a jmp rel32 in the padding before the entry). Null: no such jump.
        const void* EntryJump(const uint8_t* at)
        {
            uint8_t b[6] = {};
            if (!ReadOwn(at, b, sizeof(b))) return nullptr;
            if (b[0] == 0xE9)
            {
                int32_t rel = 0;
                std::memcpy(&rel, b + 1, 4);
                return at + 5 + rel;
            }
            if (b[0] == 0xFF && b[1] == 0x25)
            {
                uint32_t slot = 0, target = 0;
                std::memcpy(&slot, b + 2, 4);
                if (!ReadOwn(reinterpret_cast<const void*>(static_cast<uintptr_t>(slot)), &target, 4)) return nullptr;
                return reinterpret_cast<const void*>(static_cast<uintptr_t>(target));
            }
            if (b[0] == 0x68 && b[5] == 0xC3)
            {
                uint32_t target = 0;
                std::memcpy(&target, b + 1, 4);
                return reinterpret_cast<const void*>(static_cast<uintptr_t>(target));
            }
            if (b[0] == 0xEB && b[1] == 0xF9) return EntryJump(at - 5);
            return nullptr;
        }

        std::string Where(const void* function)
        {
            if (!function) return "none";
            std::string text = ModuleOf(function);
            if (const void* jump = EntryJump(static_cast<const uint8_t*>(function)))
                text += std::format(", its entry patched with a jump into {}", ModuleOf(jump));
            else
                text += ", entry not patched";
            return text;
        }
    }

    std::string SwitchDisplay::PresentHooks() const
    {
        if (!m_swapChain) return "-";
        const void* const* vtable = *reinterpret_cast<const void* const* const*>(m_swapChain);
        // IDXGISwapChain1's slots: Present 8, GetFrameStatistics 16, Present1 22 (dxgi1_2.h order).
        return std::format("IDXGISwapChain::Present in {}; Present1 in {}", Where(vtable[8]), Where(vtable[22]));
    }

    bool SwitchDisplay::ReadFrameStats(FrameStats& stats) const
    {
        stats = {};
        if (!m_swapChain) return false;
        const double t0   = NowUs();
        UINT         last = 0;
        HRESULT      hr   = m_swapChain->GetLastPresentCount(&last);
        if (SUCCEEDED(hr))
        {
            if (m_media)
            {
                DXGI_FRAME_STATISTICS_MEDIA media{};
                hr = m_media->GetFrameStatisticsMedia(&media);
                if (SUCCEEDED(hr))
                {
                    stats.presentCount        = media.PresentCount;
                    stats.presentRefreshCount = media.PresentRefreshCount;
                    stats.syncRefreshCount    = media.SyncRefreshCount;
                    stats.syncQpc             = media.SyncQPCTime.QuadPart;
                    stats.mode                = static_cast<uint32_t>(media.CompositionMode);
                }
            }
            else
            {
                DXGI_FRAME_STATISTICS plain{};
                hr = m_swapChain->GetFrameStatistics(&plain);
                if (SUCCEEDED(hr))
                {
                    stats.presentCount        = plain.PresentCount;
                    stats.presentRefreshCount = plain.PresentRefreshCount;
                    stats.syncRefreshCount    = plain.SyncRefreshCount;
                    stats.syncQpc             = plain.SyncQPCTime.QuadPart;
                }
            }
        }
        stats.lastPresent = last;
        stats.hr          = hr;
        stats.valid       = SUCCEEDED(hr);
        stats.readUs      = NowUs() - t0;
        return true;
    }

    bool SwitchDisplay::MakeSwapChain(HWND hwnd, uint32_t width, uint32_t height, std::string& error)
    {
        Release(m_media);
        Release(m_swapChain);
        m_hwnd = hwnd;
        if (!hwnd) return true;
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width            = width;
        desc.Height           = height;
        desc.Format           = kImageFormat;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage      = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount      = kSwapChainBuffers;
        desc.SwapEffect       = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        // A flip swap chain in a window presents at most once per refresh without tearing: with the client's
        // vertical sync off (gxVSync 0) the frame rate was held at the screen's (100 Hz: p50 10.02 ms in a test scene,
        // where the D3D9 device ran at 175 fps). With tearing allowed, a present of interval 0 goes out at once, as the
        // D3D9 device's PresentationInterval IMMEDIATE did.
        desc.Flags            = m_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
        HRESULT hr            = m_factory->CreateSwapChainForHwnd(m_device, hwnd, &desc, nullptr, nullptr, &m_swapChain);
        if (FAILED(hr))
        {
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;  // before Windows 10
            hr              = m_factory->CreateSwapChainForHwnd(m_device, hwnd, &desc, nullptr, nullptr, &m_swapChain);
        }
        if (FAILED(hr)) return error = Hr(std::format("CreateSwapChainForHwnd {}x{}", width, height).c_str(), hr), false;
        m_swapChainNote = std::format("{} {}x{}, {} buffers, tearing {}", desc.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD ? "flip discard" : "flip sequential",
                                      width, height, kSwapChainBuffers, m_tearing ? "allowed" : "not supported");
        if (FAILED(m_swapChain->QueryInterface(__uuidof(IDXGISwapChainMedia), reinterpret_cast<void**>(&m_media)))) m_media = nullptr;
        // Alt+Enter is the client's (windowed only): DXGI must not take the window full screen itself.
        m_factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
        return true;
    }

    bool SwitchDisplay::MakeStream(std::string& error)
    {
        static std::atomic<uint32_t> sequence{ 0 };
        m_streamName = std::format(L"Local\\wxl-wxl-host-gxs-{}-{}", GetCurrentProcessId(), ++sequence);
        m_mapping    = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, static_cast<DWORD>(gm::kStreamBytes),
                                          m_streamName.c_str());
        if (!m_mapping) return error = std::format("stream section: CreateFileMappingW error {}", GetLastError()), false;
        m_view = MapViewOfFile(m_mapping, FILE_MAP_ALL_ACCESS, 0, 0, static_cast<SIZE_T>(gm::kStreamBytes));
        if (!m_view) return error = std::format("stream section: MapViewOfFile error {}", GetLastError()), false;
        m_control = static_cast<gm::StreamControl*>(m_view);
        gm::InitStream(*m_control);
        m_control->framesInFlight   = m_framesInFlight;
        m_control->shadowAnisotropy = m_shadowAnisotropy;
        m_control->pipelineWarm     = m_pipelineWarm;
        m_control->alphaTestVariantsOff = m_alphaTestVariantsOff;
        m_control->nativePasses     = m_nativePasses;
        m_control->nativePassAbi    = wxl::host::capture::kNativePassAbi;
        m_ring              = static_cast<uint8_t*>(m_view) + gm::kHeaderBytes;
        m_dataEvent         = CreateEventW(nullptr, FALSE, FALSE, gm::DataEventName(m_streamName).c_str());
        m_spaceEvent        = CreateEventW(nullptr, FALSE, FALSE, gm::SpaceEventName(m_streamName).c_str());
        m_doneEvent         = CreateEventW(nullptr, FALSE, FALSE, gm::DoneEventName(m_streamName).c_str());
        if (!m_dataEvent || !m_spaceEvent || !m_doneEvent) return error = std::format("stream events: error {}", GetLastError()), false;
        return true;
    }

    void SwitchDisplay::ReleaseSharedPair()
    {
        for (int i = 0; i < 2; ++i)
        {
            Release(m_mutex[i]);
            Release(m_shared[i]);
        }
        Release(m_staging);
    }

    bool SwitchDisplay::MakeSharedPair(uint32_t width, uint32_t height, uint32_t& handle0, uint32_t& handle1, std::string& error)
    {
        ReleaseSharedPair();
        HANDLE remote[2] = {};
        auto   fail      = [&](std::string why) {
            for (HANDLE& h : remote)
                if (h)  // closed in the engine, where it was duplicated
                {
                    HANDLE back = nullptr;
                    DuplicateHandle(m_engine, h, GetCurrentProcess(), &back, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
                    if (back) CloseHandle(back);
                }
            ReleaseSharedPair();
            error = std::move(why);
            return false;
        };
        for (int i = 0; i < 2; ++i)
        {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width            = width;
            desc.Height           = height;
            desc.MipLevels        = 1;
            desc.ArraySize        = 1;
            desc.Format           = kImageFormat;
            desc.SampleDesc.Count = 1;
            desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            desc.MiscFlags        = D3D11_RESOURCE_MISC_SHARED_NTHANDLE |
                             (m_keyedMutex ? D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX : D3D11_RESOURCE_MISC_SHARED);
            HRESULT hr = m_device->CreateTexture2D(&desc, nullptr, &m_shared[i]);
            if (FAILED(hr)) return fail(Hr(std::format("shared image {} ({}x{})", i, width, height).c_str(), hr));
            if (m_keyedMutex)
            {
                hr = m_shared[i]->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(&m_mutex[i]));
                if (FAILED(hr)) return fail(Hr("IDXGIKeyedMutex", hr));
            }
            IDXGIResource1* resource = nullptr;
            hr = m_shared[i]->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void**>(&resource));
            if (FAILED(hr)) return fail(Hr("IDXGIResource1", hr));
            HANDLE nt = nullptr;
            hr        = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &nt);
            resource->Release();
            if (FAILED(hr)) return fail(Hr("CreateSharedHandle", hr));
            const BOOL duplicated = DuplicateHandle(GetCurrentProcess(), nt, m_engine, &remote[i], 0, FALSE, DUPLICATE_SAME_ACCESS);
            CloseHandle(nt);
            if (!duplicated) return fail(std::format("DuplicateHandle into the engine: error {}", GetLastError()));
        }
        D3D11_TEXTURE2D_DESC staging{};
        staging.Width            = width;
        staging.Height           = height;
        staging.MipLevels        = 1;
        staging.ArraySize        = 1;
        staging.Format           = kImageFormat;
        staging.SampleDesc.Count = 1;
        staging.Usage            = D3D11_USAGE_STAGING;
        staging.CPUAccessFlags   = D3D11_CPU_ACCESS_READ;
        if (FAILED(m_device->CreateTexture2D(&staging, nullptr, &m_staging))) m_staging = nullptr;  // read back only: optional
        // An engine handle is a 32-bit value in its table (Handle in the protocol).
        handle0 = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(remote[0]));
        handle1 = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(remote[1]));
        return true;
    }

    bool SwitchDisplay::WaitStatus(const char* what, std::string& error)
    {
        if (WaitForSingleObject(m_statusEvent, kReplyTimeoutMs) != WAIT_OBJECT_0)
            return error = std::format("no answer from the engine to {} in {} ms", what, kReplyTimeoutMs), false;
        std::lock_guard guard(m_replyLock);
        if (m_statusState == 1) return true;
        error = m_statusText.empty() ? std::format("{} refused (state {})", what, m_statusState) : m_statusText;
        return false;
    }

    bool SwitchDisplay::Start(HWND hwnd, uint32_t width, uint32_t height, std::string& error)
    {
        const double t0 = NowUs();
        if (m_started) return error = "already started", false;
        if (!m_gpuEvent || !m_statusEvent) return error = "SwitchDisplay::Register was not called", false;
        if (!width || !height) return error = std::format("size {}x{}", width, height), false;
        if (!m_link.WaitReady(error)) return false;
        if (!QueryGpu(error)) return false;

        m_engine = OpenProcess(PROCESS_DUP_HANDLE, FALSE, m_link.EnginePid());
        if (!m_engine) return error = std::format("OpenProcess(PROCESS_DUP_HANDLE) on the engine: error {}", GetLastError()), false;
        if (!MakeDevice(error) || !MakeSwapChain(hwnd, width, height, error) || !MakeStream(error)) return false;

        uint32_t handle0 = 0, handle1 = 0;
        if (!MakeSharedPair(width, height, handle0, handle1, error)) return false;

        ResetEvent(m_statusEvent);
        protocol::GxSwitchStart start{};
        start.width              = width;
        start.height             = height;
        start.keyedMutex         = m_keyedMutex ? 1u : 0u;
        start.sharedHandle0      = protocol::Handle{ handle0 };
        start.sharedHandle1      = protocol::Handle{ handle1 };
        start.streamSectionBytes = gm::kStreamBytes;
        start.streamNameBytes    = static_cast<uint32_t>(m_streamName.size() * sizeof(wchar_t));
        const bool sent          = m_link.Out().PostWith(static_cast<uint16_t>(protocol::MessageId::GxSwitchStart),
                                                         static_cast<uint32_t>(sizeof start) + start.streamNameBytes, [&](uint8_t* at) {
                                                    std::memcpy(at, &start, sizeof start);
                                                    std::memcpy(at + sizeof start, m_streamName.data(), start.streamNameBytes);
                                                });
        if (!sent) return error = "GxSwitchStart not sent", false;
        if (!WaitStatus("GxSwitchStart", error)) return false;

        m_width     = width;
        m_height    = height;
        m_submitted = 0;
        m_started   = true;
        m_startMs   = (NowUs() - t0) / 1000.0;
        return true;
    }

    bool SwitchDisplay::Resize(uint32_t width, uint32_t height, std::string& error)
    {
        if (!m_started || !width || !height || (width == m_width && height == m_height)) return true;
        ReleaseSharedPair();
        if (m_swapChain)
        {
            const HRESULT hr = m_swapChain->ResizeBuffers(kSwapChainBuffers, width, height, kImageFormat,
                                                          m_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
            if (FAILED(hr)) return error = Hr(std::format("ResizeBuffers {}x{}", width, height).c_str(), hr), false;
        }
        uint32_t handle0 = 0, handle1 = 0;
        if (!MakeSharedPair(width, height, handle0, handle1, error)) return false;

        ResetEvent(m_statusEvent);
        protocol::GxSwitchResize resize{};
        resize.width         = width;
        resize.height        = height;
        resize.keyedMutex    = m_keyedMutex ? 1u : 0u;
        resize.sharedHandle0 = protocol::Handle{ handle0 };
        resize.sharedHandle1 = protocol::Handle{ handle1 };
        if (!m_link.Post(resize)) return error = "GxSwitchResize not sent", false;
        if (!WaitStatus("GxSwitchResize", error)) return false;
        m_width  = width;
        m_height = height;
        return true;
    }

    void SwitchDisplay::DetachWindow()
    {
        Release(m_media);
        Release(m_swapChain);
        m_hwnd = nullptr;
    }

    bool SwitchDisplay::AttachWindow(HWND hwnd, uint32_t width, uint32_t height, std::string& error)
    {
        if (!MakeSwapChain(hwnd, m_width ? m_width : width, m_height ? m_height : height, error)) return false;
        return Resize(width, height, error);
    }

    bool SwitchDisplay::Write(const void* data, uint32_t size)
    {
        if (!m_control) return false;
        if (!gm::WriteRing(*m_control, m_ring, m_dataEvent, m_spaceEvent, data, size, kFrameTimeoutMs)) return false;
        // The host behind the client: this write found bytes of the ones before still unread.
        const uint32_t backlog = m_control->writePos - transport::LoadAcquire(m_control->readPos);
        if (backlog > size)
        {
            if (!m_behind) m_behindFrom = m_frameBytes;
            m_behind = true;
        }
        else
        {
            m_behind = false;
        }
        m_frameBytes += size;
        return true;
    }

    void SwitchDisplay::SetOptions(uint32_t framesInFlight, uint32_t shadowAnisotropy)
    {
        m_framesInFlight   = framesInFlight;
        m_shadowAnisotropy = shadowAnisotropy;
        if (!m_control) return;
        transport::StoreRelease(m_control->framesInFlight, framesInFlight);
        transport::StoreRelease(m_control->shadowAnisotropy, shadowAnisotropy);
    }

    void SwitchDisplay::SetPipelineWarm(bool on)
    {
        m_pipelineWarm = on ? 1u : 0u;
        if (m_control) transport::StoreRelease(m_control->pipelineWarm, m_pipelineWarm);
    }

    void SwitchDisplay::SetAlphaTestVariants(bool on)
    {
        m_alphaTestVariantsOff = on ? 0u : 1u;
        if (m_control) transport::StoreRelease(m_control->alphaTestVariantsOff, m_alphaTestVariantsOff);
    }

    void SwitchDisplay::SetNativePasses(bool on)
    {
        m_nativePasses = on ? 1u : 0u;
        if (m_control) transport::StoreRelease(m_control->nativePasses, m_nativePasses);
    }

    void SwitchDisplay::Submitted(uint32_t frame)
    {
        m_submitted = frame;
        if (m_control)
        {
            m_ringAtPresent.valid      = true;
            m_ringAtPresent.frameBytes = m_frameBytes;
            m_ringAtPresent.backlog    = m_control->writePos - transport::LoadAcquire(m_control->readPos);
            m_ringAtPresent.behindFrom = m_behind ? m_behindFrom : m_frameBytes;
        }
        m_frameBytes = 0;
        m_behindFrom = 0;
        m_behind     = false;
    }

    uint32_t SwitchDisplay::Completed() const { return m_control ? transport::LoadAcquire(m_control->completedFrame) : 0; }

    bool SwitchDisplay::WaitPublished(uint32_t frame, std::string& error)
    {
        const ULONGLONG deadline = GetTickCount64() + kFrameTimeoutMs;
        while (transport::LoadAcquire(m_control->completedFrame) < frame)
        {
            if (transport::LoadAcquire(m_control->closed) != 0)
            {
                std::lock_guard guard(m_replyLock);
                return error = std::format("the engine closed the GX stream at frame {} ({})", frame,
                                           m_statusText.empty() ? "no reason given" : m_statusText),
                       false;
            }
            if (GetTickCount64() >= deadline)
                return error = std::format("frame {} not published by the engine in {} ms (last {})", frame, kFrameTimeoutMs,
                                           transport::LoadAcquire(m_control->completedFrame)),
                       false;
            WaitForSingleObject(m_doneEvent, 20);
        }
        return true;
    }

    bool SwitchDisplay::Closed(uint32_t frame, std::string& error)
    {
        if (!m_control || transport::LoadAcquire(m_control->closed) == 0) return false;
        std::lock_guard guard(m_replyLock);
        error = std::format("the engine closed the GX stream at frame {} ({})", frame, m_statusText.empty() ? "no reason given" : m_statusText);
        return true;
    }

    HRESULT SwitchDisplay::AcquireImage(uint32_t slot, uint32_t frame, std::string& error)
    {
        // Waited for in short steps, so that a stream the engine closed ends the wait at once with its reason: a frame
        // the capture could not send leaves the image's key at 0, and a single long wait would run its 10 s, then stop
        // the game on "AcquireSync(1) on image 0 hr=0x00000102" (WAIT_TIMEOUT) without the engine's reason.
        const ULONGLONG deadline = GetTickCount64() + kFrameTimeoutMs;
        for (;;)
        {
            if (Closed(frame, error)) return E_ABORT;
            const HRESULT hr = m_mutex[slot]->AcquireSync(1, kAcquireStepMs);
            if (hr == S_OK) return hr;
            if (hr != static_cast<HRESULT>(WAIT_TIMEOUT) || GetTickCount64() >= deadline)
            {
                if (!Closed(frame, error))
                    error = Hr(std::format("AcquireSync(1) on image {} for frame {} (the engine published {}, its last status: {})", slot, frame,
                                           Completed(), StatusText()).c_str(), hr);
                return hr;
            }
        }
    }

    std::string SwitchDisplay::StatusText()
    {
        std::lock_guard guard(m_replyLock);
        return m_statusText.empty() ? std::string("none") : m_statusText;
    }

    bool SwitchDisplay::Show(uint32_t frame, uint32_t slot, uint32_t interval, ShowTimes& times, std::string& error,
                             std::vector<uint32_t>* readBack, DisplayProbe* probe)
    {
        times = {};
        if (!m_started) return error = "not started", false;
        slot &= 1u;
        const double t0 = NowUs();
        // A stream the engine closed ends here with its reason, also when this frame (one the capture could
        // not send: LiveEnd not called) was published before.
        if (Closed(frame, error)) return false;
        if (!WaitPublished(frame, error)) return false;
        const double t1 = NowUs();
        times.waitHostUs = t1 - t0;
        if (!m_swapChain) return true;

        ID3D11Texture2D* back = nullptr;
        HRESULT          hr   = m_swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back));
        if (FAILED(hr)) return error = Hr("IDXGISwapChain::GetBuffer", hr), false;
        if (m_mutex[slot])
        {
            hr = AcquireImage(slot, frame, error);
            if (hr != S_OK)
            {
                back->Release();
                return false;
            }
        }
        const double t2 = NowUs();
        if (m_context4 && m_fence && m_mutex[slot])
        {
            // The image's key taken on the GPU, i.e. the engine's Vulkan work for it done (the keyed mutex's
            // wait is in this context's queue before the copy), apart from the copy into the back buffer.
            m_context4->Signal(m_fence, ++m_fenceValue);
            m_fenceSignalled.store(m_fenceValue, std::memory_order_release);
            times.fenceKey = m_fenceValue;
            m_lastFenceKey = m_fenceValue;
            m_lastFenceCopy = 0;
            m_lastFenceFrame = frame;
        }
        m_context->CopyResource(back, m_shared[slot]);
        std::string readError;
        if (readBack && !CopyOut(slot, *readBack, readError)) readBack->clear();
        if (probe)
        {
            // What was published and what the back buffer holds once copied, read while the image is held.
            std::string why;
            if (!Sample(m_shared[slot], probe->shared, why)) probe->error += "shared image: " + why + "; ";
            if (!Sample(back, probe->back, why)) probe->error += "back buffer: " + why + "; ";
        }
        if (m_context4 && m_fence)
        {
            // The copy done on the GPU (it waits there for the engine's Vulkan work: the keyed mutex).
            m_context4->Signal(m_fence, ++m_fenceValue);
            m_fenceSignalled.store(m_fenceValue, std::memory_order_release);
            times.fence = m_fenceValue;
            m_lastFenceCopy = m_fenceValue;
            m_lastFenceFrame = frame;
        }
        if (m_mutex[slot]) m_mutex[slot]->ReleaseSync(0);
        back->Release();
        const double t3 = NowUs();
        {
            LARGE_INTEGER call;
            QueryPerformanceCounter(&call);
            times.presentCallQpc = call.QuadPart;
        }
        times.present   = m_swapChain->Present(interval, interval == 0 && m_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
        const double t4 = NowUs();
        times.acquireUs = t2 - t1;
        times.copyUs    = t3 - t2;
        times.presentUs = t4 - t3;
        {
            auto it = std::find_if(m_presentResults.begin(), m_presentResults.end(), [&](const auto& p) { return p.first == times.present; });
            if (it != m_presentResults.end()) ++it->second;
            else if (m_presentResults.size() < 8) m_presentResults.emplace_back(times.present, 1u);
        }
        // DXGI_STATUS_OCCLUDED (minimised, covered) is no failure; a removed device is.
        if (times.present == DXGI_ERROR_DEVICE_REMOVED || times.present == DXGI_ERROR_DEVICE_RESET)
            return error = Hr("IDXGISwapChain::Present", times.present), false;
        return true;
    }

    std::string SwitchDisplay::GpuState() const
    {
        if (!m_device) return "no D3D11 device";
        const HRESULT removed = m_device->GetDeviceRemovedReason();
        const char*   why     = removed == S_OK                           ? "alive"
                                : removed == DXGI_ERROR_DEVICE_HUNG       ? "removed: HUNG (its own commands hung the GPU)"
                                : removed == DXGI_ERROR_DEVICE_RESET      ? "removed: RESET (another's commands hung the GPU)"
                                : removed == DXGI_ERROR_DEVICE_REMOVED    ? "removed: REMOVED (the driver or the GPU went away)"
                                : removed == DXGI_ERROR_DRIVER_INTERNAL_ERROR ? "removed: DRIVER_INTERNAL_ERROR"
                                : removed == DXGI_ERROR_INVALID_CALL      ? "removed: INVALID_CALL"
                                                                          : "removed";
        std::string state = std::format("D3D11 device {} (GetDeviceRemovedReason hr=0x{:08X})", why, static_cast<uint32_t>(removed));
        if (!m_fence) return state + "; no fence (" + m_fenceNote + ")";
        const uint64_t done = m_fence->GetCompletedValue();
        if (done == UINT64_MAX) return state + std::format("; fence signalled up to {}, reached UINT64_MAX (the device is removed)", m_fenceValue);
        state += std::format("; fence signalled up to {}, reached {}", m_fenceValue, done);
        if (m_lastFenceKey)
        {
            // In this context's queue: the keyed mutex's wait (the engine's Vulkan work), the key fence, the copy, the copy fence.
            const char* where = done < m_lastFenceKey  ? "the D3D11 queue still waits for the image's key: the engine's Vulkan work is not done"
                                : !m_lastFenceCopy     ? "its key taken on the GPU; no copy fence signalled yet"
                                : done < m_lastFenceCopy ? "its key taken on the GPU, the copy into the back buffer not done"
                                                         : "its key taken and its copy done on the GPU";
            state += std::format("; frame {}: {}", m_lastFenceFrame, where);
        }
        return state;
    }

    bool SwitchDisplay::PresentStatistics(uint32_t& lastPresent, uint32_t& shownPresent, int64_t& shownQpc, long& hr) const
    {
        hr = E_POINTER;
        if (!m_swapChain) return false;
        UINT last = 0;
        hr = m_swapChain->GetLastPresentCount(&last);
        if (FAILED(hr)) return false;
        DXGI_FRAME_STATISTICS stats{};
        hr = m_swapChain->GetFrameStatistics(&stats);
        if (FAILED(hr)) return false;
        lastPresent  = last;
        shownPresent = stats.PresentCount;
        shownQpc     = stats.SyncQPCTime.QuadPart;
        return true;
    }

    bool SwitchDisplay::ReadBack(uint32_t frame, uint32_t slot, std::vector<uint32_t>& bgra, std::string& error)
    {
        if (!m_started || !m_staging) return error = "not started or no staging texture", false;
        slot &= 1u;
        if (!WaitPublished(frame, error)) return false;
        if (m_mutex[slot] && AcquireImage(slot, frame, error) != S_OK) return false;
        const bool copied = CopyOut(slot, bgra, error);
        if (m_mutex[slot]) m_mutex[slot]->ReleaseSync(0);
        return copied;
    }

    bool SwitchDisplay::CopyOut(uint32_t slot, std::vector<uint32_t>& bgra, std::string& error)
    {
        if (!m_staging) return error = "no staging texture", false;
        m_context->CopyResource(m_staging, m_shared[slot]);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT            hr = m_context->Map(m_staging, 0, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(hr)) return error = Hr("Map(staging)", hr), false;
        bgra.resize(static_cast<size_t>(m_width) * m_height);
        for (uint32_t y = 0; y < m_height; ++y)
            std::memcpy(&bgra[static_cast<size_t>(y) * m_width], static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                        static_cast<size_t>(m_width) * 4);
        m_context->Unmap(m_staging, 0);
        return true;
    }

    bool SwitchDisplay::Sample(ID3D11Texture2D* source, ImageSample& sample, std::string& error)
    {
        sample = {};
        constexpr UINT kBox = 16, kGrid = 3;
        if (!source) return error = "no image", false;
        if (!m_probe)
        {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width            = kBox * kGrid;
            desc.Height           = kBox * kGrid;
            desc.MipLevels        = 1;
            desc.ArraySize        = 1;
            desc.Format           = kImageFormat;
            desc.SampleDesc.Count = 1;
            desc.Usage            = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags   = D3D11_CPU_ACCESS_READ;
            const HRESULT hr = m_device->CreateTexture2D(&desc, nullptr, &m_probe);
            if (FAILED(hr)) return error = Hr("CreateTexture2D(probe)", hr), false;
        }
        D3D11_TEXTURE2D_DESC from{};
        source->GetDesc(&from);
        if (from.Width < kBox * kGrid || from.Height < kBox * kGrid || from.Format != kImageFormat)
            return error = std::format("source {}x{} format {}", from.Width, from.Height, static_cast<int>(from.Format)), false;
        for (UINT gy = 0; gy < kGrid; ++gy)
            for (UINT gx = 0; gx < kGrid; ++gx)
            {
                // The boxes' centres at 1/6, 3/6 and 5/6 of the image.
                const UINT x = (std::min)(from.Width - kBox, (2 * gx + 1) * from.Width / (2 * kGrid) - kBox / 2);
                const UINT y = (std::min)(from.Height - kBox, (2 * gy + 1) * from.Height / (2 * kGrid) - kBox / 2);
                const D3D11_BOX box{ x, y, 0, x + kBox, y + kBox, 1 };
                m_context->CopySubresourceRegion(m_probe, 0, gx * kBox, gy * kBox, 0, source, 0, &box);
            }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = m_context->Map(m_probe, 0, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(hr)) return error = Hr("Map(probe)", hr), false;
        uint64_t sum = 0;
        for (UINT y = 0; y < kBox * kGrid; ++y)
        {
            const auto* row = static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch;
            for (UINT x = 0; x < kBox * kGrid; ++x)
            {
                const uint32_t rgb = row[x * 4] + row[x * 4 + 1] + row[x * 4 + 2];
                sum += rgb;
                sample.max = (std::max)(sample.max, rgb / 3);
                sample.lit += rgb > 15;
                ++sample.count;
            }
        }
        m_context->Unmap(m_probe, 0);
        sample.mean  = sample.count ? static_cast<double>(sum) / 3.0 / sample.count : 0.0;
        sample.valid = true;
        return true;
    }

    bool SwitchDisplay::QuerySwapChain(SwapChainState& state, bool withOutput)
    {
        state = {};
        if (!m_swapChain) return false;
        UINT last = 0;
        if (SUCCEEDED(m_swapChain->GetLastPresentCount(&last))) state.lastPresent = last;
        if (m_media)
        {
            DXGI_FRAME_STATISTICS_MEDIA stats{};
            state.media   = true;
            state.mediaHr = m_media->GetFrameStatisticsMedia(&stats);
            if (SUCCEEDED(state.mediaHr))
            {
                state.composition  = static_cast<uint32_t>(stats.CompositionMode);
                state.presentCount = stats.PresentCount;
            }
        }
        if (withOutput)
        {
            IDXGIOutput*  output = nullptr;
            const HRESULT hr     = m_swapChain->GetContainingOutput(&output);
            if (FAILED(hr) || !output)
            {
                state.output = Hr("GetContainingOutput", hr);
            }
            else
            {
                DXGI_OUTPUT_DESC desc{};
                output->GetDesc(&desc);
                bool ours = false;
                for (UINT i = 0; m_adapter && !ours; ++i)
                {
                    IDXGIOutput* mine = nullptr;
                    if (m_adapter->EnumOutputs(i, &mine) == DXGI_ERROR_NOT_FOUND) break;
                    if (mine)
                    {
                        DXGI_OUTPUT_DESC d{};
                        mine->GetDesc(&d);
                        ours = d.Monitor == desc.Monitor;
                        mine->Release();
                    }
                }
                char name[64] = {};
                WideCharToMultiByte(CP_UTF8, 0, desc.DeviceName, -1, name, sizeof(name) - 1, nullptr, nullptr);
                state.output = std::format("{} ({},{})-({},{}), {}", name, desc.DesktopCoordinates.left, desc.DesktopCoordinates.top,
                                           desc.DesktopCoordinates.right, desc.DesktopCoordinates.bottom,
                                           ours ? "on the engine's adapter" : "NOT on the engine's adapter (another GPU drives it)");
                output->Release();
            }
        }
        return true;
    }

    std::string SwitchDisplay::TakePresentResults()
    {
        std::string text;
        for (const auto& [hr, count] : m_presentResults)
            text += std::format("{}{} {}", text.empty() ? "" : ", ",
                                hr == S_OK ? std::string("S_OK") : std::format("0x{:08X}", static_cast<uint32_t>(hr)), count);
        m_presentResults.clear();
        return text.empty() ? "none" : text;
    }

    void SwitchDisplay::Stop()
    {
        if (m_control)
        {
            transport::StoreRelease(m_control->closed, 1u);
            if (m_dataEvent) SetEvent(m_dataEvent);
        }
        if (m_started)
        {
            ResetEvent(m_statusEvent);
            protocol::GxSwitchStop stop{};
            if (m_link.Out().Post(stop)) WaitForSingleObject(m_statusEvent, 2000);  // the engine let go of the images
        }
        m_started = false;
        ReleaseSharedPair();
        Release(m_probe);
        Release(m_media);
        Release(m_swapChain);
        StopFence();
        Release(m_context);
        Release(m_device);
        Release(m_adapter);
        Release(m_factory);
        Close(m_doneEvent);
        Close(m_spaceEvent);
        Close(m_dataEvent);
        if (m_view) UnmapViewOfFile(m_view);
        m_view    = nullptr;
        m_control = nullptr;
        m_ring    = nullptr;
        Close(m_mapping);
        Close(m_engine);
    }
}
