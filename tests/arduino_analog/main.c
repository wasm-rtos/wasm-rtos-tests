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
    FILE* x = fopen("arduino_analog.wasm", "rb");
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

/* The board: a 12-bit potentiometer on "a0" at 3/4, the LED on pin 2 and a buzzer on pin 5 with PWM, "uart1". */
static int64_t adc_read(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t channel = args[0];
    uint32_t answer = 0;
    (void)channel;
    answer = 3071U;
    return (int32_t)answer;
}

static int64_t gpio_configure(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0], flags = args[1];
    (void)pin;
    (void)flags;
    return 0U;
}

static uint8_t g_led_level = 9;

static int64_t gpio_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    uint8_t level = (uint8_t)args[1];
    if (pin == 2U)
        g_led_level = level;
    return 0U;
}

static int64_t gpio_read(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    (void)pin;
    return 0U;
}

/* What the LED and the buzzer did, in order. */
static char g_events[512];

static void note(const char* format, uint32_t pin, uint32_t value)
{
    size_t used = strlen(g_events);
    snprintf(g_events + used, sizeof(g_events) - used, format, (unsigned)pin, (unsigned)value);
}

static int64_t pwm_start(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    uint32_t frequency_hz = args[1];
    uint32_t duty = args[2];
    uint32_t answer = 0;
    (void)duty;
    note("start %u@%u ", pin, frequency_hz);
    answer = frequency_hz;
    return (int32_t)answer;
}

static int64_t pwm_set_duty(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    uint32_t duty = args[1];
    note("duty %u=%u ", pin, duty);
    return 0;
}

static int64_t pwm_set_frequency(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    uint32_t frequency_hz = args[1];
    uint32_t answer = 0;
    note("freq %u=%u ", pin, frequency_hz);
    answer = frequency_hz;
    return (int32_t)answer;
}

static int64_t pwm_stop(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    note("stop %u ", pin, 0U);
    return 0;
}

static uint32_t g_uart_format;
static char g_uart_sent[32];

static int64_t uart_configure(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    g_uart_format = args[2];
    return args[1];
}

/* The peer answers a whole line at once. */
static int64_t uart_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    static const uint8_t pong[] = "pong\n";
    const uint8_t* data = (const uint8_t*)wm_args_pointer(args + 1);
    uint32_t size = args[1 + WM_POINTER_CELLS];
    (void)self, (void)method;
    strncat(g_uart_sent, (const char*)data, size < 16U ? size : 16U);
    if (memchr(data, '\n', size) != NULL)
        hw_uart_receive(args[0], pong, sizeof(pong) - 1U);
    return size;
}

static char g_output[256];

static void capture(void* context, uint32_t task_id, uint32_t fd, const void* data, uint32_t size)
{
    size_t used = strlen(g_output);
    (void)context;
    (void)task_id;
    (void)fd;
    if (used + size < sizeof(g_output))
        memcpy(g_output + used, data, size);
}


static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects, &os_wasi.part};
int main(void)
{
    /* The register loop and paging, as a host adds them (wasm-rtos-vm decisions 29, 30). */
    Bin b = {0};
    static const WmMethodCall adc_calls[] = {adc_read, NULL};
    WmObject adc = {&hw_adc_port, adc_calls};
    HwAdcInfo pot = { 12U, 3300U };
    static const WmMethodCall gpio_calls[] = {gpio_configure, gpio_write, gpio_read};
    WmObject gpio = {&hw_gpio_port, gpio_calls};
    static const WmMethodCall pwm_calls[] = {pwm_start, pwm_set_duty, pwm_set_frequency, pwm_stop};
    WmObject pwm = {&hw_pwm_port, pwm_calls};
    static const WmMethodCall uart_calls[] = {uart_configure, uart_write, NULL};
    WmObject uart = {&hw_uart_port, uart_calls};
    OsOutputPort output = { &os_output_port, NULL, capture };
    OsTaskHandle t = NULL;
    uint32_t i;

    l = fopen("arduino_analog.log", "w");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load(&b), "load arduino_analog.wasm");
    if (!b.d)
        return 1;
    ok(hw_adc_port_set(&adc) == 0 && hw_adc_add_channel("a0", 0U, &pot) == 0 &&
           hw_gpio_port_set(&gpio) == 0 && hw_gpio_add_pin("led", 2U, HW_GPIO_CAN_ALL, 0U) == 0 &&
           hw_gpio_add_pin("gpio5", 5U, HW_GPIO_CAN_ALL, 0U) == 0 && hw_pwm_port_set(&pwm) == 0 &&
           hw_uart_port_set(&uart) == 0 && hw_uart_add("uart1", 1U, 0U) == 0 &&
           os_output_port_set(&output) == 0,
       "a board with a potentiometer, PWM pins and a serial port");
    ok(os_task_create(&t, b.d, b.n, "_start", "sketch", 65536U, OS_TASK_PRIORITY_NORMAL) == 0, "start the sketch");
    for (i = 0; i < 100000U && os_task_get_state(t) != OS_TASK_DEAD; i++)
        if (os_schedule() == -WM_EEMPTY)
            os_tick(1U);
    ok(os_task_get_state(t) == OS_TASK_DEAD && os_task_get_exit_code(t) == 0U, "the sketch got its reply and exited with 0");
    ok(strcmp(g_output, "767\r\n3071\r\n3071\r\nreply pong\r\n") == 0,
       "analogRead: 3071 of 4095 is 767 of 1023, then 3071 at 12 bits; pin 0 is A0");
    if (strcmp(g_output, "767\r\n3071\r\n3071\r\nreply pong\r\n") != 0)
        printf("got: %s\n", g_output);
    printf("     pwm: %s\n", g_events);
    ok(strstr(g_events, "start 2@1000 duty 2=16448 duty 2=65535 stop 2 ") == g_events,
       "analogWrite: 64 of 255 then 4095 of 4095 at 1 kHz; digitalWrite stops the PWM");
    ok(g_led_level == 0U, "and drives the pin low");
    ok(strstr(g_events, "start 5@440 freq 5=440 duty 5=32768 duty 5=0 ") != NULL, "tone: 440 Hz at half duty, off after its duration");
    ok(g_uart_format == HW_UART_PARITY_EVEN && strcmp(g_uart_sent, "ping\n") == 0, "Serial1: SERIAL_8E1, the line sent");

    os_task_delete(t);
    free(b.d);
    ok(os_get_task_count() == 0U, "clean OS state");
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
