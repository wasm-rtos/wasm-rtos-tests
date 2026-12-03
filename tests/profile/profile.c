#include <wasm-rtos.h>

/* Work for the samples: enough instructions for several slices. */
__attribute__((noinline)) static unsigned spin(unsigned rounds)
{
    volatile unsigned sum = 0U;
    for (unsigned i = 0U; i < rounds; ++i)
        sum += i * 3U;
    return sum;
}

void app_main(void)
{
    for (int i = 0; i < 25; ++i)
        wr_yield();
    (void)spin(200000U);
}
