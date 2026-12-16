#include "wasm-rtos/os.h"
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "os_kernel.h" /* white-box: what the kernel's parts attach */

typedef struct
{
    uint8_t* d;
    uint32_t n;
} Bin;

/* Everything the output port received; a line starts with who wrote it. */
typedef struct
{
    char text[1024];
    uint32_t length;
    uint32_t writes;
    uint8_t mid_line;
} Capture;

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
    FILE* x = fopen("task_output.wasm", "rb");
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
        return 0;
    }
    fclose(x);
    return 1;
}

/*
 * Record lines as "<task id>:<fd>:<text>" so the test sees who wrote what, in
 * order. Output is a byte stream: libc may hand one line over in pieces.
 */
static void capture_append(Capture* capture, const char* format, ...)
{
    va_list args;
    int written;
    va_start(args, format);
    written = vsnprintf(capture->text + capture->length, sizeof(capture->text) - capture->length, format, args);
    va_end(args);
    if (written > 0 && capture->length + (uint32_t)written < sizeof(capture->text))
        capture->length += (uint32_t)written;
}

static void capture_write(void* context, uint32_t task_id, uint32_t fd, const void* data, uint32_t size)
{
    Capture* capture = (Capture*)context;
    if (!capture->mid_line)
        capture_append(capture, "%u:%u:", (unsigned)task_id, (unsigned)fd);
    capture_append(capture, "%.*s", (int)size, (const char*)data);
    capture->mid_line = size > 0U && ((const char*)data)[size - 1U] != '\n';
    capture->writes++;
}

static void run_until_dead(OsTaskHandle a, OsTaskHandle b)
{
    uint32_t i;
    for (i = 0; i < 100U && (os_task_get_state(a) != OS_TASK_DEAD || os_task_get_state(b) != OS_TASK_DEAD); i++)
        os_schedule();
}


static uint32_t clock_now(void* context)
{
    (void)context;
    return 0U;
}

/*
 * Ports as parts attached alone: detaching one that another replaced since
 * leaves the newer in place; the current one detached clears it. A clock
 * before os_init is refused, the kernel not started from inside its attach.
 */
static void ports_alone(OsOutputPort* port)
{
    OsOutputPort older = {&os_output_port, port->context, port->write};
    OsClockPort clock = {&os_clock_port, clock_now, NULL, NULL, NULL};
    OsClockPort older_clock = {&os_clock_port, clock_now, NULL, NULL, NULL};
    ok(wm_part_attach(&older.part) == 0 && wm_part_attach(&port->part) == 0 && wm_part_detach(&older.part) == 0 &&
           os_ports.output == port,
       "an older output port detached leaves the newer");
    ok(wm_part_detach(&port->part) == 0 && os_ports.output != port, "the current output port detached is cleared");
    ok(wm_part_attach(&older_clock.part) == 0 && wm_part_attach(&clock.part) == 0 &&
           wm_part_detach(&older_clock.part) == 0 && os_ports.clock == &clock,
       "an older clock port detached leaves the newer");
    ok(wm_part_detach(&clock.part) == 0 && os_ports.clock != &clock, "the current clock port detached is cleared");
    os_shutdown();
    ok(wm_part_attach(&clock.part) == -WM_EINVAL && wm_last_reason() == OS_REASON_NOT_STARTED && os_ports.clock != &clock &&
           !g_os.initialized,
       "a clock port before os_init refused");
}

static const WmPart* const g_parts[] = {&wm_fast, &wm_paging, &os_all_objects, &os_wasi.part};
int main(void)
{
    /* The register loop and paging, as a host adds them (wasm-rtos-vm decisions 29, 30). */
    Bin b = {0};
    Capture capture = {0};
    OsOutputPort port = {&os_output_port, &capture, capture_write};
    OsOutputPort no_write = {&os_output_port, &capture, NULL};
    OsTaskHandle t1 = NULL;
    OsTaskHandle t2 = NULL;
    char expected[512];
    l = fopen("task_output.log", "a");
    ok(os_init(g_parts, WM_COUNT(g_parts)) == 0, "initialize OS");
    ok(load(&b), "load task_output.wasm");
    ok(os_output_port_set(&no_write) == -WM_EINVAL, "a port without write is rejected");
    ok(os_output_port_set(&port) == 0, "install output port");
    if (b.d)
    {
        ok(os_task_create(&t1, b.d, b.n, "_start", "first", 65536U, OS_TASK_PRIORITY_NORMAL) == 0 && t1,
           "create first task");
        ok(os_task_create(&t2, b.d, b.n, "_start", "second", 65536U, OS_TASK_PRIORITY_NORMAL) == 0 && t2,
           "create second task");
        if (t1 && t2)
        {
            uint32_t a = os_task_get_id(t1);
            uint32_t c = os_task_get_id(t2);
            run_until_dead(t1, t2);
            ok(os_task_get_exit_code(t1) == 0U && os_task_get_exit_code(t2) == 0U, "both programs return zero");
            /* Each yield hands the CPU to the other task, so their lines interleave. */
            snprintf(expected, sizeof(expected),
                     "%u:1:out one\n%u:2:err one\n%u:1:out one\n%u:2:err one\n"
                     "%u:1:out two\n%u:1:fd 7: -1 EBADF\n%u:1:out two\n%u:1:fd 7: -1 EBADF\n",
                     a, a, c, c, a, a, c, c);
            ok(strcmp(capture.text, expected) == 0, "output carries the writer's task id and fd, in order");
            if (strcmp(capture.text, expected) != 0)
                printf("got:\n%s\nexpected:\n%s\n", capture.text, expected);
            ok(os_task_delete(t1) == 0 && os_task_delete(t2) == 0, "delete tasks");
        }

        /* Without a port, output goes to the C library again. */
        ok(os_output_port_set(NULL) == 0, "remove output port");
        capture.writes = 0U;
        t1 = NULL;
        ok(os_task_create(&t1, b.d, b.n, "_start", "plain", 65536U, OS_TASK_PRIORITY_NORMAL) == 0 && t1,
           "create task without a port");
        if (t1)
        {
            run_until_dead(t1, t1);
            ok(os_task_get_exit_code(t1) == 0U && capture.writes == 0U, "default output bypasses the removed port");
            os_task_delete(t1);
        }

        /* os_init clears the port. */
        ok(os_output_port_set(&port) == 0 && os_init(g_parts, WM_COUNT(g_parts)) == 0, "reinitialize with a port set");
        t1 = NULL;
        if (os_task_create(&t1, b.d, b.n, "_start", "after_init", 65536U, OS_TASK_PRIORITY_NORMAL) == 0)
        {
            run_until_dead(t1, t1);
            ok(capture.writes == 0U, "os_init clears the output port");
            os_task_delete(t1);
        }
        free(b.d);
    }
    ok(os_get_task_count() == 0U, "clean OS state");
    ports_alone(&port);
    os_shutdown();
    if (l)
        fclose(l);
    return f ? 1 : 0;
}
