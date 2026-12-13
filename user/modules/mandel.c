/* Freestanding Linux x86-64 module. No echOS runtime or headers. */
static long syscall0(long n) {
    __asm__ volatile("syscall" : "+a"(n) :: "rcx", "r11", "memory");
    return n;
}

long module_unknown(void) {
    return syscall0(9999);
}

long module_pid(void) {
    if (syscall0(24) != 0) return -1;
    return syscall0(39);
}

static const unsigned colors[] = {
    0x141733, 0x283560, 0x38519c, 0x4171cf, 0x5495ff, 0x70cdf8,
    0xa4f6ee, 0xfff4c5, 0xffb773, 0xf1666e, 0xae467c, 0x662f77
};
/* Exercise R_X86_64_RELATIVE during loading. */
static const unsigned *volatile palette = colors;

void render_row(unsigned *pixels, int width, int height, int row, int zoom) {
    const long unit = 65536;
    long cy = (2L * row - height) * 2 * unit / width / zoom + 7209;
    for (int x = 0; x < width; x++) {
        long cx = (2L * x - width) * 2 * unit / width / zoom - 48824;
        long a = 0, b = 0;
        int n = 0;
        while (n < 96 && a*a + b*b < 4*unit*unit) {
            long next = (a*a - b*b) / unit + cx;
            b = 2*a*b / unit + cy;
            a = next;
            n++;
        }
        pixels[x] = n == 96 ? 0x0d1024 : palette[n % 12];
    }
}
