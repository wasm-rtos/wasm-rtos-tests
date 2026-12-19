#include "wasm-rtos/os.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "os_kernel.h" /* white-box: what the kernel's parts attach */

/*
 * A page store whose slots are a .wasm module (store.wat): an object of kind
 * os_page_io made of its exports (wasm-rtos-vm decisions 68-70). Programs'
 * memory is paged through it as through a native store: at most 8 frames in
 * RAM, the rest in the module's own memory, each frame copied in and out
 * of it. The module runs on a runtime of its own, outside every task.
 */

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

static int load(const char* path, Bin* b)
{
    FILE* x = fopen(path, "rb");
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

#define SLOTS 256U
#define RAM_FRAMES 8U

/* What app_main_big(pages) answers when every word came back. */
static uint32_t expected_sum(uint32_t pages)
{
    uint32_t count = pages * 16384U;
    uint32_t sum = 0U;
    uint32_t i;
    for (i = 0U; i < count; i += 64U)
        sum += ((i * 2654435761U) ^ (i >> 7)) ^ i;
    return sum;
}

static int create(OsTaskHandle* t, Bin* b, const char* entry, uint32_t value)
{
    OsValue arg;
    arg.type = OS_VALUE_TYPE_I32;
    arg.value.i32 = (int32_t)value;
    return os_task_create_with_args(t, b->d, b->n, entry, &arg, 1U, entry, 16U * 1024U, OS_TASK_PRIORITY_NORMAL);
}

static uint32_t g_most_in_ram;

static void run(OsTaskHandle a, OsTaskHandle b)
{
    OsPageStats stats;
    uint32_t i;
    for (i = 0; i < 100000U && (os_task_get_state(a) != OS_TASK_DEAD || (b && os_task_get_state(b) != OS_TASK_DEAD)); i++)
    {
        os_schedule();
        os_page_get_stats(&stats);
        if (stats.ram_frames > g_most_in_ram)
            g_most_in_ram = stats.ram_frames;
    }
}

static uint32_t result_of(OsTaskHandle t)
{
    OsValue v;
    if (!t || os_task_get_state(t) != OS_TASK_DEAD || os_task_get_return_value(t, &v) != 0)
        return 0xFFFFFFFFU;
    return (uint32_t)v.value.i32;
}

/* One of the module's own exports, called by the test: what it counted. */
static uint32_t counted(WmRuntime* runtime, WmInstance* instance, const char* name)
{
    WmExtern e;
    uint32_t result = 0xFFFFFFFFU;
    if (wm_instance_export(instance, name, (uint32_t)strlen(name), &e) != 0 || e.kind != WM_EXTERN_FUNC ||
        wm_call(runtime, e.as.func, NULL, &result) != 0)
        return 0xFFFFFFFFU;
    return result;
}

static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects, &wm_error_texts.part, &hw_error_texts.part,
                                         &os_error_texts.part};

int main(void)
{
    Bin program = {0}, slots = {0};
    WmRuntime* runtime = NULL;
    WmStore* own = NULL;
    WmModule* module = NULL;
    WmInstance* instance = NULL;
    WmWasmObject io;
    OsPageStore store = {&os_page_store, 0U, &io.object, SLOTS, RAM_FRAMES, NULL};
    OsPageStats stats;
    OsTaskHandle t = NULL, u = NULL;
    uint32_t writes, reads;

    l = fopen("page_store_wasm.log", "w");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load("page_store_wasm.wasm", &program) && load("store.wasm", &slots), "load the program and the store module");
    if (!program.d || !slots.d)
        return 1;

    /* The store's module, before any task: its own runtime, its memory never paged (it holds the slots). */
    ok((runtime = wm_runtime_new(NULL, 1024U, 16U)) != NULL && !wm_module_load(&module, NULL, slots.d, slots.n) &&
           (own = wm_store_new(NULL)) != NULL && !wm_instance_new(&instance, own, module, runtime, NULL, NULL),
       "instantiate the store module");
    ok(!wm_object_wasm(&io, &os_page_io, instance, runtime) && io.calls[OS_PAGE_WRITE] && io.calls[OS_PAGE_READ] &&
           !io.calls[OS_PAGE_READ_START] && !io.calls[OS_PAGE_DROP],
       "its exports make the store's slots: write and read, nothing in the background");
    ok(os_page_store_set(&store) == 0, "install it as the page store: 8 frames of RAM, 256 slots");

    /* One program with 256 KiB more memory than RAM holds. */
    ok(create(&t, &program, "app_main_big", 4U) == 0 && t, "create a program that grows by 4 pages");
    run(t, NULL);
    writes = counted(runtime, instance, "writes");
    reads = counted(runtime, instance, "reads");
    ok(result_of(t) == expected_sum(4U), "it reads back everything it wrote");
    ok(writes > 0U && writes != 0xFFFFFFFFU && reads > 0U && reads != 0xFFFFFFFFU,
       "frames went into the module's memory and came back");
    ok(g_most_in_ram <= RAM_FRAMES, "RAM never held more than 8 frames");
    os_task_delete(t);
    os_page_get_stats(&stats);
    ok(stats.reserved_frames == 0U && stats.stored_frames == 0U && stats.ram_frames == 0U,
       "a deleted program leaves no frames, slots or promises");

    /* Two programs share the 8 frames through the same module. */
    ok(create(&t, &program, "app_main_big", 3U) == 0 && create(&u, &program, "app_main_big", 2U) == 0,
       "create two programs");
    run(t, u);
    ok(result_of(t) == expected_sum(3U) && result_of(u) == expected_sum(2U), "both read back what they wrote");
    os_task_delete(t);
    os_task_delete(u);

    os_shutdown();
    wm_object_wasm_free(&io);
    wm_instance_free(instance);
    /* The store's memory goes with the store it was made in. */
    wm_store_free(own);
    wm_module_free(module);
    wm_runtime_free(runtime);
    free(program.d);
    free(slots.d);
    printf("%s\n", f ? "FAILED" : "all passed");
    if (l)
        fclose(l);
    return f != 0;
}
