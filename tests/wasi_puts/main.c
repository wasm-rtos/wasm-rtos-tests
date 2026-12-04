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
    FILE* x = fopen("wasi_puts.wasm", "rb");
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
        return 0;
    }
    fclose(x);
    return 1;
}

int main(void)
{
    /* The register loop and paging, as a host adds them (wasm-rtos-vm decisions 29, 30). */
    wm_fast_add();
    wm_paging_add();
    Bin b = {0};
    OsTaskHandle t = NULL;
    uint32_t i;
    l = fopen("wasi_puts.log", "a");
    ok(load(&b), "load wasi_puts.wasm");
    /* WASI is a table the host adds (kernel decision 20): not added, a WASI program's imports are missing. */
    ok(os_init() == OS_STATUS_OK, "initialize OS without WASI");
    if (b.d)
    {
        ok(os_task_create(&t, b.d, b.n, "_start", "wasi_puts", 65536U, OS_TASK_PRIORITY_NORMAL) != OS_STATUS_OK,
           "without os_wasi added, a WASI program does not load");
        os_task_delete(t);
        t = NULL;
    }
    ok(os_init() == OS_STATUS_OK && os_import_add(&os_wasi) == OS_STATUS_OK, "initialize OS with WASI");
    if (b.d)
    {
        ok(os_task_create(&t, b.d, b.n, "_start", "wasi_puts", 65536U, OS_TASK_PRIORITY_NORMAL) == OS_STATUS_OK && t,
           "create WASI task");
        for (i = 0; t && i < 20U && os_task_get_state(t) != OS_TASK_DEAD; i++)
            ok(os_schedule() == OS_STATUS_OK, "schedule WASI task");
        if (t)
        {
            ok(os_task_get_state(t) == OS_TASK_DEAD, "task reaches DEAD");
            ok(os_task_get_exit_reason(t) == OS_TASK_EXIT_RETURNED, "WASI task returned normally");
            ok(os_task_get_exit_code(t) == 0U, "WASI task returned zero");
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
