// Exercise the bridge process lifecycle without a GPU or the vendor runtimes.
#include "../fgbridge.c"
#include <stdarg.h>

static void test_log(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    putchar('\n');
}
#define CHECK(c) do { if (!(c)) { printf("FAILED at %d: %s\n", __LINE__, #c); return 1; } } while (0)

static DWORD WINAPI delayed_present(void *unused) {
    (void)unused;
    Sleep(350);
    __atomic_store_n(&g_sh->done, 41, __ATOMIC_RELEASE);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2) {
        if (!strcmp(argv[1], "sleep")) Sleep(10000);
        if (!strcmp(argv[1], "short")) Sleep(100);
        return 0;
    }
    wchar_t exe[MAX_PATH];
    DWORD len = GetModuleFileNameW(NULL, exe, MAX_PATH);
    CHECK(len && len < MAX_PATH);
    FgbShared shared = {0};
    g_log = test_log;
    g_sh = &shared;
    g_live = 1;
    shared.shown = 4700;
    restart_counter();
    CHECK(!shared.shown && fgb_shown() == 4700);
    shared.shown = 5;
    restart_counter();
    CHECK(fgb_shown() == 4705);
    // Exit before signalling ready, then fail to launch at all.
    swprintf(g_cmd, _countof(g_cmd), L"\"%ls\" exit", exe);
    CHECK(!launch_helper(0) && !g_helper && !g_helper_job);
    swprintf(g_cmd, _countof(g_cmd), L"\"%ls.missing\"", exe);
    CHECK(!launch_helper(0) && !g_helper && !g_helper_job);
    swprintf(g_cmd, _countof(g_cmd), L"\"%ls\" short", exe);
    shared.helper_ok = 1;
    CHECK(launch_helper(0));
    start_watchdog();
    CHECK(!pace_previous(1));   // child exits before publishing
    CHECK(retire_helper(2000) && !g_helper && !g_watchdog && !g_helper_job);
    // A helper that reports ready but never finishes its last frame must
    // not reach fence replacement (there is deliberately no GPU here).
    swprintf(g_cmd, _countof(g_cmd), L"\"%ls\" sleep", exe);
    shared.helper_caps = FGB_CAP_RESTART;
    shared.frames = 1;
    CHECK(launch_helper(0));
    CHECK(fgb_restart(1) == -1);
    CHECK(retire_helper(0));
    shared.done = shared.frames = 40;
    CHECK(launch_helper(1));
    CHECK(stall_limit_ms(40) == 15000 && stall_limit_ms(41) == 3000);
    note_first_sr(75);
    note_first_sr(76);
    CHECK(stall_limit_ms(75) == 15000 && stall_limit_ms(76) == 3000);
    HANDLE delayed = CreateThread(NULL, 0, delayed_present, NULL, 0, NULL);
    CHECK(delayed && pace_previous(41) && shared.done == 41);
    CHECK(WaitForSingleObject(delayed, 1000) == WAIT_OBJECT_0);
    CloseHandle(delayed);
    CHECK(retire_helper(0));
    shared.done = shared.frames = 0;
    DWORD before = 0, after = 0;
    for (int i = 0; i < 13; i++) {
        swprintf(g_cmd, _countof(g_cmd), L"\"%ls\" sleep", exe);
        shared.helper_ok = 1;
        CHECK(launch_helper(1));
        CHECK(!wcsstr(g_cmd, L" append"));
        start_watchdog();
        CHECK(g_watchdog && fgb_active());
        Sleep(10);
        CHECK(retire_helper(0));
        CHECK(!g_helper && !g_helper_job && !g_watchdog);
        if (!i) CHECK(GetProcessHandleCount(GetCurrentProcess(), &before));
    }
    CHECK(GetProcessHandleCount(GetCurrentProcess(), &after));
    printf("Handles after warmup: %lu, after 12 restarts: %lu\n", before, after);
    CHECK(after <= before);
    return 0;
}
