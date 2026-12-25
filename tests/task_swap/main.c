#include "wasm-rtos/os.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "os_kernel.h" /* white-box: what the kernel's parts attach */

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
    FILE* x = fopen("task_swap.wasm", "rb");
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

/* Swap storage in RAM, one image per task, with failures on request. */
/* The page store: slots in host memory, standing in for an SD card or external RAM. */
#define SLOTS 256U
static uint8_t g_slots[SLOTS][4096];
static int g_fail_write;
static int g_fail_read;

static int64_t store_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    uint32_t slot = args[0];
    const void* frame = wm_args_pointer(args + 1);
    (void)self, (void)method;
    if (g_fail_write || slot >= SLOTS)
        return -WM_EIO;
    memcpy(g_slots[slot], frame, 4096U);
    return 0;
}

static int64_t store_read(const WmObject* self, uint32_t method, const uint32_t* args)
{
    uint32_t slot = args[0];
    void* frame = wm_args_pointer(args + 1);
    (void)self, (void)method;
    if (g_fail_read || slot >= SLOTS)
        return -WM_EIO;
    memcpy(frame, g_slots[slot], 4096U);
    return 0;
}

static const WmMethodCall store_calls[] = {store_write, store_read, NULL, NULL, NULL, NULL};
static const WmObject store_io = {&os_page_io, store_calls};

/* The engine's heap, counted, with a limit the test sets: what a board short of RAM gives. */
static size_t g_heap_used;
static size_t g_heap_limit = SIZE_MAX;

static void* heap(void* ptr, size_t size)
{
    size_t* block = ptr != NULL ? (size_t*)ptr - 2 : NULL;
    size_t old = block != NULL ? block[0] : 0U;
    if (size == 0U)
    {
        g_heap_used -= old;
        free(block);
        return NULL;
    }
    if (size > old && g_heap_used + (size - old) > g_heap_limit)
        return NULL;
    block = (size_t*)realloc(block, size + 2U * sizeof(size_t));
    if (block == NULL)
        return NULL;
    g_heap_used = g_heap_used - old + size;
    block[0] = size;
    return block + 2;
}

static OsPageStats page_stats(void)
{
    OsPageStats stats;
    os_page_get_stats(&stats);
    return stats;
}

static OsTaskHandle create(Bin* b, const char* entry)
{
    OsTaskHandle t = NULL;
    if (os_task_create(&t, b->d, b->n, entry, entry, 0U, OS_TASK_PRIORITY_NORMAL) != 0)
        return NULL;
    return t;
}

static int32_t run_to_result(OsTaskHandle t)
{
    OsValue v;
    uint32_t i;
    for (i = 0; t && i < 200000U && os_task_get_state(t) != OS_TASK_DEAD; i++)
        os_schedule();
    if (!t || os_task_get_state(t) != OS_TASK_DEAD || os_task_get_return_value(t, &v) != 0)
        return -100000;
    return (int32_t)v.value.i32;
}

/* Run until the task blocks in its wait. */
static void run_until_waiting(OsTaskHandle t)
{
    uint32_t i;
    for (i = 0; t && i < 10000U && os_task_get_state(t) == OS_TASK_READY; i++)
        os_schedule();
}

static OsTaskMemoryUsage usage_of(OsTaskHandle t)
{
    OsTaskMemoryUsage u;
    memset(&u, 0, sizeof(u));
    os_task_get_memory_usage(t, &u);
    return u;
}



/* The counting heap first: an allocator comes before anything is made. */
static const WmAllocatorPart g_heap = {&wm_allocator, heap};
static const WmPart* const g_parts[] = {&g_heap.part, &LOOP, &wm_paging, &os_all_objects, &os_wasi.part};

