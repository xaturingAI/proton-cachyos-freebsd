/* Checks which Wine audio driver mmdevapi selects (PLAN.md 36). Plays no
 * sound: it only opens the default render endpoint and prints its id.
 * Run with WINEDEBUG=+mmdevapi and look for 'Selecting driver L"pulse"'.
 * Exit code 0 = an endpoint was found. */
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <stdio.h>

int main(void)
{
    IMMDeviceEnumerator *en;
    IMMDevice *dev;
    WCHAR *id;
    HRESULT hr;

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&en);
    if (FAILED(hr)) { printf("FAIL: no MMDeviceEnumerator %#lx\n", hr); return 1; }
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev);
    if (FAILED(hr)) { printf("FAIL: no default render endpoint %#lx\n", hr); return 1; }
    IMMDevice_GetId(dev, &id);
    printf("default render endpoint: %ls\n", id);
    return 0;
}
