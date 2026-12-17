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
    FILE* x = fopen("arduino_dac.wasm", "rb");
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

/* GPIO 25 with an 8-bit converter; the port's calls, in order, for the check. */
static char g_log[256];
static size_t g_log_length;

static void note(const char* text)
{
    size_t length = strlen(text);
    if (g_log_length + length < sizeof(g_log))
    {
        memcpy(g_log + g_log_length, text, length + 1U);
        g_log_length += length;
    }
}

static int64_t gpio_configure(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0], flags = args[1];
    char text[32];
    snprintf(text, sizeof(text), "gpio%u:%s ", (unsigned)pin, (flags & HW_GPIO_OUTPUT) ? "out" : "in");
    note(text);
    return 0U;
}

static int64_t gpio_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    uint8_t level = (uint8_t)args[1];
    char text[32];
    snprintf(text, sizeof(text), "set%u=%u ", (unsigned)pin, (unsigned)level);
    note(text);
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
    (void)channel;
    note("on ");
    return 0;
}

static int64_t dac_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t channel = args[0];
    uint32_t raw = args[1];
    char text[32];
    (void)channel;
    snprintf(text, sizeof(text), "dac=%u ", (unsigned)raw);
    note(text);
    return 0;
}

static int64_t dac_stop(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t channel = args[0];
    (void)channel;
    note("off ");
    return 0;
}


static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects, &os_wasi.part};
int main(void)
{
    /* The register loop and paging, as a host adds them (wasm-rtos-vm decisions 29, 30). */
    static const char expected[] =
        "gpio25:in on dac=0 dac=128 dac=255 off gpio25:in gpio25:out set25=1 gpio25:in gpio25:in on dac=0 dac=64 off gpio25:in ";
    static const HwDacInfo own = { 8U, 3300U };
    Bin b = {0};
    static const WmMethodCall gpio_calls[] = {gpio_configure, gpio_write, gpio_read};
    WmObject gpio = {&hw_gpio_port, gpio_calls};
    static const WmMethodCall port_calls[] = {dac_start, dac_write, dac_stop};
    WmObject port = {&hw_dac_port, port_calls};
    OsTaskHandle t = NULL;
    uint32_t i;

    l = fopen("arduino_dac.log", "w");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load(&b), "load arduino_dac.wasm");
    if (!b.d)
        return 1;
    ok(hw_gpio_port_set(&gpio) == 0 && hw_gpio_add_pin("gpio25", 25U, HW_GPIO_CAN_ALL, 0U) == 0 &&
           hw_dac_port_set(&port) == 0 && hw_dac_add_channel("gpio25", 1U, &own) == 0,
       "a board with an 8-bit converter on GPIO 25");
    g_log_length = 0U;
    g_log[0] = '\0';
    ok(os_task_create(&t, b.d, b.n, "_start", "sketch", 65536U, OS_TASK_PRIORITY_NORMAL) == 0 && t,
       "start the sketch");
    for (i = 0; t && i < 100000U && os_task_get_state(t) != OS_TASK_DEAD; i++)
        if (os_schedule() == -WM_EEMPTY)
            os_tick(10U);
    ok(t && os_task_get_state(t) == OS_TASK_DEAD && os_task_get_exit_code(t) == 0U, "the sketch ran and exited with 0");
    ok(strcmp(g_log, expected) == 0,
       "analogWrite drove the converter (8 bits, then 12 scaled to 8), digitalWrite took the pin back, dacWrite reopened it");
    if (strcmp(g_log, expected) != 0)
        printf("got:      %s\nexpected: %s\n", g_log, expected);

    if (t)
        os_task_delete(t);
    free(b.d);
    ok(os_get_task_count() == 0U, "clean OS state");
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
