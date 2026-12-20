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
    FILE* x = fopen("bus_async.wasm", "rb");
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

/* Chip selects "cs-a" on pin 5 and "cs-b" on pin 6, pulled up. */
static uint32_t g_pin_flags[8];
static uint8_t g_pin_level[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };

static int64_t gpio_configure(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0], flags = args[1];
    g_pin_flags[pin] = flags;
    g_pin_level[pin] = (flags & HW_GPIO_OUTPUT) && !(flags & HW_GPIO_INIT_HIGH) ? 0U : 1U;
    return 0U;
}

static int64_t gpio_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    uint8_t level = (uint8_t)args[1];
    g_pin_level[pin] = level;
    return 0U;
}

static int64_t gpio_read(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    return g_pin_level[pin];
}

/*
 * A port with DMA: transaction only starts the transfer. complete() is the
 * "interrupt" at its end, which fills what the flash sends and reports.
 */
static const HwSpiOp* g_spi_ops;
static uint32_t g_spi_count;
static uint32_t g_spi_started;
static uint32_t g_finishes;
static uint8_t g_cs_low_at_end;

static void spi_complete(int status)
{
    static const uint8_t jedec[3] = { 0xEF, 0x40, 0x18 };
    uint32_t index;
    g_cs_low_at_end = g_pin_level[5] == 0U;
    for (index = 0; index < g_spi_count; index++)
        if (g_spi_ops[index].kind == HW_SPI_READ)
            memcpy(g_spi_ops[index].read, jedec, 3);
    g_spi_ops = NULL;
    hw_bus_complete(HW_BUS_SPI, 0U, status);
}

static int spi_transaction_port(void* context, uint32_t bus, uint32_t mode, uint32_t frequency_hz,
                                const HwSpiOp* ops, uint32_t count)
{
    (void)context;
    (void)bus;
    (void)mode;
    (void)frequency_hz;
    g_spi_ops = ops;
    g_spi_count = count;
    g_spi_started++;
    return -WM_EINPROGRESS;
}

/* The port's method (an object, wasm-rtos-hw): the function above. */
static int64_t spi_transaction(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    return spi_transaction_port(NULL, args[0], args[1], args[2], (const HwSpiOp*)wm_args_pointer(args + 4), args[3]);
}

/* Waits for the transfer: here it ends at once. */
static void spi_finish_port(void* context, uint32_t bus)
{
    (void)context;
    (void)bus;
    g_finishes++;
    if (g_spi_ops != NULL)
        spi_complete(0);
}

/* The port's method (an object, wasm-rtos-hw): the function above. */
static int64_t spi_finish(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    spi_finish_port(NULL, args[0]);
    return 0;
}

static const HwI2cOp* g_i2c_ops;

static int i2c_transaction_port(void* context, uint32_t bus, uint32_t address, uint32_t frequency_hz,
                                const HwI2cOp* ops, uint32_t count)
{
    (void)context;
    (void)bus;
    (void)address;
    (void)frequency_hz;
    (void)count;
    g_i2c_ops = ops;
    return -WM_EINPROGRESS;
}

/* The port's method (an object, wasm-rtos-hw): the function above. */
static int64_t i2c_transaction(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    return i2c_transaction_port(NULL, args[0], args[1], args[2], (const HwI2cOp*)wm_args_pointer(args + 4), args[3]);
}

static void i2c_finish_port(void* context, uint32_t bus)
{
    (void)context;
    (void)bus;
}

/* The port's method (an object, wasm-rtos-hw): the function above. */
static int64_t i2c_finish(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    i2c_finish_port(NULL, args[0]);
    return 0;
}

static uint32_t g_traces;
static HwBusTrace g_last_trace;

static void trace(void* context, const HwBusTrace* record)
{
    (void)context;
    g_traces++;
    g_last_trace = *record;
}

/* A page store in host memory, so programs can be swapped out. */
static uint8_t g_slots[256][4096];

