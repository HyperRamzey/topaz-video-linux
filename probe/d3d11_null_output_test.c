/* Self-checking test for D3D11 NULL-output resource creation.
 *
 * D3D11 documents that CreateBuffer, CreateTexture1D, CreateTexture2D and
 * CreateTexture3D accept ppResource == NULL to validate the description and
 * return S_FALSE (and create nothing). Wine 11.22 instead creates the
 * resource and stores through the NULL output pointer, so the first NULL
 * call faults on write to address 0.
 *
 * The test checks both sides of the contract:
 *   - NULL output pointer  -> S_FALSE
 *   - real output pointer  -> S_OK and a usable object
 *
 * Build:
 *   x86_64-w64-mingw32-gcc -O1 -o d3d11_null_output_test.exe \
 *       d3d11_null_output_test.c -ld3d11
 * Run (clean prefix):
 *   WINEPREFIX=/tmp/wine-d3d11-test wine d3d11_null_output_test.exe
 *
 * Expected on Windows and on patched Wine: every line PASS, exit status 0.
 * Unpatched Wine crashes inside d3d11.dll before the first NULL check returns.
 */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>

static unsigned int checks;
static unsigned int failures;

static void check(const char *what, HRESULT hr, HRESULT expected)
{
    int pass = hr == expected;

    checks++;
    printf("%-28s hr=%#010lx expected=%#010lx %s\n",
           what, (unsigned long)hr, (unsigned long)expected, pass ? "PASS" : "FAIL");
    if (!pass)
        failures++;
}

int main(void)
{
    ID3D11Device *device = NULL;
    ID3D11Buffer *buffer = NULL;
    ID3D11Texture1D *texture1d = NULL;
    ID3D11Texture2D *texture2d = NULL;
    ID3D11Texture3D *texture3d = NULL;
    D3D11_BUFFER_DESC buffer_desc = {0};
    D3D11_TEXTURE1D_DESC texture1d_desc = {0};
    D3D11_TEXTURE2D_DESC texture2d_desc = {0};
    D3D11_TEXTURE3D_DESC texture3d_desc = {0};
    HRESULT hr;

    /* Unbuffered so the unpatched crash loses nothing already reported. */
    setvbuf(stdout, NULL, _IONBF, 0);

    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0,
            D3D11_SDK_VERSION, &device, NULL, NULL);
    check("D3D11CreateDevice", hr, S_OK);
    if (FAILED(hr))
        goto done;

    buffer_desc.ByteWidth = 256;
    buffer_desc.Usage = D3D11_USAGE_DEFAULT;
    buffer_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;

    texture1d_desc.Width = 64;
    texture1d_desc.MipLevels = 1;
    texture1d_desc.ArraySize = 1;
    texture1d_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture1d_desc.Usage = D3D11_USAGE_DEFAULT;
    texture1d_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    texture2d_desc.Width = 64;
    texture2d_desc.Height = 64;
    texture2d_desc.MipLevels = 1;
    texture2d_desc.ArraySize = 1;
    texture2d_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture2d_desc.SampleDesc.Count = 1;
    texture2d_desc.Usage = D3D11_USAGE_DEFAULT;
    texture2d_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    texture3d_desc.Width = 64;
    texture3d_desc.Height = 64;
    texture3d_desc.Depth = 4;
    texture3d_desc.MipLevels = 1;
    texture3d_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture3d_desc.Usage = D3D11_USAGE_DEFAULT;
    texture3d_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    /* Documentation says a NULL output pointer validates the description
     * only and returns S_FALSE. Unpatched Wine crashes on the first one. */
    check("CreateBuffer(NULL out)",
          ID3D11Device_CreateBuffer(device, &buffer_desc, NULL, NULL), S_FALSE);
    check("CreateTexture1D(NULL out)",
          ID3D11Device_CreateTexture1D(device, &texture1d_desc, NULL, NULL), S_FALSE);
    check("CreateTexture2D(NULL out)",
          ID3D11Device_CreateTexture2D(device, &texture2d_desc, NULL, NULL), S_FALSE);
    check("CreateTexture3D(NULL out)",
          ID3D11Device_CreateTexture3D(device, &texture3d_desc, NULL, NULL), S_FALSE);

    /* The same descriptions must still create real resources. */
    check("CreateBuffer(valid out)",
          ID3D11Device_CreateBuffer(device, &buffer_desc, NULL, &buffer), S_OK);
    check("CreateTexture1D(valid out)",
          ID3D11Device_CreateTexture1D(device, &texture1d_desc, NULL, &texture1d), S_OK);
    check("CreateTexture2D(valid out)",
          ID3D11Device_CreateTexture2D(device, &texture2d_desc, NULL, &texture2d), S_OK);
    check("CreateTexture3D(valid out)",
          ID3D11Device_CreateTexture3D(device, &texture3d_desc, NULL, &texture3d), S_OK);

    if (buffer)
        ID3D11Buffer_Release(buffer);
    if (texture1d)
        ID3D11Texture1D_Release(texture1d);
    if (texture2d)
        ID3D11Texture2D_Release(texture2d);
    if (texture3d)
        ID3D11Texture3D_Release(texture3d);

done:
    if (device)
        ID3D11Device_Release(device);
    printf("%u check(s), %u failure(s)\n", checks, failures);
    return failures ? 1 : 0;
}
