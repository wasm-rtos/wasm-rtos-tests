/*
 * Kernel decision 22: a profile of what runs. The host functions a program
 * imports count their calls and time, named by the import; each slice is
 * timed, and where it stopped is a sample of the program's function; a
 * report gives both and the counts begin again.
 */
#include "wasm-rtos/os.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "os_kernel.h" /* white-box: what the kernel's parts attach */

static FILE* g_log;
static int g_failures;

static void expect(int condition, const char* message)
{
    fprintf(stdout, "%s %s\n", condition ? "PASS" : "FAIL", message);
    fprintf(g_log, "%s %s\n", condition ? "PASS" : "FAIL", message);
    fflush(g_log);
    if (!condition)
        ++g_failures;
}

static uint8_t* load(const char* path, uint32_t* size)
{
    FILE* file = fopen(path, "rb");
    uint8_t* bytes = NULL;
    long length;
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    length = ftell(file);
    rewind(file);
    if (length > 0 && (bytes = (uint8_t*)malloc((size_t)length)) != NULL &&
        fread(bytes, 1U, (size_t)length, file) != (size_t)length)
    {
        free(bytes);
        bytes = NULL;
    }
    fclose(file);
    *size = (uint32_t)length;
    return bytes;
}

/* A clock that moves 1000 units (1 us) a read. */
static uint32_t g_clock;
static uint32_t now(void) { return g_clock += 1000U; }

static char g_report[4096];
static void line(void* context, const char* text)
{
    (void)context;
    strncat(g_report, text, sizeof(g_report) - strlen(g_report) - 2U);
    strcat(g_report, "\n");
}

static OsProfileCall g_calls[16];
static OsProfileSample g_samples[16];


static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects, &os_wasi.part};
int main(void)
{
    OsProfile profile = {&os_profile, now, 1000U, g_calls, 16U, g_samples, 16U};
    OsTaskHandle task = NULL;
    uint32_t size = 0U;
    uint8_t* bytes = NULL;
    const char* yield = NULL;
    unsigned long calls = 0UL;

    g_log = fopen("profile.log", "w");
    if (!g_log)
        return 1;
    expect(os_init(g_parts, WM_COUNT(g_parts)) == OS_STATUS_OK, "initialize OS");
    expect(os_profile_add(NULL) == OS_STATUS_INVALID_ARGUMENT, "a profile needs its clock and tables");
    expect(os_profile_add(&profile) == OS_STATUS_OK, "the profile is added before the program");
    expect((bytes = load("profile.wasm", &size)) != NULL &&
               os_task_create(&task, bytes, size, "app_main", "profiled", 0U, OS_TASK_PRIORITY_NORMAL) == OS_STATUS_OK,
           "the program is created");
    for (int i = 0; i < 1000 && os_task_get_state(task) != OS_TASK_DEAD; ++i)
        (void)os_schedule();
    expect(os_task_get_state(task) == OS_TASK_DEAD, "it runs to its end");

    expect(profile.run > 0U && profile.call_count >= 1U, "slices timed, the import's function kept");
    os_profile_report(line, NULL);
    printf("%s", g_report);
    yield = strstr(g_report, "wasi_snapshot_preview1.sched_yield");
    if (yield != NULL)
        sscanf(yield + strlen("wasi_snapshot_preview1.sched_yield"), " %lu calls", &calls);
    expect(strncmp(g_report, "profile: ", 9U) == 0, "the report begins with the period and the programs' time");
    expect(yield != NULL && calls == 25UL, "WASI's sched_yield, named by its import, called 25 times");
    expect(strstr(g_report, "samples  spin\n") != NULL, "the samples name the program's function spin, after it ended");

    g_report[0] = '\0';
    os_profile_report(line, NULL);
    expect(strstr(g_report, "sched_yield") == NULL && strstr(g_report, "samples") == NULL,
           "after a report the counts begin again: none since");

    os_task_delete(task);
    free(bytes);
    os_shutdown();
    fprintf(g_log, "%s\n", g_failures ? "FAILED" : "all passed");
    fclose(g_log);
    return g_failures != 0;
}
