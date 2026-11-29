/*
 * For main.c: grows its memory one page at a time, up to 63 more (the module
 * starts at one page of at most 64), until memory.grow refuses; returns how
 * many pages it got.
 */
int app_main(void)
{
    int pages = 0;
    while (pages < 63 && __builtin_wasm_memory_grow(0, 1) != -1)
        ++pages;
    return pages;
}
