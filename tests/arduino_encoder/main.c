#include "wasm-rtos/os.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "os_kernel.h" /* white-box: what the kernel's parts attach */
#include "hw_internal.h" /* white-box: what the devices' parts attach */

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
    FILE* x = fopen("arduino_encoder.wasm", "rb");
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

/* The knob's encoder in memory, counted by "hardware"; one detent is 4 steps. */
static int32_t g_count;
static uint32_t g_mode = 0xFFFFFFFFU;
static uint8_t g_running;

/* A port's i64 answer: a count's 32 bits, or an error below 0. */
static int64_t answer64(int32_t value, int error)
{
    return error && value < 0 ? (int64_t)value : (int64_t)(uint32_t)value;
}

static int64_t fake_start(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t unit = args[0];
    uint32_t mode = args[1];
    uint32_t filter_ns = args[2];
    uint32_t answer = 0;
    (void)unit;
    g_mode = mode;
    g_running = 1U;
    g_count = 0;
    answer = filter_ns;
    return (int32_t)answer;
}

static int64_t fake_read(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t unit = args[0];
    int32_t answer = 0;
    (void)unit;
    answer = g_count;
    return answer64(answer, 0);
}

static int64_t fake_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t unit = args[0];
    int32_t count = (int32_t)args[1];
    (void)unit;
    g_count = count;
    return 0;
}

static int64_t fake_stop(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t unit = args[0];
    (void)unit;
    g_running = 0U;
    return 0;
}

static char g_output[1024];
static size_t g_output_length;

static void capture(void* context, uint32_t task_id, uint32_t fd, const void* data, uint32_t size)
{
    (void)context;
    (void)task_id;
    (void)fd;
    if (g_output_length + size < sizeof(g_output))
    {
        memcpy(g_output + g_output_length, data, size);
        g_output_length += size;
    }
}


static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects, &os_wasi.part};
int main(void)
{
    /* The register loop and paging, as a host adds them (wasm-rtos-vm decisions 29, 30). */
    static const char expected[] =
        "position 0\r\nposition 4\r\nposition 8\r\n100\r\nposition 104\r\nposition 108\r\nreset 108\r\n0\r\n";
    static const HwCounterInfo encoder = { HW_COUNTER_QUADRATURE, 0U };
    Bin b = {0};
    static const WmMethodCall port_calls[] = {fake_start, fake_read, fake_write, NULL, fake_stop};
    WmObject port = {&hw_counter_port, port_calls};
    OsOutputPort output = { &os_output_port, NULL, capture };
    OsTaskHandle t = NULL;
    uint32_t i;

    l = fopen("arduino_encoder.log", "w");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load(&b), "load arduino_encoder.wasm");
    if (!b.d)
        return 1;
    ok(hw_counter_port_set(&port) == 0 && hw_counter_add("gpio18", 0U, &encoder) == 0 &&
           os_output_port_set(&output) == 0,
       "a board with a quadrature encoder on pins 18 and 19");
    ok(os_task_create(&t, b.d, b.n, "_start", "sketch", 65536U, OS_TASK_PRIORITY_NORMAL) == 0 && t,
       "start the sketch");
    for (i = 0; t && i < 100000U && os_task_get_state(t) != OS_TASK_DEAD; i++)
    {
        if (os_schedule() == -WM_EEMPTY)
        {
            /* The sketch is in delay(): the knob turns one detent. */
            g_count += 4;
            os_tick(10U);
        }
    }
    ok(t && os_task_get_state(t) == OS_TASK_DEAD && os_task_get_exit_code(t) == 0U, "the sketch ran and exited with 0");
    g_output[g_output_length] = '\0';
    ok(strcmp(g_output, expected) == 0, "Encoder read the turns, write moved the position, readAndReset lost no step");
    if (strcmp(g_output, expected) != 0)
        printf("got:\n%s\nexpected:\n%s\n", g_output, expected);
    ok(g_mode == HW_COUNTER_X4 && !g_running && hw_counter_get_owner(0U) == 0U,
       "Encoder(18, 19) counted every edge (x4) of counter \"gpio18\", stopped at exit");

    if (t)
        os_task_delete(t);
    free(b.d);
    ok(os_get_task_count() == 0U, "clean OS state");
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
