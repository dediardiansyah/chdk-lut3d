/* Apply a .L3D to a full CHDK-packed IXUS 105 RAW exactly like the camera
   module (lut3d_core.h, same runtime set-up as lut3d.c).
   usage: runcore LUT.L3D in.raw out.raw wb_r_x1000 wb_b_x1000 iso [SET]
   SET: the shot's WB setting for version 3 files: daylight (default), auto,
   cloudy, tungsten, fluorescent, or the set number.
   (simulate.py builds it: cc -O2 -I../../../modules -o runcore runcore.c) */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lut3d_core.h"

#define W 4104
#define H 3048
#define ROWLEN (W * 3 / 2)

int main(int argc, char **argv)
{
    unsigned char hdr[LUT3D_HEADER_SIZE], anchors[LUT3D_ANCHOR_BYTES * LUT3D_MAX_TABLES];
    unsigned short *d = malloc(LUT3D_DATA_SIZE), *rt = malloc(LUT3D_RT_SIZE);
    unsigned char *raw = malloc(ROWLEN * H);
    short *cube = (short *)(d + LUT3D_SHAPER_LEN), *next = malloc(LUT3D_CUBE_BYTES);
    lut3d_job_t j = {0};
    FILE *f;
    int s_r, s_b, k, i = 0, t = 0;

    if (argc < 7) {
        fprintf(stderr, "usage: runcore LUT.L3D in.raw out.raw wb_r_x1000 wb_b_x1000 iso [SET]\n");
        return 2;
    }
    if (!d || !rt || !raw || !next)
        return 2;
    f = fopen(argv[2], "rb");
    if (!f || fread(raw, 1, ROWLEN * H, f) != ROWLEN * H) {
        fprintf(stderr, "%s: need a %d byte CHDK RAW\n", argv[2], ROWLEN * H);
        return 1;
    }
    fclose(f);
    j.raw = raw; j.rowlen = ROWLEN;
    j.x1 = 8; j.y1 = 22; j.x2 = 4024; j.y2 = 3028;
    lut3d_cfa_from_pattern(0x01000201, j.cfa);

    /* version 2: shaper + cube; version 3: shaper + the cube(s) for this shot, like lut3d.c */
    f = fopen(argv[1], "rb");
    if (!f || fread(hdr, 1, LUT3D_HEADER_SIZE, f) != LUT3D_HEADER_SIZE || lut3d_parse_header(hdr) != 1) {
        fprintf(stderr, "%s: not a usable .L3D\n", argv[1]);
        return 1;
    }
    k = lut3d_header_tables(hdr);
    if ((k > 1 && (fread(anchors, 1, LUT3D_ANCHOR_BYTES * k, f) != LUT3D_ANCHOR_BYTES * (size_t)k
                   || !lut3d_anchors_ok(anchors, k)))
        || fread(d, 2, LUT3D_SHAPER_LEN, f) != LUT3D_SHAPER_LEN || !lut3d_payload_ok(d)) {
        fprintf(stderr, "%s: not a usable .L3D\n", argv[1]);
        return 1;
    }
    if (k > 1) {
        static const char *names[] = {"daylight", "auto", "cloudy", "tungsten", "fluorescent"};
        int lr, lb, set = LUT3D_SET_DAYLIGHT, s;
        if (argc > 7) {
            set = atoi(argv[7]);
            for (s = 0; s < 5; s++)
                if (strcmp(argv[7], names[s]) == 0) set = s;
        }
        lut3d_light_wb(&j, 127, 4095, &lr, &lb);
        i = lut3d_blend_pos(anchors, k, set, lut3d_header_default(hdr), lr, lb, &t);
        fprintf(stderr, "light %d %d (B/R %.2f) set %d: cube %d + %d/64\n", lr, lb, lr ? (double)lb / lr : 0.0,
                set, i, t >> 6);
    }
    if (fseek(f, lut3d_cube_offset(k, i), SEEK_SET) || fread(cube, 2, LUT3D_CUBE_LEN, f) != LUT3D_CUBE_LEN
        || (t && fread(next, 2, LUT3D_CUBE_LEN, f) != LUT3D_CUBE_LEN)) {
        fprintf(stderr, "%s: truncated\n", argv[1]);
        return 1;
    }
    fclose(f);
    if (t)
        lut3d_blend_cube(cube, next, LUT3D_CUBE_LEN, t);

    s_r = lut3d_wb_scale(atoi(argv[4]), LUT3D_ONE, lut3d_header_wb_r(hdr));
    s_b = lut3d_wb_scale(atoi(argv[5]), LUT3D_ONE, lut3d_header_wb_b(hdr));
    lut3d_build_runtime(rt, d, lut3d_header_black(hdr), 127, 4095, s_r, s_b);
    if (lut3d_header_flags(hdr) & LUT3D_FLAG_NO_FADE)
        lut3d_no_fade(rt);
    lut3d_set_noise(rt, atoi(argv[6]), 127);
    j.lut = rt;
    j.work = malloc(lut3d_work_size(&j));
    if (lut3d_process(&j) <= 0) {
        fprintf(stderr, "nothing processed\n");
        return 1;
    }
    f = fopen(argv[3], "wb");
    if (!f || fwrite(raw, 1, ROWLEN * H, f) != ROWLEN * H) {
        fprintf(stderr, "%s: cannot write\n", argv[3]);
        if (f) fclose(f);
        return 1;
    }
    fclose(f);
    return 0;
}
