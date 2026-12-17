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
    FILE* x = fopen("display_api.wasm", "rb");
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

/* Two panels in memory: a round RGB565 LCD (display 0) and a 128x64 OLED (display 1). */
static uint16_t g_lcd[240 * 240];
static uint8_t g_oled[128 * 64];
static uint32_t g_writes;
static uint32_t g_fills;
static uint32_t g_flushes;
static uint8_t g_brightness;

static int64_t fake_write(const WmObject* self, uint32_t method, const uint32_t* args)
{
    uint32_t display = args[0], x = args[1], y = args[2], width = args[3], height = args[4], format = args[5];
    const uint8_t* bytes = (const uint8_t*)wm_args_pointer(args + 6);
    uint32_t row;
    uint32_t column;
    (void)self, (void)method;
    g_writes++;
    for (row = 0; row < height; row++)
    {
        for (column = 0; column < width; column++)
        {
            if (display == 0U && format == HW_DISPLAY_RGB565)
            {
                const uint8_t* p = bytes + (row * width + column) * 2U;
                g_lcd[(y + row) * 240U + x + column] = (uint16_t)(p[0] | (p[1] << 8));
            }
            else if (display == 0U && format == HW_DISPLAY_XRGB8888)
            {
                const uint8_t* p = bytes + (row * width + column) * 4U;
                g_lcd[(y + row) * 240U + x + column] = (uint16_t)(((p[2] >> 3) << 11) | ((p[1] >> 2) << 5) | (p[0] >> 3));
            }
            else if (display == 1U && format == HW_DISPLAY_MONO1)
            {
                uint8_t byte = bytes[row * ((width + 7U) / 8U) + column / 8U];
                g_oled[(y + row) * 128U + x + column] = (uint8_t)((byte >> (7U - column % 8U)) & 1U);
            }
            else
            {
                return -WM_EINVAL;
            }
        }
    }
    return 0;
}

/* Only the LCD has a fill of its own; for the OLED the kernel writes rows. */
static int64_t fake_fill(const WmObject* self, uint32_t method, const uint32_t* args)
{
    uint32_t display = args[0], x = args[1], y = args[2], width = args[3], height = args[4], format = args[5];
    uint32_t color = args[6];
    uint32_t row;
    uint32_t column;
    (void)self, (void)method;
    if (display != 0U || format != HW_DISPLAY_RGB565)
        return -WM_EUNSUPPORTED;
    g_fills++;
    for (row = 0; row < height; row++)
        for (column = 0; column < width; column++)
            g_lcd[(y + row) * 240U + x + column] = (uint16_t)color;
    return 0;
}

static int64_t fake_flush(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method, (void)args;
    g_flushes++;
    return 0;
}

static int64_t fake_brightness(const WmObject* self, uint32_t method, const uint32_t* args)
{
    (void)self, (void)method;
    g_brightness = (uint8_t)args[1];
    return 0;
}

static int32_t run_entry(Bin* b, const char* entry)
{
    OsTaskHandle t = NULL;
    OsValue v;
    uint32_t i;
    int32_t result = -100000;
    if (os_task_create(&t, b->d, b->n, entry, entry, 0U, OS_TASK_PRIORITY_NORMAL) != 0)
        return result;
    for (i = 0; i < 1000U && os_task_get_state(t) != OS_TASK_DEAD; i++)
    {
        if (os_schedule() == -WM_EEMPTY)
            os_tick(10U);
    }
    if (os_task_get_state(t) == OS_TASK_DEAD && os_task_get_return_value(t, &v) == 0)
        result = (int32_t)v.value.i32;
    if (result != 0)
        printf("     %s returned %d\n", entry, (int)result);
    os_task_delete(t);
    return result;
}

static int oled_ones(void)
{
    int count = 0;
    uint32_t index;
    for (index = 0; index < sizeof(g_oled); index++)
        count += g_oled[index];
    return count;
}

static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects};

