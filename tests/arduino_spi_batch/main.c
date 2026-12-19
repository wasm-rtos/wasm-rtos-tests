/*
 * wasm-rtos-libraries decision 8: SPI.transfer() holds its byte back while
 * nothing reads its reply, and the bytes go to the bus together, before
 * the next pin change; a reply read sends them at once. The board records
 * each transaction: its bytes and the DC pin's level; its device inverts
 * the bytes it receives.
 */
#include "wasm-rtos/os.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "os_kernel.h" /* white-box: what the kernel's parts attach */
#include "hw_internal.h" /* white-box: what the devices' parts attach */

static FILE* g_log;
static int g_failures;

static void ok(int condition, const char* message)
{
    printf("%s %s\n", condition ? "PASS" : "FAIL", message);
    fprintf(g_log, "%s %s\n", condition ? "PASS" : "FAIL", message);
    fflush(g_log);
    if (!condition)
        ++g_failures;
}

static uint8_t g_level[8];
static uint32_t g_transactions, g_bytes[8], g_dc[8], g_first[8];
static char g_output[256];
static size_t g_output_length;

static int64_t gpio_configure(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0], flags = args[1];
    g_level[pin] = (flags & HW_GPIO_INIT_HIGH) ? 1U : 0U;
    return 0U;
}

static int64_t gpio_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    uint8_t level = (uint8_t)args[1];
    g_level[pin] = level;
    return 0U;
}

static int64_t gpio_read(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    uint32_t pin = args[0];
    return g_level[pin];
}

static int spi_transaction_port(void* context, uint32_t bus, uint32_t mode, uint32_t frequency_hz,
                                const HwSpiOp* ops, uint32_t count)
{
    (void)context, (void)bus, (void)mode, (void)frequency_hz;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (g_transactions < 8U)
        {
            g_bytes[g_transactions] += ops[i].length;
            g_dc[g_transactions] = g_level[4];
            g_first[g_transactions] = ops[i].write ? ops[i].write[0] : 0U;
        }
        for (uint32_t k = 0; k < ops[i].length; ++k)
            if (ops[i].read)
                ops[i].read[k] = (uint8_t)~(ops[i].write ? ops[i].write[k] : 0U);
    }
    ++g_transactions;
    return 0;
}

/* The port's method (an object, wasm-rtos-hw): the function above. */
static int64_t spi_transaction(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    return spi_transaction_port(NULL, args[0], args[1], args[2], (const HwSpiOp*)wm_args_pointer(args + 4), args[3]);
}

static void capture(void* context, uint32_t task_id, uint32_t fd, const void* data, uint32_t size)
{
    (void)context, (void)task_id, (void)fd;
    if (g_output_length + size < sizeof(g_output))
    {
        memcpy(g_output + g_output_length, data, size);
        g_output_length += size;
    }
}

static uint8_t* load(const char* path, uint32_t* size)
{
    FILE* file = fopen(path, "rb");
    uint8_t* bytes = NULL;
    long length;
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    length = ftell(file);
    rewind(file);
    if (length > 0 && (bytes = (uint8_t*)malloc((size_t)length)) != NULL &&
        fread(bytes, 1U, (size_t)length, file) != (size_t)length)
    {
        free(bytes);
        bytes = NULL;
    }
    fclose(file);
    *size = (uint32_t)length;
    return bytes;
}


static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects, &os_wasi.part};
int main(void)
{
    static const WmMethodCall gpio_calls[] = {gpio_configure, gpio_write, gpio_read};
    WmObject gpio = {&hw_gpio_port, gpio_calls};
    static const WmMethodCall spi_calls[] = {spi_transaction, NULL};
    WmObject spi = {&hw_spi_port, spi_calls};
    OsOutputPort output = {&os_output_port, NULL, capture};
    OsTaskHandle task = NULL;
    uint32_t size = 0U;
    uint8_t* bytes = NULL;

    g_log = fopen("arduino_spi_batch.log", "w");
    if (!g_log)
        return 1;
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0 && hw_gpio_port_set(&gpio) == 0 &&
           hw_gpio_add_pin("gpio4", 4U, HW_GPIO_CAN_ALL, 0U) == 0 &&
           hw_gpio_add_pin("gpio5", 5U, HW_GPIO_CAN_ALL, 0U) == 0 && hw_spi_port_set(&spi) == 0 &&
           hw_spi_add_bus("spi0", 0U, 20000000U) == 0 && os_output_port_set(&output) == 0,
       "a board with DC on gpio4, CS on gpio5 and spi0");
    ok((bytes = load("arduino_spi_batch.wasm", &size)) != NULL &&
           os_task_create(&task, bytes, size, "_start", "sketch", 65536U, OS_TASK_PRIORITY_NORMAL) == 0,
       "start the sketch");
    for (int i = 0; task && i < 100000 && os_task_get_state(task) != OS_TASK_DEAD; ++i)
        if (os_schedule() == -WM_EEMPTY)
            os_tick(10U);
    ok(task && os_task_get_state(task) == OS_TASK_DEAD && os_task_get_exit_code(task) == 0U, "the sketch ends with 0");
    printf("     %u transactions: %u bytes (DC %u, first 0x%02X), %u (DC %u), %u (DC %u), %u (DC %u)\n", g_transactions,
           g_bytes[0], g_dc[0], g_first[0], g_bytes[1], g_dc[1], g_bytes[2], g_dc[2], g_bytes[3], g_dc[3]);
    ok(g_transactions == 4U, "1504 single bytes went in 4 transactions");
    ok(g_bytes[0] == 1U && g_dc[0] == 0U && g_first[0] == 0x2CU, "the command alone, sent before DC went high");
    ok(g_bytes[1] == 512U && g_dc[1] == 1U && g_bytes[2] == 512U && g_dc[2] == 1U && g_bytes[3] == 479U && g_dc[3] == 1U,
       "the data in batches of at most 512, with DC high, the last sent when a reply was read");
    g_output[g_output_length] = '\0';
    ok(strcmp(g_output, "replies 0xCC 0xEE\r\n") == 0, "the reply read at once and the one read later are the device's");
    if (strcmp(g_output, "replies 0xCC 0xEE\r\n") != 0)
        printf("     printed: %s\n", g_output);
    os_task_delete(task);
    free(bytes);
    os_shutdown();
    fprintf(g_log, "%s\n", g_failures ? "FAILED" : "all passed");
    fclose(g_log);
    return g_failures != 0;
}