static int64_t store_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    uint32_t slot = args[0];
    const void* frame = wm_args_pointer(args + 1);
    (void)self, (void)method;
    if (slot >= 256U)
        return -WM_ENOMEM;
    memcpy(g_slots[slot], frame, 4096U);
    return 0;
}

static int64_t store_read(const WmObject* self, uint32_t method, const uint32_t* args)
{
    uint32_t slot = args[0];
    void* frame = wm_args_pointer(args + 1);
    (void)self, (void)method;
    if (slot >= 256U)
        return -WM_ENOMEM;
    memcpy(frame, g_slots[slot], 4096U);
    return 0;
}

static const WmMethodCall store_calls[] = {store_write, store_read, NULL, NULL, NULL, NULL};
static const WmObject store_io = {&os_page_io, store_calls};

static OsTaskHandle start(Bin* b, const char* entry)
{
    OsTaskHandle t = NULL;
    if (os_task_create(&t, b->d, b->n, entry, entry, 0U, OS_TASK_PRIORITY_NORMAL) != 0)
        return NULL;
    return t;
}

static void run_until_waiting(OsTaskHandle t)
{
    uint32_t i;
    for (i = 0; i < 1000U && os_task_get_state(t) != OS_TASK_WAITING && os_task_get_state(t) != OS_TASK_DEAD; i++)
        os_schedule();
}

static int32_t result_of(OsTaskHandle t)
{
    OsValue v;
    uint32_t i;
    for (i = 0; i < 1000U && os_task_get_state(t) != OS_TASK_DEAD; i++)
        if (os_schedule() == -WM_EEMPTY)
            os_tick(1U);
    if (os_task_get_state(t) != OS_TASK_DEAD || os_task_get_return_value(t, &v) != 0)
        return -100000;
    return (int32_t)v.value.i32;
}

static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects};

