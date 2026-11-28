/* What does wine's DXGI report for the adapter? The app matches adapters to
 * CUDA devices, so VendorId/DeviceId must be real for that match to work. */
#include <stdio.h>
#include <windows.h>
#include <dxgi1_6.h>

int main(void)
{
    IDXGIFactory1 *factory = NULL;
    HRESULT hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory);
    printf("CreateDXGIFactory1 -> 0x%08lx\n", (unsigned long)hr);
    if (FAILED(hr)) return 1;

    for (UINT i = 0; ; i++)
    {
        IDXGIAdapter1 *adapter = NULL;
        if (factory->lpVtbl->EnumAdapters1(factory, i, &adapter) != S_OK) break;
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(adapter->lpVtbl->GetDesc1(adapter, &d)))
            printf("adapter %u: vendor=%04x device=%04x subsys=%08x rev=%02x vram=%llu MB flags=0x%x name=%ls\n",
                   i, d.VendorId, d.DeviceId, d.SubSysId, d.Revision,
                   (unsigned long long)d.DedicatedVideoMemory / (1024*1024), d.Flags, d.Description);
        adapter->lpVtbl->Release(adapter);
    }

    return 0;
}
