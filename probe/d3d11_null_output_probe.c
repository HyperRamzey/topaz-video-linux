/* Minimal reproducer for the Wine d3d11 NULL-output crash.
 *
 * D3D11 documents that the resource-creation methods accept ppResource == NULL
 * to validate the description only, in which case they return S_FALSE and
 * create nothing. Wine 11.22 dereferences the NULL out pointer after a
 * successful creation and takes an access violation inside
 * d3d11_device_CreateTexture2D.
 *
 * Build: x86_64-w64-mingw32-gcc -O1 -o d3d11_null_output_probe.exe \
 *            d3d11_null_output_probe.c -ld3d11
 * Run:   wine d3d11_null_output_probe.exe
 * Expect on a conforming implementation: S_FALSE (0x1) for every line.
 */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>

int main(void)
{
    ID3D11Device *device;
    D3D11_BUFFER_DESC bd = {0};
    D3D11_TEXTURE1D_DESC t1 = {0};
    D3D11_TEXTURE2D_DESC t2 = {0};
    D3D11_TEXTURE3D_DESC t3 = {0};
    HRESULT hr;

    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0,
            D3D11_SDK_VERSION, &device, NULL, NULL);
    printf("D3D11CreateDevice = %#lx\n", hr);
    if (FAILED(hr))
        return 1;

    bd.ByteWidth = 256;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    hr = ID3D11Device_CreateBuffer(device, &bd, NULL, NULL);
    printf("CreateBuffer(NULL)    = %#lx\n", hr);

    t1.Width = 64;
    t1.MipLevels = 1;
    t1.ArraySize = 1;
    t1.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    t1.Usage = D3D11_USAGE_DEFAULT;
    t1.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    hr = ID3D11Device_CreateTexture1D(device, &t1, NULL, NULL);
    printf("CreateTexture1D(NULL) = %#lx\n", hr);

    t2.Width = 64;
    t2.Height = 64;
    t2.MipLevels = 1;
    t2.ArraySize = 1;
    t2.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    t2.SampleDesc.Count = 1;
    t2.Usage = D3D11_USAGE_DEFAULT;
    t2.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    hr = ID3D11Device_CreateTexture2D(device, &t2, NULL, NULL);
    printf("CreateTexture2D(NULL) = %#lx\n", hr);

    t3.Width = 64;
    t3.Height = 64;
    t3.Depth = 1;
    t3.MipLevels = 1;
    t3.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    t3.Usage = D3D11_USAGE_DEFAULT;
    t3.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    hr = ID3D11Device_CreateTexture3D(device, &t3, NULL, NULL);
    printf("CreateTexture3D(NULL) = %#lx\n", hr);

    ID3D11Device_Release(device);
    return 0;
}