int main(void)
{
    Bin b = {0};
    static const WmMethodCall calls[] = { fake_write, fake_fill, fake_flush, fake_brightness };
    static const WmMethodCall no_calls[] = { NULL, NULL, NULL, NULL };
    WmObject port = { &hw_display_port, calls };
    WmObject no_write = { &hw_display_port, no_calls };
    HwDisplayInfo round_lcd = { 240U, 240U, HW_DISPLAY_ROUND, HW_DISPLAY_RGB565, 260U,
                                HW_DISPLAY_FORMAT_BIT(HW_DISPLAY_RGB565) | HW_DISPLAY_FORMAT_BIT(HW_DISPLAY_XRGB8888),
                                1U, 200U };
    HwDisplayInfo oled = { 128U, 64U, HW_DISPLAY_RECTANGLE, HW_DISPLAY_MONO1, 0U,
                           HW_DISPLAY_FORMAT_BIT(HW_DISPLAY_MONO1), 0U, 0U };
    HwDisplayInfo bad = round_lcd;

    l = fopen("display_api.log", "w");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load(&b), "load display_api.wasm");
    if (!b.d)
        return 1;

    ok(run_entry(&b, "app_main_try") == -13, "without a port display-open returns -WR_EUNSUPPORTED");

    ok(hw_display_port_set(&no_write) == -WM_EINVAL, "a port needs write");
    ok(hw_display_port_set(&port) == 0, "install the display port");
    ok(hw_display_add("main", 0U, &round_lcd) == 0, "register the round LCD");
    ok(hw_display_add("oled", 1U, &oled) == 0, "register the monochrome OLED");
    ok(hw_display_add("main", 2U, &oled) == -WM_EINUSE && hw_display_add("other", 0U, &oled) == -WM_EINUSE,
       "names and numbers are registered once");
    ok(hw_display_add("third", 2U, &oled) == -WM_ELIMIT, "HW_DISPLAY_MAX displays");
    bad.formats = HW_DISPLAY_FORMAT_BIT(HW_DISPLAY_XRGB8888);
    ok(hw_display_add("bad", 3U, &bad) == -WM_EINVAL, "the native format must be accepted");

    ok(run_entry(&b, "app_main_info") == 0, "size, shape, formats, dpi, brightness; one owner; not waitable");
    ok(hw_display_get_owner(0U) == 0U, "the display is free again when the program ends");

    ok(run_entry(&b, "app_main_draw") == 0, "writes are checked, fill, flush and brightness work");
    ok(g_lcd[20 * 240 + 10] == 0xF800U && g_lcd[20 * 240 + 11] == 0x07E0U &&
           g_lcd[21 * 240 + 10] == 0x001FU && g_lcd[21 * 240 + 11] == 0xFFFFU,
       "the RGB565 block lands where it was written");
    ok(g_lcd[100 * 240 + 100] == 0xFC00U, "an XRGB8888 pixel reaches the port in its own format");
    ok(g_lcd[0] == 0U && g_fills == 1U, "the port's own fill cleared the screen");
    ok(g_flushes == 1U && g_brightness == 128U, "flush and brightness reach the port");

    g_writes = 0U;
    ok(run_entry(&b, "app_main_mono") == 0, "monochrome writes and fills; no brightness control");
    ok(oled_ones() == 128 * 64 - 9 - 8, "the kernel's fill by rows and the 1-bit block are exact");
    ok(g_oled[40 * 128 + 3] == 1U && g_oled[40 * 128 + 12] == 1U && g_oled[41 * 128 + 3] == 1U &&
           g_oled[41 * 128 + 4] == 0U && g_oled[41 * 128 + 12] == 1U,
       "1-bit rows start on a byte, leftmost pixel in the top bit");
    ok(g_writes == 64U + 3U + 1U, "without a port fill the kernel writes one run per row");
    ok(hw_display_get_owner(1U) == 0U, "a display left open is given back");

    free(b.d);
    ok(os_get_task_count() == 0U, "clean OS state");
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
