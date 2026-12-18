/* Regression test for files/patch-server_handle.c (PLAN.md 37).
 * A process that is inside a JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE job and
 * closes the job's last handle must die like on Windows; the wineserver
 * must survive. Unpatched Wine dereferenced the freed handle table and the
 * whole wineserver crashed (SIGSEGV in close_handle), killing every
 * process of the prefix (Farlight 84 matchmaking through Hearth).
 * Usage: job_kill_on_close_self.exe        (parent, runs the check)
 *        job_kill_on_close_self.exe child  (internal)
 * Exit code 0 = pass. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static int child(void)
{
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info = {0};
    HANDLE job = CreateJobObjectA(NULL, NULL);

    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info));
    if (!AssignProcessToJobObject(job, GetCurrentProcess())) return 3;
    CloseHandle(job);   /* Windows: this process is terminated here */
    return 4;           /* reached only if the job did not kill us */
}

int main(int argc, char **argv)
{
    char cmd[MAX_PATH + 16];
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    DWORD code = 0xdead, wait;
    HANDLE ev;

    if (argc > 1 && !strcmp(argv[1], "child")) return child();

    snprintf(cmd, sizeof(cmd), "\"%s\" child", argv[0]);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
    {
        printf("FAIL: CreateProcess %lu\n", GetLastError());
        return 2;
    }
    wait = WaitForSingleObject(pi.hProcess, 20000);
    GetExitCodeProcess(pi.hProcess, &code);
    printf("child wait %lu, exit code %lu (0 = killed by its job, 4 = not killed)\n", wait, code);

    /* Still talking to the wineserver proves it did not crash. */
    ev = CreateEventA(NULL, TRUE, FALSE, "job_kill_on_close_self_probe");
    if (!ev) { printf("FAIL: wineserver gone (CreateEvent %lu)\n", GetLastError()); return 1; }
    if (wait != WAIT_OBJECT_0 || code != 0) { printf("FAIL: child not terminated by its job\n"); return 1; }
    printf("RESULT: PASS\n");
    return 0;
}
