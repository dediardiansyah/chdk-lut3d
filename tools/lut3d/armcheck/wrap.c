/* ARM side of armcheck: run(job) -> lut3d_process(job), built freestanding
   at 0x10000 (see build.sh) and run in an ARM emulator by armcheck.py */
#include "lut3d_core.h"

void *memcpy(void *dst, const void *src, unsigned n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memset(void *dst, int c, unsigned n)
{
    unsigned char *d = dst;
    while (n--) *d++ = (unsigned char)c;
    return dst;
}

int run(const lut3d_job_t *j)
{
    return lut3d_process(j);
}
