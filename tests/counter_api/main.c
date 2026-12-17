#include "wasm-rtos/os.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
    FILE* x = fopen("counter_api.wasm", "rb");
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

/*
 * Hardware counters in memory: unit 0 an encoder ("enc0"), unit 1 a flow
 * meter's pulse counter ("flow"), unit 2 another pulse counter ("enc1" is a
 * pulse counter despite its name, for the mode check). The test moves the
 * counts; with watch points the port reports leaving the window as its
 * interrupt would.
 */
static int32_t g_count[3];
static uint32_t g_mode[3];
static uint8_t g_running[3];
static uint32_t g_stops;
static int32_t g_low[3] = { INT32_MIN, INT32_MIN, INT32_MIN };
static int32_t g_high[3] = { INT32_MAX, INT32_MAX, INT32_MAX };
static uint32_t g_watches;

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
    if (unit > 2U)
        return -WM_EINVAL;
    g_mode[unit] = mode;
    g_running[unit] = 1U;
    g_count[unit] = 0;
    /* The filter counts in 12.5 ns steps up to 100 of them, like a 80 MHz clock. */
    answer = filter_ns == 0U ? 0U : ((filter_ns * 2U + 24U) / 25U * 25U + 1U) / 2U;
    if (answer > 1250U)
        answer = 1250U;
    return (int32_t)answer;
}

static int64_t fake_read(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t unit = args[0];
    int32_t answer = 0;
    answer = g_count[unit];
    return answer64(answer, 0);
}

static int64_t fake_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t unit = args[0];
    int32_t count = (int32_t)args[1];
    g_count[unit] = count;
    return 0;
}

static int64_t fake_watch(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t unit = args[0];
    int32_t low = (int32_t)args[1];
    int32_t high = (int32_t)args[2];
    g_low[unit] = low;
    g_high[unit] = high;
    g_watches++;
    return 0;
}

static int64_t fake_stop(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t unit = args[0];
    g_running[unit] = 0U;
    g_stops++;
    return 0;
}

/* The hardware moves: an interrupt when the count leaves the watched window. */
static void move(uint32_t unit, int32_t count, int with_interrupt)
{
    g_count[unit] = count;
    if (with_interrupt && (count < g_low[unit] || count > g_high[unit]))
        hw_counter_event(unit);
}

static OsTaskHandle start(Bin* b, const char* entry)
{
    OsTaskHandle t = NULL;
    if (os_task_create(&t, b->d, b->n, entry, entry, 0U, OS_TASK_PRIORITY_NORMAL) != 0)
        return NULL;
    return t;
}

static void run_until_waiting(OsTaskHandle t)
{
    for (uint32_t i = 0; i < 1000U && os_task_get_state(t) == OS_TASK_READY; i++)
        os_schedule();
}

static int32_t finish(OsTaskHandle t, const char* entry)
{
    OsValue v;
    int32_t result = -100000;
    for (uint32_t i = 0; t && i < 100000U && os_task_get_state(t) != OS_TASK_DEAD; i++)
        if (os_schedule() == -WM_EEMPTY)
            os_tick(1U);
    if (t && os_task_get_state(t) == OS_TASK_DEAD && os_task_get_return_value(t, &v) == 0)
        result = (int32_t)v.value.i32;
    printf("     %s returned %d\n", entry, (int)result);
    if (t)
        os_task_delete(t);
    return result;
}

static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects};

