#include "wasm-rtos/os.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    FILE* x = fopen("missing_import_detail.wasm", "rb");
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

static void run_until_dead(OsTaskHandle t)
{
    uint32_t i;
    for (i = 0; t && i < 50U && os_task_get_state(t) != OS_TASK_DEAD; i++)
        os_schedule();
}

static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects, &wm_error_texts.part, &hw_error_texts.part,
                                         &os_error_texts.part};

int main(void)
{
    Bin b = {0};
    OsTaskHandle t = NULL;
    l = fopen("missing_import_detail.log", "a");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load(&b), "load missing_import_detail.wasm");
    if (b.d)
    {
        const char* result;
        ok(os_task_create(&t, b.d, b.n, "app_main", "missing_import_detail", 65536U, OS_TASK_PRIORITY_NORMAL) == -WM_EBADPROGRAM,
           "module with unreachable missing imports is rejected at load");
        ok(t == NULL, "failed creation returns null task");
        ok(strcmp(os_get_last_error_phase(), "check_imports") == 0, "diagnostic phase is check_imports");
        ok(os_get_last_error_task_name() != NULL && strcmp(os_get_last_error_task_name(), "missing_import_detail") == 0,
           "diagnostic names the task");
        result = os_get_last_error_result();
        printf("result: %s\n", result ? result : "(null)");
        ok(result != NULL && strncmp(result, "missing import env.", 19) == 0, "diagnostic names a missing env import");
        ok(result != NULL && (strstr(result, "first_missing_import") != NULL || strstr(result, "second_missing_import") != NULL),
           "diagnostic names one of the missing imports");
        ok(result != NULL && strstr(result, "(+1 more)") != NULL, "diagnostic counts the other missing import");
        ok(os_get_task_count() == 0U, "failed task was not inserted");
        free(b.d);
    }
    ok(os_get_task_count() == 0U, "clean OS state");
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