int main(void)
{
    static const OsPageStore store = { &os_page_store, 0U, &store_io, SLOTS, 64U, NULL };
    Bin b = {0};
    OsTaskHandle t = NULL;
    OsTaskMemoryUsage before;
    OsTaskMemoryUsage after;
    uint8_t byte = 0U;
    uint32_t expected = 0U;
    uint32_t swaps = 0U;

    l = fopen("task_swap.log", "w");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load(&b), "load task_swap.wasm");
    if (!b.d)
        return 1;

    t = create(&b, "app_main_sleeper");
    run_until_waiting(t);
    ok(os_task_swap_out(t) == -WM_EUNSUPPORTED, "without a page store nothing is swapped");
    os_task_delete(t);
    ok(os_page_store_set(&store) == 0, "install a page store");

    /* A sleeping task leaves RAM and comes back when it wakes. */
    t = create(&b, "app_main_sleeper");
    run_until_waiting(t);
    ok(os_task_get_state(t) == OS_TASK_WAITING, "the sleeper filled its memory and sleeps");
    before = usage_of(t);
    ok(os_task_swap_out(t) == 0 && os_task_is_swapped(t), "swap the sleeping task out");
    after = usage_of(t);
    printf("     before: %u bytes in RAM; after: %u bytes in RAM, %u of state in the store\n", before.total_bytes,
           after.total_bytes, after.swap_bytes);
    ok(after.resident_memory_bytes == 0U && after.stack_bytes == 0U && after.code_bytes == 0U,
       "its stack and code are freed, and none of its memory stays in RAM");
    ok(after.stored_memory_bytes > 0U && after.linear_memory_bytes == before.linear_memory_bytes,
       "its memory is kept, in the page store");
    ok(after.swap_bytes > 0U && after.swap_bytes < before.linear_memory_bytes / 2U, "its state is small beside the memory");
    ok(os_task_get_state(t) == OS_TASK_WAITING, "it is still waiting");
    ok(os_task_read_memory(t, 0U, &byte, 1U) == 0, "its memory can be read while swapped out");
    ok(os_task_get_snapshot_size(t, &expected) == -WM_EBUSY, "but it cannot be snapshotted");
    os_tick(100U);
    ok(os_task_get_state(t) == OS_TASK_READY && os_task_is_swapped(t), "it wakes while swapped out");
    ok(run_to_result(t) == 1, "it comes back by itself and finds its memory intact");
    ok(!os_task_is_swapped(t) && usage_of(t).swap_bytes == 0U, "its state leaves the store once it is back");
    os_task_delete(t);

    /* A wait that delivers data while the task is out. */
    {
        OsQueueHandle queue = NULL;
        uint32_t item = 4242U;
        ok(os_queue_create(&queue, sizeof(item), 1U) == 0 && os_queue_set_name(queue, "inbox") == 0,
           "create the host's inbox");
        t = create(&b, "app_main_receiver");
        run_until_waiting(t);
        ok(os_task_get_state(t) == OS_TASK_WAITING && os_task_swap_out(t) == 0,
           "swap out a task waiting for the queue");
        ok(os_queue_send(queue, &item) == 0 && os_task_get_state(t) == OS_TASK_READY,
           "an item sent meanwhile ends its wait, straight into its memory");
        ok(os_task_swap_in(t) == 0 && !os_task_is_swapped(t), "bring it back explicitly");
        ok(run_to_result(t) == 4242, "the item reached its memory and the receive returned 0");
        os_task_delete(t);
        os_queue_delete(queue);
    }

    /* Paused, swapped out, resumed: the program carries on from where it was. */
    t = create(&b, "app_main_sleeper");
    run_until_waiting(t);
    ok(os_task_suspend(t) == 0 && os_task_swap_out(t) == 0,
       "pause a sleeping task and swap it out");
    ok(os_task_get_state(t) == OS_TASK_SUSPENDED && os_task_is_swapped(t), "it stays paused, out of RAM");
    ok(os_task_resume(t) == 0 && run_to_result(t) == 1, "resumed, it comes back and finishes");
    os_task_delete(t);

    /* A long computation swapped out between every slice. */
    t = create(&b, "app_main_worker");
    expected = (uint32_t)run_to_result(t);
    os_task_delete(t);
    t = create(&b, "app_main_worker");
    ok(os_task_swap_out(t) == 0 && usage_of(t).swap_bytes == 0U,
       "a task that has not started leaves without a state");
    while (os_task_get_state(t) != OS_TASK_DEAD && swaps < 100000U)
    {
        os_schedule();
        if (os_task_get_state(t) != OS_TASK_DEAD && os_task_swap_out(t) == 0)
            ++swaps;
    }
    printf("     swapped out %u times\n", swaps);
    ok(swaps > 3U && (uint32_t)run_to_result(t) == expected, "the result is the same as without swapping");
    os_task_delete(t);

    /*
     * Short of heap to come back (decision 19): the task waits swapped out,
     * a task left alone leaves RAM for it, RAM a task gives up wakes it.
     */
    {
        OsQueueHandle queue = NULL;
        OsTaskHandle receiver = NULL;
        OsTaskHandle other = NULL;
        OsTaskHandle second = NULL;
        size_t in_ram = 0U;
        size_t needs = 0U;
        uint32_t i = 0U;
        uint32_t item = 7U;

        os_queue_create(&queue, sizeof(item), 1U);
        os_queue_set_name(queue, "inbox");
        t = create(&b, "app_main_sleeper");
        run_until_waiting(t);
        in_ram = g_heap_used;
        ok(os_task_swap_out(t) == 0, "a sleeper swapped out");
        needs = in_ram - g_heap_used;
        printf("     the sleeper takes %u bytes of heap in RAM\n", (unsigned)needs);
        g_heap_limit = g_heap_used + needs / 2U;
        os_tick(100U);
        for (i = 0U; i < 10U; i++)
            os_schedule();
        ok(os_task_get_state(t) == OS_TASK_WAITING && os_task_is_swapped(t),
           "with no room to come back it waits, swapped out, and does not end");
        ok(os_schedule() == -WM_EEMPTY, "and takes no slices while it waits");
        os_memory_freed();
        ok(os_task_get_state(t) == OS_TASK_READY, "the host saying it gave RAM up wakes it");
        for (i = 0U; i < 10U; i++)
            os_schedule();
        ok(os_task_get_state(t) == OS_TASK_WAITING && os_task_is_swapped(t), "still short, it tries and waits again");
        g_heap_limit = SIZE_MAX;
        /*
         * Coming back takes more than the task holds once back (its state is
         * read too): two copies of it, run to their wait, are room enough.
         */
        other = create(&b, "app_main_sleeper");
        second = create(&b, "app_main_sleeper");
        run_until_waiting(other);
        run_until_waiting(second);
        g_heap_limit = g_heap_used;
        os_task_delete(second);
        os_task_delete(other);
        ok(os_task_get_state(t) == OS_TASK_READY, "tasks deleted give their RAM up and wake it");
        ok(run_to_result(t) == 1, "it comes back and finds its memory intact");
        os_task_delete(t);
        g_heap_limit = SIZE_MAX;

        /* Short at every step of the build (runtime, module, instance, state): never ends, always comes back. */
        {
            uint32_t ended = 0U;
            uint32_t back = 0U;
            for (i = 0U; i < 32U; i++)
            {
                t = create(&b, "app_main_sleeper");
                run_until_waiting(t);
                if (os_task_swap_out(t) == 0)
                {
                    uint32_t k = 0U;
                    g_heap_limit = g_heap_used + needs * i / 32U;
                    os_tick(100U);
                    for (k = 0U; k < 5U; k++)
                        os_schedule();
                    ended += os_task_get_state(t) == OS_TASK_DEAD;
                    g_heap_limit = SIZE_MAX;
                    os_task_delete(create(&b, "app_main_sleeper"));
                    back += run_to_result(t) == 1;
                }
                os_task_delete(t);
            }
            printf("     32 limits: %u ended, %u came back\n", ended, back);
            ok(ended == 0U && back == 32U, "short at any step of coming back, it never ends and comes back once there is room");
        }

        /*
         * The same with a task left alone beside it (waiting with no deadline):
         * short at any step, the state read back and its code included, room
         * is made by swapping that one out, its state through a frame made as
         * the programs' are (decision 19). Where even that finds no room the
         * sleeper waits; it never ends, and it comes back.
         */
        {
            uint32_t waited = 0U;
            uint32_t ended = 0U;
            uint32_t back = 0U;
            uint32_t made_room = 0U;
            for (i = 4U; i < 32U; i++)
            {
                receiver = create(&b, "app_main_receiver");
                run_until_waiting(receiver);
                t = create(&b, "app_main_sleeper");
                run_until_waiting(t);
                if (os_task_swap_out(t) == 0)
                {
                    uint32_t k = 0U;
                    /* 1 to 28 KiB free: what making room takes is in bytes, not in parts of a task. */
                    g_heap_limit = g_heap_used + 1024U * (i - 3U);
                    os_tick(100U);
                    for (k = 0U; k < 20U && os_task_get_state(t) != OS_TASK_DEAD; k++)
                        os_schedule();
                    waited += os_task_get_state(t) == OS_TASK_WAITING;
                    made_room += os_task_is_swapped(receiver);
                    ended += os_task_get_state(t) == OS_TASK_DEAD && os_task_get_error(t) != NULL;
                    g_heap_limit = SIZE_MAX;
                    os_task_delete(create(&b, "app_main_sleeper"));
                    back += run_to_result(t) == 1;
                }
                os_task_delete(t);
                os_task_delete(receiver);
            }
            printf("     28 limits beside a task left alone: %u waited, %u ended, %u came back, %u swapped the other out\n",
                   waited, ended, back, made_room);
            ok(ended == 0U && back == 28U && waited < 28U && made_room > 0U,
               "short at any step beside a task left alone, it never ends and comes back, the other leaving RAM for it");
        }

        /* Two waiting for room do not wake each other. */
        t = create(&b, "app_main_sleeper");
        other = create(&b, "app_main_sleeper");
        run_until_waiting(t);
        run_until_waiting(other);
        ok(os_task_swap_out(t) == 0 && os_task_swap_out(other) == 0, "two sleepers swapped out");
        g_heap_limit = g_heap_used + needs / 2U;
        os_tick(100U);
        for (i = 0U; i < 10U && os_schedule() != -WM_EEMPTY; i++)
            ;
        ok(i < 10U && os_task_get_state(t) == OS_TASK_WAITING && os_task_get_state(other) == OS_TASK_WAITING,
           "both wait for room, and neither wakes the other");
        g_heap_limit = SIZE_MAX;
        os_task_delete(other);
        ok(run_to_result(t) == 1, "one deleted, the other comes back");
        os_task_delete(t);

        /* A task left alone (waiting with no deadline) leaves RAM for one coming back. */
        receiver = create(&b, "app_main_receiver");
        run_until_waiting(receiver);
        os_task_set_priority(receiver, OS_TASK_PRIORITY_HIGH);
        t = create(&b, "app_main_sleeper");
        run_until_waiting(t);
        ok(os_task_swap_out(t) == 0, "a sleeper swapped out beside a receiver waiting for ever");
        g_heap_limit = g_heap_used;
        os_tick(100U);
        for (i = 0U; i < 10U; i++)
            os_schedule();
        ok(os_task_get_state(t) == OS_TASK_WAITING && !os_task_is_swapped(receiver),
           "a task of a higher priority is not swapped out for it");
        os_task_set_priority(receiver, OS_TASK_PRIORITY_NORMAL);
        /* Room to swap the receiver out (its state, its function's tail: about 2 KiB), not for the sleeper to come back. */
        in_ram = g_heap_limit + 3072U;
        g_heap_limit = SIZE_MAX;
        other = create(&b, "app_main_sleeper");
        g_heap_limit = in_ram;
        os_task_delete(other);
        ok(run_to_result(t) == 1, "of the same priority, room is made and the sleeper comes back and ends");
        g_heap_limit = SIZE_MAX;
        ok(os_queue_send(queue, &item) == 0 && run_to_result(receiver) == 7,
           "the receiver comes back for its item");
        os_task_delete(receiver);
        os_task_delete(t);
        os_queue_delete(queue);
    }

    /*
     * No heap for its stack to grow in the middle of its calls: it waits there, woken by RAM given up, and goes on
     * with the call that found no room (vm decision 26).
     */
    {
        OsTaskHandle other = NULL;
        uint32_t i = 0U;
        int waited = 0;
        int woke = 0;
        t = create(&b, "app_main_deep");
        g_heap_limit = g_heap_used;
        for (i = 0U; i < 10U; i++)
            os_schedule();
        waited = os_task_get_state(t) == OS_TASK_WAITING;
        g_heap_limit = SIZE_MAX;
        other = create(&b, "app_main_sleeper");
        os_task_delete(other);
        woke = os_task_get_state(t) == OS_TASK_READY;
        ok(waited && woke, "short of heap for its stack to grow, a task waits, woken by RAM given up");
        ok(run_to_result(t) == 60, "and goes on where it stood, no call lost");
        os_task_delete(t);
    }

    /*
     * Short of heap beside a task left alone, at every amount from 256 bytes to 12 KiB free: the task never waits
     * for ever. Where it stopped is read with no heap (vm decision 28), and short of heap a running task swaps the
     * other one out first (decision 19).
     */
    {
        uint32_t extra = 0U;
        uint32_t stuck = 0U;
        uint32_t wrong = 0U;
        for (extra = 256U; extra <= 12288U; extra += 256U)
        {
            OsTaskHandle receiver = NULL;
            OsValue v;
            uint32_t i = 0U;
            receiver = create(&b, "app_main_receiver");
            run_until_waiting(receiver);
            t = create(&b, "app_main_sleeper");
            g_heap_limit = g_heap_used + extra;
            for (i = 0U; i < 50U && os_task_get_state(t) != OS_TASK_DEAD; i++)
            {
                os_tick(10U);
                os_schedule();
            }
            stuck += os_task_get_state(t) != OS_TASK_DEAD;
            wrong += os_task_get_state(t) == OS_TASK_DEAD &&
                     (os_task_get_return_value(t, &v) != 0 || v.value.i32 != 1);
            g_heap_limit = SIZE_MAX;
            os_task_delete(t);
            os_task_delete(receiver);
        }
        printf("     48 amounts of heap beside a task left alone: %u never ended, %u ended wrong\n", stuck, wrong);
        ok(stuck == 0U && wrong == 0U, "short of heap at any amount, a task never waits for ever beside one that can go");
    }

    /*
     * Tasks of the same bytes share the module: the second takes no heap for its code, the first gone it goes on, and
     * with the last the heap is as it was. Made short of heap at any step, one makes the other leave RAM meanwhile:
     * the module they share stays while it is held.
     */
    {
        OsTaskHandle first = NULL;
        OsTaskHandle second = NULL;
        size_t at_start = 0U;
        size_t one = 0U;
        size_t two = 0U;
        uint32_t extra = 0U;
        uint32_t made = 0U;
        uint32_t left = 0U;
        uint32_t wrong = 0U;
        os_task_delete(create(&b, "app_main_sleeper")); /* what the kernel makes once */
        at_start = g_heap_used;
        first = create(&b, "app_main_sleeper");
        one = g_heap_used - at_start;
        second = create(&b, "app_main_sleeper");
        two = g_heap_used - at_start - one;
        printf("     the first takes %u bytes of heap, the second %u; code %u\n", (unsigned)one, (unsigned)two,
               (unsigned)usage_of(first).code_bytes);
        ok(usage_of(first).code_bytes > 0U && two + usage_of(first).code_bytes <= one, "the second of the same bytes takes none for its code");
        run_until_waiting(second);
        os_task_delete(first);
        os_tick(100U);
        ok(run_to_result(second) == 1, "the first deleted, the second goes on");
        os_task_delete(second);
        ok(g_heap_used == at_start, "with the last the module goes");
        for (extra = 0U; extra <= 16384U; extra += 128U)
        {
            first = create(&b, "app_main_receiver");
            run_until_waiting(first);
            g_heap_limit = g_heap_used + extra;
            second = create(&b, "app_main_deep");
            made += second != NULL;
            left += os_task_is_swapped(first);
            g_heap_limit = SIZE_MAX;
            wrong += second != NULL && run_to_result(second) != 60;
            os_task_delete(second);
            os_task_delete(first);
        }
        printf("     129 amounts of heap: %u made, %u times the other left RAM, %u wrong\n", made, left, wrong);
        ok(made > 0U && left > 0U && wrong == 0U && g_heap_used == at_start,
           "made short of heap at any step beside another of the same bytes, it runs right and nothing is left");
    }

    /* Its limit lowered below what it has: back from swap it gets its own again (its table too); the limit holds for growth. */
    t = create(&b, "app_main_caller");
    run_until_waiting(t);
    ok(os_task_set_memory_limit(t, usage_of(t).linear_memory_bytes) == 0 && os_task_swap_out(t) == 0,
       "a task with a table of its own, its limit lowered to its memory alone, swapped out");
    os_tick(100U);
    ok(run_to_result(t) == 2, "it comes back with its memory and its table, and ends");
    os_task_delete(t);

    /* Storage failures. */
    t = create(&b, "app_main_sleeper");
    run_until_waiting(t);
    g_fail_write = 1;
    ok(os_task_swap_out(t) == -WM_EIO && !os_task_is_swapped(t) && usage_of(t).swap_bytes == 0U,
       "a failed write leaves the task in RAM and no state behind");
    g_fail_write = 0;
    os_tick(100U);
    ok(run_to_result(t) == 1, "and it carries on");
    os_task_delete(t);

    t = create(&b, "app_main_sleeper");
    run_until_waiting(t);
    ok(os_task_swap_out(t) == 0, "swap out once more");
    g_fail_read = 1;
    ok(os_task_swap_in(t) == -WM_EIO && os_task_is_swapped(t), "a failed read keeps it swapped out");
    os_tick(100U);
    os_schedule();
    ok(os_task_get_state(t) == OS_TASK_DEAD && os_task_get_exit_reason(t) == OS_TASK_EXIT_WASM_ERROR,
       "when the scheduler cannot bring it back, the task ends with an error");
    g_fail_read = 0;
    os_task_delete(t);
    ok(page_stats().reserved_frames == 0U && page_stats().stored_frames == 0U,
       "deleting it lets its state and memory go from the store");

    t = create(&b, "app_main_sleeper");
    run_until_waiting(t);
    ok(os_task_swap_out(t) == 0 && page_stats().stored_frames > 0U, "a swapped task at shutdown");
    os_task_delete(t);
    ok(page_stats().reserved_frames == 0U && page_stats().stored_frames == 0U, "lets everything go too");

    free(b.d);
    ok(os_get_task_count() == 0U, "OS is clean");
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