int main(void)
{
    static const HwCounterInfo encoder = { HW_COUNTER_QUADRATURE, 40000000U };
    static const HwCounterInfo pulses = { HW_COUNTER_PULSE, 1000000U };
    static const HwCounterInfo bad = { 3U, 0U };
    Bin b = {0};
    static const WmMethodCall port_calls[] = {fake_start, fake_read, fake_write, fake_watch, fake_stop};
    WmObject port = {&hw_counter_port, port_calls};
    static const WmMethodCall polled_calls[] = {fake_start, fake_read, fake_write, NULL, fake_stop};
    WmObject polled = {&hw_counter_port, polled_calls};
    static const WmMethodCall empty_calls[] = {fake_start, fake_read, NULL, NULL, fake_stop};
    WmObject empty = {&hw_counter_port, empty_calls};
    OsTaskHandle t = NULL;
    uint32_t started;
    uint32_t i;

    l = fopen("counter_api.log", "w");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load(&b), "load counter_api.wasm");
    if (!b.d)
        return 1;

    ok(finish(start(&b, "app_main_try"), "app_main_try") == -13, "without a port counter-open returns -WR_EUNSUPPORTED");
    ok(hw_counter_port_set(&empty) == -WM_EINVAL, "a port needs start, read, write and stop");
    ok(hw_counter_port_set(&port) == 0, "install a counter port with watch points");
    ok(finish(start(&b, "app_main_try"), "app_main_try") == -13, "without counters counter-open returns -WR_EUNSUPPORTED");
    ok(hw_counter_add("enc0", 0U, &encoder) == 0 && hw_counter_add("flow", 1U, &pulses) == 0 &&
           hw_counter_add("enc1", 2U, &pulses) == 0,
       "register an encoder and two pulse counters");
    ok(hw_counter_add("enc0", 5U, &pulses) == -WM_EINUSE && hw_counter_add("other", 1U, &pulses) == -WM_EINUSE &&
           hw_counter_add("odd", 6U, &bad) == -WM_EINVAL && hw_counter_add("x", 7U, NULL) == -WM_EINVAL,
       "names and units are registered once, with a known kind");

    ok(finish(start(&b, "app_main_basic"), "app_main_basic") == 0,
       "kind, speed, filter cut to what the hardware has, signed counts, homing, ownership, modes of the other kind, bad pointers and windows, "
       "a count already outside");
    ok(g_mode[0] == HW_COUNTER_X4 && !g_running[0] && g_stops == 1U, "the encoder ran in x4 and stopped when the program ended");

    t = start(&b, "app_main_wait");
    run_until_waiting(t);
    ok(os_task_get_state(t) == OS_TASK_WAITING && hw_counter_get_owner(0U) == os_task_get_id(t) && g_low[0] == 0 &&
           g_high[0] == 0,
       "a program waits for the knob to move, the hardware watches around 0");
    move(0U, 0, 1);
    for (i = 0; i < 20U; i++)
        if (os_schedule() == -WM_EEMPTY)
            os_tick(1U);
    ok(os_task_get_state(t) == OS_TASK_WAITING, "no movement, no wakeup");
    move(0U, -3, 1);
    ok(finish(t, "app_main_wait") == -3, "the interrupt woke it: the knob turned back 3 steps");

    ok(finish(start(&b, "app_main_wait_timeout"), "app_main_wait_timeout") == -7, "nothing moves: -WR_ETIMEOUT");

    /* Hardware without watch points: the kernel reads the count itself. */
    ok(hw_counter_port_set(&polled) == 0, "a counter port without watch points");
    t = start(&b, "app_main_flow");
    run_until_waiting(t);
    ok(os_task_get_state(t) == OS_TASK_WAITING && g_mode[1] == HW_COUNTER_RISING, "a flow meter program sleeps until 100 pulses");
    move(1U, 60, 0);
    for (i = 0; i < 30U; i++)
        if (os_schedule() == -WM_EEMPTY)
            os_tick(1U);
    ok(os_task_get_state(t) == OS_TASK_WAITING, "60 pulses: still asleep");
    move(1U, 150, 0);
    started = os_get_tick_ms();
    for (i = 0; i < 100U && os_task_get_state(t) == OS_TASK_WAITING; i++)
        if (os_schedule() == -WM_EEMPTY)
            os_tick(1U);
    ok(os_task_get_state(t) != OS_TASK_WAITING && os_get_tick_ms() - started <= HW_COUNTER_POLL_MS,
       "150 pulses: the kernel's next read woke it within the poll interval");
    ok(finish(t, "app_main_flow") == 150, "and it read the count");

    free(b.d);
    ok(os_get_task_count() == 0U, "clean OS state");
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
