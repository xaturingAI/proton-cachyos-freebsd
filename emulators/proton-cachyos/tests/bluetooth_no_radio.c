/* Test (PLAN 84): Bluetooth on FreeBSD (no BlueZ) looks like Windows with no
 * adapter.  Before package _43 winebth.sys failed DriverEntry at every Wine
 * start ("err:ntoskrnl:ZwLoadDriver failed to create driver ...winebth:
 * c00000e5"); now the driver loads with no radios:
 *  - the winebth service is RUNNING (it was STOPPED: the driver failed);
 *  - BluetoothFindFirstRadio: NULL with ERROR_NO_MORE_ITEMS, the answer of
 *    a Windows PC without Bluetooth.
 * Run: WINEDEBUG=err+all wine bluetooth_no_radio.exe 2>&1 | grep -c winebth
 *   want: PASS and no winebth error line. */
#include <windows.h>
#include <bthsdpdef.h>      /* SDP types bluetoothapis.h needs */
#include <bluetoothapis.h>
#include <stdio.h>

int main(void)
{
    BLUETOOTH_FIND_RADIO_PARAMS params = { sizeof(params) };
    SC_HANDLE scm, svc;
    SERVICE_STATUS st = {0};
    HANDLE radio = NULL;
    HBLUETOOTH_RADIO_FIND find;
    DWORD err;
    BOOL ok = TRUE;

    Sleep(2000);   /* let plug-and-play start the drivers */
    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    svc = scm ? OpenServiceW(scm, L"winebth", SERVICE_QUERY_STATUS) : NULL;
    if (svc && QueryServiceStatus(svc, &st))
        printf("winebth service state %lu (want %u RUNNING)\n", st.dwCurrentState, SERVICE_RUNNING);
    else
        printf("winebth service: cannot query, error %lu\n", GetLastError());
    ok &= st.dwCurrentState == SERVICE_RUNNING;

    find = BluetoothFindFirstRadio(&params, &radio);
    err = GetLastError();
    printf("BluetoothFindFirstRadio: %s, error %lu (want none, %u ERROR_NO_MORE_ITEMS)\n",
           find ? "found a radio" : "none", find ? 0 : err, ERROR_NO_MORE_ITEMS);
    ok &= !find && err == ERROR_NO_MORE_ITEMS;
    if (find) { CloseHandle(radio); BluetoothFindRadioClose(find); }

    puts(ok ? "PASS" : "FAIL");
    return !ok;
}
