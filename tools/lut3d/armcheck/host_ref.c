/* Host side of armcheck: runtime tables and the C result of lut3d_process
   for one strip (32 rows x 6156 bytes, IXUS 105 layout).
   usage: host_ref LUT.L3D strip.raw out.raw rt.bin [wb_r wb_b iso] */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include "lut3d_core.h"

#define ROWLEN 6156
#define ROWS   32

static int load(const char *path, void *buf, size_t n1, void *buf2, size_t n2)
{
    FILE *f = fopen(path, "rb");
    int ok = f && fread(buf, 1, n1, f) == n1 && (!buf2 || fread(buf2, 1, n2, f) == n2);
    if (f) fclose(f);
    return ok;
}

static int save(const char *path, const void *buf, size_t n)
{
    FILE *f = fopen(path, "wb");
    int ok = f && fwrite(buf, 1, n, f) == n;
    if (f) fclose(f);
    return ok;
}

int main(int argc, char **argv)
{
    unsigned char hdr[LUT3D_HEADER_SIZE];
    unsigned short *d = malloc(LUT3D_DATA_SIZE), *rt = malloc(LUT3D_RT_SIZE);
    unsigned char *raw = malloc(ROWLEN * ROWS);
    int s_r = LUT3D_ONE, s_b = LUT3D_ONE, iso = 100;
    lut3d_job_t j = {0};

    if (argc < 5 || !d || !rt || !raw)
        return 2;
    if (!load(argv[1], hdr, LUT3D_HEADER_SIZE, d, LUT3D_DATA_SIZE) || lut3d_parse_header(hdr) != 1)
        return 2;
    if (argc > 7) {
        s_r = lut3d_wb_scale(atoi(argv[5]), LUT3D_ONE, lut3d_header_wb_r(hdr));
        s_b = lut3d_wb_scale(atoi(argv[6]), LUT3D_ONE, lut3d_header_wb_b(hdr));
        iso = atoi(argv[7]);
    }
    lut3d_build_runtime(rt, d, lut3d_header_black(hdr), 127, 4095, s_r, s_b);
    if (lut3d_header_flags(hdr) & LUT3D_FLAG_NO_FADE)
        lut3d_no_fade(rt);                              /* as lut3d.c */
    lut3d_set_noise(rt, iso, 127);
    if (!save(argv[4], rt, LUT3D_RT_SIZE) || !load(argv[2], raw, ROWLEN * ROWS, 0, 0))
        return 2;
    j.lut = rt; j.raw = raw; j.rowlen = ROWLEN;
    j.x1 = 8; j.y1 = 0; j.x2 = 4024; j.y2 = ROWS;
    lut3d_cfa_from_pattern(0x01000201, j.cfa);
    j.work = malloc(lut3d_work_size(&j));
    if (lut3d_process(&j) <= 0 || !save(argv[3], raw, ROWLEN * ROWS))
        return 1;
    return 0;
}
