/* SPDX-License-Identifier: MIT */

#include <d3d11_4.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;

/* Run in a Windows guest with the driver under test installed. Two devices
 * share a texture. Once the writer's monitored fence retires, every pixel
 * the reader copies out of that texture must have the new color. */
#define CHECK(call) do { \
    HRESULT hr = (call); \
    if (FAILED(hr)) { std::fprintf(stderr, "%s: %#lx\n", #call, (unsigned long)hr); return 1; } \
} while (0)

int main()
{
    ComPtr<ID3D11Device> writer, reader;
    ComPtr<ID3D11DeviceContext> write, read;
    CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                            D3D11_SDK_VERSION, &writer, nullptr, &write));
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC ad;
    CHECK(writer.As(&dxgi));
    CHECK(dxgi->GetAdapter(&adapter));
    CHECK(adapter->GetDesc(&ad));
    if (ad.VendorId != 0x1af4 || ad.DeviceId != 0x1050) {
        std::puts("Requires the Triton adapter");
        return 77;
    }
    CHECK(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                            D3D11_SDK_VERSION, &reader, nullptr, &read));

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = 1024;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    ComPtr<ID3D11Texture2D> texture, opened, staging;
    ComPtr<ID3D11RenderTargetView> target;
    CHECK(writer->CreateTexture2D(&desc, nullptr, &texture));
    CHECK(writer->CreateRenderTargetView(texture.Get(), nullptr, &target));
    ComPtr<IDXGIResource> resource;
    HANDLE shared;
    CHECK(texture.As(&resource));
    CHECK(resource->GetSharedHandle(&shared));
    CHECK(reader->OpenSharedResource(shared, IID_PPV_ARGS(&opened)));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(reader->CreateTexture2D(&desc, nullptr, &staging));

    ComPtr<ID3D11Device5> device5;
    ComPtr<ID3D11DeviceContext4> context4;
    ComPtr<ID3D11Fence> fence;
    CHECK(writer.As(&device5));
    CHECK(write.As(&context4));
    CHECK(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));

    const float colors[][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}};
    const unsigned char bgra[][4] = {{0, 0, 255, 255}, {0, 255, 0, 255}};
    unsigned wrong = 0;
    const unsigned trials = 192;
    for (unsigned i = 0; i < trials; ++i) {
        const unsigned color = i % 2;
        write->ClearRenderTargetView(target.Get(), colors[color]);
        CHECK(context4->Signal(fence.Get(), i + 1));
        write->Flush();
        const ULONGLONG start = GetTickCount64();
        while (fence->GetCompletedValue() < i + 1) {
            if (GetTickCount64() - start > 5000) {
                std::fprintf(stderr, "GPU fence timed out at %u\n", i + 1);
                return 1;
            }
            Sleep(0);
        }
        CHECK(writer->GetDeviceRemovedReason());
        read->CopyResource(staging.Get(), opened.Get());
        D3D11_MAPPED_SUBRESOURCE map;
        CHECK(read->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
        bool mismatch = false;
        for (unsigned y = 0; y < desc.Height && !mismatch; y += 67) {
            auto row = static_cast<const unsigned char *>(map.pData) + y * map.RowPitch;
            for (unsigned x = 0; x < desc.Width; x += 67) {
                if (std::memcmp(row + x * 4, bgra[color], 4)) {
                    mismatch = true;
                    break;
                }
            }
        }
        read->Unmap(staging.Get(), 0);
        wrong += mismatch;
    }
    std::printf("%u/%u reads returned stale pixels after fence completion\n", wrong, trials);
    return wrong != 0;
}
