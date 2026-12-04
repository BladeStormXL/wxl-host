// Whether a D3D11 device's keyed mutexes work. Some D3D11 layers expose IDXGIKeyedMutex without
// implementing it, or do not expose it at all; the tests that share images through keyed mutexes are skipped there.
#pragma once

#include <d3d11.h>
#include <dxgi.h>

namespace wxl::host::test
{
    /// Takes key 0 of a fresh keyed mutex, gives it back as key 1, then asks for key 0 again without waiting:
    /// a working keyed mutex answers WAIT_TIMEOUT. Returns nullptr when it does, otherwise what is missing.
    inline const char* KeyedMutexGap(ID3D11Device* device)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width            = 4;
        td.Height           = 4;
        td.MipLevels        = 1;
        td.ArraySize        = 1;
        td.Format           = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags        = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        ID3D11Texture2D* texture = nullptr;
        if (FAILED(device->CreateTexture2D(&td, nullptr, &texture))) return "no texture with a keyed mutex";
        IDXGIKeyedMutex* mutex = nullptr;
        const char*      gap   = nullptr;
        if (FAILED(texture->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(&mutex))))
            gap = "no IDXGIKeyedMutex interface";
        else if (mutex->AcquireSync(0, 0) != S_OK || FAILED(mutex->ReleaseSync(1)))
            gap = "AcquireSync or ReleaseSync failed";
        else if (mutex->AcquireSync(0, 0) != static_cast<HRESULT>(WAIT_TIMEOUT))
            gap = "AcquireSync ignores the key";
        if (mutex) mutex->Release();
        texture->Release();
        return gap;
    }

    /// The same on a device of the default adapter.
    inline const char* KeyedMutexGap()
    {
        ID3D11Device* device = nullptr;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device,
                                     nullptr, nullptr)))
            return "no D3D11 device";
        const char* gap = KeyedMutexGap(device);
        device->Release();
        return gap;
    }
}
