/*
 * A task is a store (wasm-rtos decision 18): two processes of one program
 * share its module, charged to neither, and the one that parsed it can go
 * first; a task held to a limit of its linear memory and tables is refused
 * memory.grow past it, alone, while another task grows freely.
 */
#include "wasm-rtos/os.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "os_kernel.h" /* white-box: what the kernel's parts attach */

static FILE* g_log;
static int g_failures;

static void check(int ok, const char* what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (g_log)
    {
        fprintf(g_log, "%s %s\n", ok ? "PASS" : "FAIL", what);
        fflush(g_log);
    }
    g_failures += !ok;
}

static uint8_t* load(uint32_t* size)
{
    FILE* file = fopen("task_store.wasm", "rb");
    uint8_t* bytes = (uint8_t*)malloc(4096);
    *size = file && bytes ? (uint32_t)fread(bytes, 1, 4096, file) : 0U;
    if (file)
        fclose(file);
    return bytes;
}

/* What the task returned: the pages its memory grew by. */
static int32_t run_to_end(OsTaskHandle task)
{
    OsValue value;
    for (uint32_t i = 0; task && i < 1000U && os_task_get_state(task) != OS_TASK_DEAD; ++i)
        os_schedule();
    if (!task || os_task_get_state(task) != OS_TASK_DEAD || os_task_get_return_value(task, &value) != OS_STATUS_OK)
        return -1;
    return (int32_t)value.value.i32;
}

static OsTaskMemoryUsage usage_of(OsTaskHandle task)
{
    OsTaskMemoryUsage usage = {0};
    os_task_get_memory_usage(task, &usage);
    return usage;
}

static uint32_t interpreter_bytes(OsTaskHandle task) { return usage_of(task).interpreter_bytes; }

static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects};

int main(void)
{
    uint32_t size = 0;
    uint8_t* bytes = load(&size);
    OsTaskHandle a = NULL, b = NULL, own = NULL, limited = NULL, free_one = NULL;

    g_log = fopen("task_store.log", "w");
    check(size > 0U && os_init(g_parts, WM_COUNT(g_parts)) == OS_STATUS_OK, "the program, and the kernel");
    os_processes_add();

    /* Two processes of one program: one module, the engine's, charged to neither. */
    check(os_task_spawn(&a, bytes, size, NULL, 0, 0, 0) == OS_STATUS_OK &&
              os_task_spawn(&b, bytes, size, NULL, 0, 0, 0) == OS_STATUS_OK && os_get_program_count() == 1U,
          "two processes of one program, one program loaded");
    check(os_task_create(&own, bytes, size, "app_main", "own", 0U, OS_TASK_PRIORITY_NORMAL) == OS_STATUS_OK &&
              interpreter_bytes(own) > interpreter_bytes(b),
          "a task that parsed the module for itself is charged for it; a process of the program is not");
    /* The one that parsed the shared module goes first: the other's module and account stay whole. */
    check(a && os_task_delete(a) == OS_STATUS_OK, "the process that parsed the program's module deleted first");
    check(run_to_end(b) == 63 && os_task_delete(b) == OS_STATUS_OK, "the other runs to its end and is deleted");
    check(run_to_end(own) == 63, "the task with its own module too");
    os_task_delete(own);

    /* A memory limit: memory.grow past it is refused for that task alone. */
    check(os_task_create(&limited, bytes, size, "app_main", "limited", 0U, OS_TASK_PRIORITY_NORMAL) == OS_STATUS_OK &&
              os_task_create(&free_one, bytes, size, "app_main", "free", 0U, OS_TASK_PRIORITY_NORMAL) == OS_STATUS_OK,
          "two tasks of the program");
    check(os_task_set_memory_limit(NULL, 1U) == OS_STATUS_INVALID_ARGUMENT &&
              os_task_set_memory_limit(limited, usage_of(limited).linear_memory_bytes + 3U * 65536U) == OS_STATUS_OK,
          "a limit of its memory and three pages more for one of them");
    check(run_to_end(limited) == 3, "it grows by three pages, then memory.grow gives -1");
    check(run_to_end(free_one) == 63, "the other grows by all 63");
    check(os_task_get_state(limited) == OS_TASK_DEAD && os_task_get_exit_reason(limited) == OS_TASK_EXIT_RETURNED,
          "the limited one ended as it chose: refused memory, not killed");
    os_task_delete(limited);
    os_task_delete(free_one);

    os_shutdown();
    free(bytes);
    printf("%s\n", g_failures ? "FAILED" : "all passed");
    if (g_log)
        fclose(g_log);
    return g_failures != 0;
}
