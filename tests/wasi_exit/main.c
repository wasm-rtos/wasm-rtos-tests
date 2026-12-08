#include "wasm-rtos/os.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct
{
    uint8_t* d;
    uint32_t n;
} Bin;

static FILE* l;
static int f;

static void ok(int c, const char* s)
{
    printf("%s %s\n", c ? "PASS" : "FAIL", s);
    if (l)
    {
        fprintf(l, "%s %s\n", c ? "PASS" : "FAIL", s);
        fflush(l);
    }
    if (!c)
        f++;
}

static int load(Bin* b)
{
    FILE* x = fopen("wasi_exit.wasm", "rb");
    long n;
    if (!x)
        return 0;
    fseek(x, 0, SEEK_END);
    n = ftell(x);
    rewind(x);
    if (n <= 0)
        return fclose(x), 0;
    b->d = malloc((size_t)n);
    b->n = (uint32_t)n;
    if (!b->d || fread(b->d, 1, (size_t)n, x) != (size_t)n)
    {
        fclose(x);
        free(b->d);
        b->d = NULL;
        return 0;
    }
    fclose(x);
    return 1;
}


static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects, &os_wasi.part};
int main(void)
{
    /* The register loop and paging, as a host adds them (wasm-rtos-vm decisions 29, 30). */
    Bin b = {0};
    OsTaskHandle t = NULL;
    uint32_t i;
    l = fopen("wasi_exit.log", "a");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == OS_STATUS_OK, "initialize OS");
    ok(load(&b), "load wasi_exit.wasm");
    if (b.d)
    {
        ok(os_task_create(&t, b.d, b.n, "_start", "wasi_exit", 65536U, OS_TASK_PRIORITY_NORMAL) == OS_STATUS_OK && t,
           "create WASI task");
        for (i = 0; t && i < 20U && os_task_get_state(t) != OS_TASK_DEAD; i++)
            ok(os_schedule() == OS_STATUS_OK, "schedule WASI task");
        if (t)
        {
            ok(os_task_get_state(t) == OS_TASK_DEAD, "task reaches DEAD");
            ok(os_task_get_exit_reason(t) == OS_TASK_EXIT_EXPLICIT, "WASI task exited explicitly");
            ok(os_task_get_exit_code(t) == 7U, "WASI exit code is 7");
            ok(os_task_delete(t) == OS_STATUS_OK, "delete task");
        }
        free(b.d);
    }
    ok(os_get_task_count() == 0U, "clean OS state");
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
