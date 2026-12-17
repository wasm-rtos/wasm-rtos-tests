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
    FILE* x = fopen("dac_api.wasm", "rb");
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
 * The board: GPIO 25 and 26, and converters in memory. Channel 1 is GPIO
 * 25's own 8-bit converter (3.3 V), channel 0 an external 12-bit chip
 * (2.5 V reference) that is no GPIO pin. What the port was asked is kept.
 */
static uint32_t g_value[2];
static uint8_t g_on[2];
static uint32_t g_starts;
static uint32_t g_stops;
static uint32_t g_writes;
static uint32_t g_pin25_flags = 0xFFFFFFFFU;

static int64_t gpio_configure(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0], flags = args[1];
    if (pin == 25U)
        g_pin25_flags = flags;
    return 0U;
}

static int64_t gpio_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    uint8_t level = (uint8_t)args[1];
    (void)pin;
    (void)level;
    return 0U;
}

static int64_t gpio_read(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    (void)pin;
    return 0U;
}

static int64_t dac_start(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t channel = args[0];
    g_on[channel] = 1U;
    g_starts++;
    return 0;
}

static int64_t dac_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t channel = args[0];
    uint32_t raw = args[1];
    g_value[channel] = raw;
    g_writes++;
    return 0;
}

static int64_t dac_stop(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t channel = args[0];
    g_on[channel] = 0U;
    g_stops++;
    return 0;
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


static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects, &os_wasi.part};
int main(void)
{
    /* The register loop and paging, as a host adds them (wasm-rtos-vm decisions 29, 30). */
    static const HwDacInfo own = { 8U, 3300U };
    static const HwDacInfo chip = { 12U, 2500U };
    static const HwDacInfo bad = { 0U, 3300U };
    Bin b = {0};
    static const WmMethodCall gpio_calls[] = {gpio_configure, gpio_write, gpio_read};
    WmObject gpio = {&hw_gpio_port, gpio_calls};
    static const WmMethodCall port_calls[] = {dac_start, dac_write, dac_stop};
    WmObject port = {&hw_dac_port, port_calls};
    static const WmMethodCall empty_calls[] = {dac_start, NULL, dac_stop};
    WmObject empty = {&hw_dac_port, empty_calls};
    OsTaskHandle t = NULL;

    l = fopen("dac_api.log", "w");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load(&b), "load dac_api.wasm");
    if (!b.d)
        return 1;
    ok(hw_gpio_port_set(&gpio) == 0 && hw_gpio_add_pin("gpio25", 25U, HW_GPIO_CAN_ALL, 0U) == 0 &&
           hw_gpio_add_pin("gpio26", 26U, HW_GPIO_CAN_ALL, 0U) == 0,
       "GPIO pins 25 and 26");

    ok(finish(start(&b, "app_main_try"), "app_main_try") == -13, "without a port dac-open returns -WR_EUNSUPPORTED");
    ok(hw_dac_port_set(&empty) == -WM_EINVAL, "a port needs write and stop");
    ok(hw_dac_port_set(&port) == 0, "install the DAC port");
    ok(finish(start(&b, "app_main_try"), "app_main_try") == -13, "without outputs dac-open returns -WR_EUNSUPPORTED");
    ok(hw_dac_add_channel("gpio25", 1U, &own) == 0 && hw_dac_add_channel("dac0", 0U, &chip) == 0,
       "register GPIO 25's converter and an external chip");
    ok(hw_dac_add_channel("gpio25", 3U, &own) == -WM_EINUSE && hw_dac_add_channel("x", 1U, &own) == -WM_EINUSE &&
           hw_dac_add_channel("y", 4U, &bad) == -WM_EINVAL,
       "names and channels are registered once, with a resolution");

    ok(finish(start(&b, "app_main_basic"), "app_main_basic") == 0,
       "properties, raw values, rounded voltages, limits, ownership of the output and its pin, bad flags and handles");
    ok(!g_on[0] && !g_on[1] && g_starts == 2U && g_stops == 2U, "both outputs were switched on and off again");

    t = start(&b, "app_main_hold");
    run_until_waiting(t);
    ok(g_on[1] && g_value[1] == 200U && hw_dac_get_owner(1U) == os_task_get_id(t) &&
           hw_gpio_get_owner(25U) == os_task_get_id(t),
       "a program holds the output at 200, and with it GPIO 25");
    ok(finish(t, "app_main_hold") == 0 && !g_on[1] && hw_dac_get_owner(1U) == 0U && hw_gpio_get_owner(25U) == 0U &&
           g_pin25_flags == 0U,
       "when it ends the output is off and the pin back to a plain input");

    ok(finish(start(&b, "app_main_gpio_first"), "app_main_gpio_first") == -22,
       "a pin opened as GPIO keeps its converter from others: -WR_EINUSE");

    free(b.d);
    ok(os_get_task_count() == 0U, "clean OS state");
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
