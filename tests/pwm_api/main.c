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

#define WASM_FILE "pwm_api.wasm"

static int load(Bin* b)
{
    FILE* x = fopen(WASM_FILE, "rb");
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

/* PWM hardware with two channels: what each pin runs at. */
typedef struct
{
    uint8_t running;
    uint32_t frequency;
    uint32_t duty;
} FakePwm;

static FakePwm g_pwm[8];
static uint32_t g_gpio_flags[8];

static int64_t gpio_configure(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0], flags = args[1];
    g_gpio_flags[pin] = flags;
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

static uint32_t running_count(void)
{
    uint32_t count = 0;
    for (uint32_t pin = 0; pin < 8U; pin++)
        count += g_pwm[pin].running;
    return count;
}

/* Frequencies are multiples of 10 Hz on this hardware. */
static int64_t pwm_start(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    uint32_t frequency_hz = args[1];
    uint32_t duty = args[2];
    uint32_t answer = 0;
    if (running_count() >= 2U)
        return -WM_ELIMIT;
    g_pwm[pin].running = 1U;
    g_pwm[pin].frequency = frequency_hz / 10U * 10U;
    g_pwm[pin].duty = duty;
    answer = g_pwm[pin].frequency;
    return (int32_t)answer;
}

static int64_t pwm_set_duty(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    uint32_t duty = args[1];
    g_pwm[pin].duty = duty;
    return 0;
}

static int64_t pwm_set_frequency(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    uint32_t frequency_hz = args[1];
    uint32_t answer = 0;
    g_pwm[pin].frequency = frequency_hz / 10U * 10U;
    answer = g_pwm[pin].frequency;
    return (int32_t)answer;
}

static int64_t pwm_stop(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    memset(&g_pwm[pin], 0, sizeof(g_pwm[pin]));
    return 0;
}

static OsTaskHandle start(Bin* b, const char* entry)
{
    OsTaskHandle t = NULL;
    os_task_create(&t, b->d, b->n, entry, entry, 0U, OS_TASK_PRIORITY_NORMAL);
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
    for (uint32_t i = 0; t && i < 1000U && os_task_get_state(t) != OS_TASK_DEAD; i++)
        if (os_schedule() == -WM_EEMPTY)
            os_tick(10U);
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
    Bin b = {0};
    static const WmMethodCall gpio_calls[] = {gpio_configure, gpio_write, gpio_read};
    WmObject gpio = {&hw_gpio_port, gpio_calls};
    static const WmMethodCall pwm_calls[] = {pwm_start, pwm_set_duty, pwm_set_frequency, pwm_stop};
    WmObject pwm = {&hw_pwm_port, pwm_calls};
    static const WmMethodCall broken_calls[] = {pwm_start, NULL, NULL, pwm_stop};
    WmObject broken = {&hw_pwm_port, broken_calls};
    OsTaskHandle t = NULL;

    l = fopen("pwm_api.log", "w");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load(&b), "load pwm_api.wasm");
    if (!b.d)
        return 1;
    ok(hw_gpio_port_set(&gpio) == 0 &&
           hw_gpio_add_pin("led", 2U, HW_GPIO_CAN_OUTPUT | HW_GPIO_CAN_PWM, HW_GPIO_ACTIVE_LOW) == 0 &&
           hw_gpio_add_pin("motor", 4U, HW_GPIO_CAN_OUTPUT | HW_GPIO_CAN_PWM, 0U) == 0 &&
           hw_gpio_add_pin("gpio7", 7U, HW_GPIO_CAN_ALL, 0U) == 0 &&
           hw_gpio_add_pin("button", 0U, HW_GPIO_CAN_INPUT, 0U) == 0,
       "pins: an active-low LED and a motor driver that can do PWM, a button that cannot");
    ok(finish(start(&b, "app_main_try"), "app_main_try") == -13, "without a port pwm-open returns -WR_EUNSUPPORTED");
    ok(hw_pwm_port_set(&broken) == -WM_EINVAL && hw_pwm_port_set(&pwm) == 0,
       "a port needs start, set_duty and stop");

    t = start(&b, "app_main_led");
    run_until_waiting(t);
    ok(g_pwm[2].running && g_pwm[2].frequency == 1000U, "the LED runs at 1 kHz");
    ok(g_pwm[2].duty == 65535U - 16384U, "a quarter on, on an active-low pin, is three quarters high on the pin");
    ok(g_gpio_flags[2] & HW_GPIO_OUTPUT, "the pin is owned as an output");
    ok(finish(t, "app_main_led") == 0, "duty, frequency rounding, ownership");
    ok(!g_pwm[2].running && g_gpio_flags[2] == 0U, "the output stops and the pin is an input again when the program ends");

    t = start(&b, "app_main_motor");
    run_until_waiting(t);
    ok(g_pwm[4].running && g_pwm[4].duty == 0U, "fully on with the program's active-low flag is low on the pin");
    finish(t, "app_main_motor");
    ok(finish(start(&b, "app_main_errors"), "app_main_errors") == 0,
       "pins without PWM, unknown names, bad frequency and flags, no free channel, not waitable");
    ok(running_count() == 0U, "every output stopped");

    free(b.d);
    ok(os_get_task_count() == 0U, "clean OS state");
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
