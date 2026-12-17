#include "wasm-rtos/os.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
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
    FILE* x = fopen("adc_api.wasm", "rb");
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

/* Channel 6: a potentiometer at mid travel. Channel 9: a battery divider whose port reports too much. */
static int64_t adc_read(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t channel = args[0];
    uint32_t answer = 0;
    answer = channel == 6U ? 2048U : 5000U;
    return (int32_t)answer;
}

/* Only the battery has a calibration curve in this port. */
static int64_t adc_read_mv(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t channel = args[0];
    uint32_t answer = 0;
    if (channel != 9U)
        return -WM_EUNSUPPORTED;
    answer = 3987U;
    return (int32_t)answer;
}

static int32_t run(Bin* b, const char* entry)
{
    OsTaskHandle t = NULL;
    OsValue v;
    uint32_t i;
    int32_t result = -100000;
    if (os_task_create(&t, b->d, b->n, entry, entry, 0U, OS_TASK_PRIORITY_NORMAL) != 0)
        return result;
    for (i = 0; i < 1000U && os_task_get_state(t) != OS_TASK_DEAD; i++)
        if (os_schedule() == -WM_EEMPTY)
            os_tick(1U);
    if (os_task_get_state(t) == OS_TASK_DEAD && os_task_get_return_value(t, &v) == 0)
        result = (int32_t)v.value.i32;
    printf("     %s returned %d\n", entry, (int)result);
    os_task_delete(t);
    return result;
}

static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects};

int main(void)
{
    Bin b = {0};
    static const WmMethodCall plain_calls[] = {adc_read, NULL};
    WmObject plain = {&hw_adc_port, plain_calls};
    static const WmMethodCall calibrated_calls[] = {adc_read, adc_read_mv};
    WmObject calibrated = {&hw_adc_port, calibrated_calls};
    static const WmMethodCall broken_calls[] = {NULL, NULL};
    WmObject broken = {&hw_adc_port, broken_calls};
    HwAdcInfo pot = { 12U, 3300U };
    HwAdcInfo battery = { 10U, 6600U };
    HwAdcInfo bad = { 0U, 3300U };

    l = fopen("adc_api.log", "w");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load(&b), "load adc_api.wasm");
    if (!b.d)
        return 1;

    ok(run(&b, "app_main_try") == -13, "without a port adc-open returns -WR_EUNSUPPORTED");
    ok(hw_adc_port_set(&broken) == -WM_EINVAL && hw_adc_port_set(&plain) == 0,
       "a port needs read");
    ok(run(&b, "app_main_try") == -13, "without channels too");
    ok(hw_adc_add_channel("a0", 6U, &pot) == 0 && hw_adc_add_channel("battery", 9U, &battery) == 0,
       "register a potentiometer and a battery divider");
    ok(hw_adc_add_channel("a0", 7U, &pot) == -WM_EINUSE && hw_adc_add_channel("x", 6U, &pot) == -WM_EINUSE &&
           hw_adc_add_channel("bad", 8U, &bad) == -WM_EINVAL,
       "names and numbers once; a channel has a resolution");
    ok(run(&b, "app_main_read") == 0, "properties, shared reads, millivolts by scale, clamping, errors");
    ok(run(&b, "app_main_calibrated") == 6600, "without read_mv the battery is scaled: 1023 of 1023 is 6600 mV");
    ok(hw_adc_port_set(&calibrated) == 0 && run(&b, "app_main_calibrated") == 3987,
       "a port's calibration wins");
    ok(run(&b, "app_main_read") == 0, "channels the port does not calibrate are still scaled by the kernel");

    free(b.d);
    ok(os_get_task_count() == 0U, "clean OS state");
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