int main(void)
{
    Bin b = {0};
    static const WmMethodCall gpio_calls[] = {gpio_configure, gpio_write, gpio_read};
    WmObject gpio = {&hw_gpio_port, gpio_calls};
    static const WmMethodCall spi_calls[] = {spi_transaction, spi_finish};
    WmObject spi = {&hw_spi_port, spi_calls};
    static const WmMethodCall i2c_calls[] = {i2c_transaction, i2c_finish};
    WmObject i2c = {&hw_i2c_port, i2c_calls};
    OsPageStore store = { &os_page_store, 0U, &store_io, 256U, 64U, NULL };
    OsTaskHandle flash = NULL;
    OsTaskHandle spin = NULL;
    OsTaskHandle second = NULL;
    uint32_t runs;
    uint32_t i;

    l = fopen("bus_async.log", "w");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load(&b), "load bus_async.wasm");
    if (!b.d)
        return 1;
    ok(hw_gpio_port_set(&gpio) == 0 && hw_gpio_add_pin("cs-a", 5U, HW_GPIO_CAN_ALL, 0U) == 0 &&
           hw_gpio_add_pin("cs-b", 6U, HW_GPIO_CAN_ALL, 0U) == 0 &&
           hw_spi_port_set(&spi) == 0 && hw_spi_add_bus("spi0", 0U, 10000000U) == 0 &&
           hw_i2c_port_set(&i2c) == 0 && hw_i2c_add_bus("i2c0", 0U, 400000U) == 0 &&
           os_page_store_set(&store) == 0,
       "a board whose SPI and I2C ports use DMA");
    hw_bus_trace_set(trace, NULL);

    /* The transfer runs in the background: the program waits, the others run. */
    flash = start(&b, "app_main_flash");
    spin = start(&b, "app_main_spin");
    run_until_waiting(flash);
    ok(os_task_get_state(flash) == OS_TASK_WAITING && g_spi_started == 1U && hw_bus_is_busy(HW_BUS_SPI, 0U),
       "the program waits while the port works");
    ok(g_pin_level[5] == 0U, "chip select stays low during the transfer");
    runs = os_task_get_run_count(spin);
    for (i = 0; i < 5U; i++)
        os_schedule();
    ok(os_task_get_run_count(spin) == runs + 5U, "other programs run meanwhile");
    ok(os_task_swap_out(flash) == -WM_EBUSY, "a program whose memory the port uses is not swapped out");
    ok(g_traces == 0U, "nothing is traced before the transfer ends");

    spi_complete(0);
    ok(g_cs_low_at_end && os_task_get_state(flash) == OS_TASK_WAITING, "the end is only recorded, as in an interrupt handler");
    os_schedule();
    ok(g_pin_level[5] == 1U && !hw_bus_is_busy(HW_BUS_SPI, 0U), "the next schedule delivers it: chip select up");
    ok(g_traces == 1U && g_last_trace.task_id == os_task_get_id(flash) && g_last_trace.status == 0 &&
           g_last_trace.count == 2U,
       "the trace comes at the end, with the program and the result");
    ok(result_of(flash) == 0xEF4018, "the bytes the port wrote into the program's memory arrive");
    os_task_delete(flash);

    /* An error at the end reaches the program. */
    flash = start(&b, "app_main_flash");
    run_until_waiting(flash);
    spi_complete(-WM_EBUS);
    ok(result_of(flash) == -24, "a failed transfer gives -WR_EBUS");
    os_task_delete(flash);

    /* Pausing waits for the transfer; the program gets its result when it resumes. */
    flash = start(&b, "app_main_flash");
    run_until_waiting(flash);
    g_finishes = 0U;
    ok(os_task_suspend(flash) == 0 && g_finishes == 1U && !hw_bus_is_busy(HW_BUS_SPI, 0U),
       "suspend makes the port finish first");
    ok(os_task_swap_out(flash) == 0, "after that it can be swapped out");
    ok(os_task_resume(flash) == 0 && result_of(flash) == 0xEF4018, "on resume the program has its bytes");
    os_task_delete(flash);

    /* Aborting a wait cannot call bytes back: the transfer ends and its result counts. */
    flash = start(&b, "app_main_flash");
    run_until_waiting(flash);
    g_finishes = 0U;
    ok(os_task_abort_wait(flash) == 0 && g_finishes == 1U && result_of(flash) == 0xEF4018,
       "abort-wait finishes the transfer");
    os_task_delete(flash);

    /* Deleting a program waits for the port before its memory goes. */
    flash = start(&b, "app_main_flash");
    run_until_waiting(flash);
    g_finishes = 0U;
    ok(os_task_delete(flash) == 0 && g_finishes == 1U && g_pin_level[5] == 1U && g_spi_ops == NULL,
       "delete makes the port finish before the memory is freed");

    /* A second program on a busy bus waits out the first transfer. */
    flash = start(&b, "app_main_flash");
    second = start(&b, "app_main_flash_b");
    run_until_waiting(flash);
    g_finishes = 0U;
    g_spi_started = 0U;
    os_task_suspend(spin);
    run_until_waiting(second);
    ok(os_task_get_state(second) == OS_TASK_WAITING, "the second program got the bus too");
    ok(g_finishes == 1U && g_spi_started == 1U, "after the port finished the first transfer");
    spi_complete(0);
    ok(result_of(flash) == 0xEF4018 && result_of(second) == 0xEF4018, "both programs have their bytes");
    os_task_delete(flash);
    os_task_delete(second);

    /* I2C works the same way. */
    flash = start(&b, "app_main_sensor");
    run_until_waiting(flash);
    ok(os_task_get_state(flash) == OS_TASK_WAITING && hw_bus_is_busy(HW_BUS_I2C, 0U), "an I2C transfer in the background");
    g_i2c_ops[1].data[0] = 0x19;
    g_i2c_ops[1].data[1] = 0x80;
    hw_bus_complete(HW_BUS_I2C, 0U, 0);
    ok(result_of(flash) == 0x1980, "its read arrives");
    os_task_delete(flash);

    os_task_delete(spin);
    hw_bus_trace_set(NULL, NULL);
    free(b.d);
    ok(os_get_task_count() == 0U, "clean OS state");
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
