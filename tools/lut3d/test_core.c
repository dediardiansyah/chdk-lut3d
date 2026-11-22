/*
 * Host-side tests for modules/lut3d_core.h
 *
 *   cc -O2 -Wall -I../../modules -o test_core test_core.c
 *   ./test_core DIR
 *
 * DIR must contain IDENTITY.L3D, SWAPRB.L3D, MONO.L3D, MONOWB.L3D (mono with
 * --wb-mult 1.6,1.76), MONOT.L3D (--wb-mult 0.895,3.049) and the reference
 * vectors SWAPRB.TXT, MONO.TXT, MONOWB.TXT, MONOT.TXT (see run_tests.sh /
 * gen_vectors.py).
 *
 * Uses a synthetic RAW buffer laid out like the IXUS 105:
 * 4104 x 3048, 12-bit packed, active area (8,22)-(4024,3028), CFA G B / R G.
 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "lut3d_core.h"

#define W        4104
#define H        3048
#define ROWLEN   (W * 12 / 8)
#define RAWSIZE  (ROWLEN * H)
#define BLACK    127
#define WHITE    4095
#define CFA_PAT  0x01000201     /* platform_camera.h cam_CFAPattern: G B / R G */
#define AX1 8
#define AY1 22
#define AX2 4024
#define AY2 3028

#define MAX3(a, b, c) ((a) > (b) ? ((a) > (c) ? (a) : (c)) : ((b) > (c) ? (b) : (c)))

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static const char *dir;
static unsigned char *raw, *ref;
static unsigned *work;          /* lut3d_process work buffer, for the whole active width */

/* Load a .L3D file. Returns the file payload, hdr gets the header. */
static unsigned short *load_payload(const char *name, unsigned char hdr[LUT3D_HEADER_SIZE])
{
    char fn[512];
    FILE *f;
    unsigned short *d;
    snprintf(fn, sizeof(fn), "%s/%s", dir, name);
    f = fopen(fn, "rb");
    if (!f) { perror(fn); exit(2); }
    if (fread(hdr, 1, LUT3D_HEADER_SIZE, f) != LUT3D_HEADER_SIZE || lut3d_parse_header(hdr) != 1) {
        printf("%s: bad header\n", fn); exit(2);
    }
    CHECK(lut3d_header_black(hdr) == BLACK, "%s: header black %d", name, lut3d_header_black(hdr));
    d = malloc(LUT3D_DATA_SIZE);
    if (fread(d, 1, LUT3D_DATA_SIZE, f) != LUT3D_DATA_SIZE) { printf("%s: truncated\n", fn); exit(2); }
    fclose(f);
    return d;
}

/* Runtime tables for a payload: camera black BLACK, white WHITE, WB scale s_r, s_b */
static unsigned short *runtime(const unsigned short *payload, int s_r, int s_b)
{
    unsigned short *rt = malloc(LUT3D_RT_SIZE);
    lut3d_build_runtime(rt, payload, BLACK, BLACK, WHITE, s_r, s_b);
    return rt;
}

/* Runtime tables of a file, camera WB equal to the file's reference */
static unsigned short *load_l3d(const char *name)
{
    unsigned char hdr[LUT3D_HEADER_SIZE];
    unsigned short *payload = load_payload(name, hdr), *rt = runtime(payload, LUT3D_ONE, LUT3D_ONE);
    free(payload);
    return rt;
}
static int getpx_buf(const unsigned char *buf, int x, int y)
{
    int p[4];
    lut3d_unpack4(buf + y * ROWLEN + (x / 4) * 6, p);
    return p[x % 4];
}
#define getpx(x, y) getpx_buf(raw, x, y)

static void setpx_buf(unsigned char *buf, int x, int y, int v)
{
    int p[4];
    unsigned char *a = buf + y * ROWLEN + (x / 4) * 6;
    lut3d_unpack4(a, p);
    p[x % 4] = v;
    lut3d_pack4(a, p);
}
#define setpx(x, y, v) setpx_buf(raw, x, y, v)

static void setup_job(lut3d_job_t *j, const unsigned short *d, unsigned char *buf)
{
    memset(j, 0, sizeof(*j));
    j->lut = d;
    j->raw = buf;
    j->rowlen = ROWLEN;
    j->x1 = AX1; j->y1 = AY1; j->x2 = AX2; j->y2 = AY2;
    lut3d_cfa_from_pattern(CFA_PAT, j->cfa);
    j->work = work;
}

/* any byte pattern is a valid 12-bit packed image */
static void fill_random(unsigned char *buf, unsigned seed)
{
    int i;
    srand(seed);
    for (i = 0; i < RAWSIZE; i++)
        buf[i] = rand() & 0xFF;
}

/* colour (0=R,1=G,2=B) of the photosite at absolute (x,y) for CFA_PAT */
static int colour_at(int x, int y)
{
    unsigned char cfa[4];
    lut3d_cfa_from_pattern(CFA_PAT, cfa);
    return cfa[((y - AY1) & 1) * 2 + ((x - AX1) & 1)];
}

/* Fill the active area with one camera-RGB colour (raw values incl. black) */
static void fill_colour(int r, int g, int b)
{
    int x, y;
    for (y = AY1; y < AY2; y++)
        for (x = AX1; x < AX2; x++) {
            int c = colour_at(x, y);
            setpx(x, y, c == 0 ? r : c == 1 ? g : b);
        }
}

static void read_block(int *r, int *g1, int *g2, int *b)
{
    *g1 = getpx(AX1, AY1);      *b = getpx(AX1 + 1, AY1);
    *r  = getpx(AX1, AY1 + 1);  *g2 = getpx(AX1 + 1, AY1 + 1);
}

static void test_pack(void)
{
    int p[4] = {0x123, 0xABC, 0xFFF, 0x001}, q[4], i, k;
    unsigned char a[12];
    unsigned char cfa[4];

    lut3d_pack4(a, p);
    lut3d_unpack4(a, q);
    for (i = 0; i < 4; i++) CHECK(p[i] == q[i], "pack/unpack %d: %x != %x", i, p[i], q[i]);

    /* must match core/raw.c get_raw_pixel for 12 bit */
    CHECK(q[0] == (((unsigned short)a[1] << 4) | (a[0] >> 4)), "layout p0");
    CHECK(q[1] == (((unsigned short)(a[0] & 0x0F) << 8) | a[3]), "layout p1");
    CHECK(q[2] == (((unsigned short)a[2] << 4) | (a[5] >> 4)), "layout p2");
    CHECK(q[3] == (((unsigned short)(a[5] & 0x0F) << 8) | a[4]), "layout p3");
    CHECK(lut3d_cfa_from_pattern(CFA_PAT, cfa) && cfa[0] == 1 && cfa[1] == 2 && cfa[2] == 0 && cfa[3] == 1,
          "CFA decode G B / R G");

    /* word macros == byte functions, both directions, random data */
    srand(7);
    for (k = 0; k < 100000; k++) {
        int bp[8], wp[8], v[8], unpack_ok = 1;
        unsigned w[3], w2[3];
        unsigned char b2[12];
        for (i = 0; i < 12; i++) a[i] = rand() & 0xFF;
        memcpy(w, a, 12);                       /* little endian host, like the camera */
        lut3d_unpack4(a, bp); lut3d_unpack4(a + 6, bp + 4);
        wp[0] = LUT3D_P0(w[0]); wp[1] = LUT3D_P1(w[0]); wp[2] = LUT3D_P2(w[0], w[1]); wp[3] = LUT3D_P3(w[1]);
        wp[4] = LUT3D_P4(w[1]); wp[5] = LUT3D_P5(w[1], w[2]); wp[6] = LUT3D_P6(w[2]); wp[7] = LUT3D_P7(w[2]);
        for (i = 0; i < 8; i++)
            if (bp[i] != wp[i]) unpack_ok = 0;

        for (i = 0; i < 8; i++) v[i] = rand() & 0xFFF;
        lut3d_pack4(b2, v); lut3d_pack4(b2 + 6, v + 4);
        w2[0] = LUT3D_W0(v[0], v[1], v[2]);
        w2[1] = LUT3D_W1(v[2], v[3], v[4], v[5]);
        w2[2] = LUT3D_W2(v[5], v[6], v[7]);

        if (!unpack_ok || memcmp(w2, b2, 12) != 0) {
            CHECK(0, "word pack/unpack differs from byte version (iteration %d)", k);
            break;
        }
    }
}

/* runtime shaper entry -> file shaper coordinate (cell << 8 | 8-bit fraction, low bit lost) */
#define RT_COORD(e) (((((e) >> 7) & 15) << 8) | (((e) & 127) << 1))

static void test_runtime(void)
{
    unsigned char hdr[LUT3D_HEADER_SIZE];
    unsigned short *p = load_payload("MONO.L3D", hdr);
    unsigned short *rt = malloc(LUT3D_RT_SIZE);
    const short *fc = (const short *)(p + LUT3D_SHAPER_LEN), *rc;
    int i, c, ok = 1, knee = BLACK + (((WHITE - BLACK) * LUT3D_KNEE_256) >> 8);

    /* WB scale 1, same black: coordinates of the file, cube unchanged */
    lut3d_build_runtime(rt, p, BLACK, BLACK, WHITE, LUT3D_ONE, LUT3D_ONE);
    rc = (const short *)(rt + 3 * LUT3D_RT_SHAPER_LEN);
    for (c = 0; c < 3; c++)
        for (i = 0; i < LUT3D_RT_SHAPER_LEN; i++) {
            int k = 2 * i < BLACK ? BLACK >> 1 : i;
            if (RT_COORD(rt[c * LUT3D_RT_SHAPER_LEN + i]) != (p[k] & ~1)) ok = 0;
        }
    for (i = 0; i < LUT3D_CUBE_LEN; i++)
        if (rc[i / 3 * LUT3D_SR + i % 3] != fc[i]) ok = 0;
    for (i = 3; i < LUT3D_RT_CUBE_LEN; i += LUT3D_SR)
        if (rc[i]) ok = 0;                                  /* padding */
    CHECK(ok, "runtime tables with WB scale 1 differ from the file");

    /* fade level: 0 below the knee, 31 at white, rising in between */
    ok = 1;
    for (i = 0; i < LUT3D_RT_SHAPER_LEN; i++) {
        int f = rt[LUT3D_RT_SHAPER_LEN + i] >> 11;          /* G shaper */
        if (2 * i + 1 <= knee && f) ok = 0;
        if (i && f < (rt[LUT3D_RT_SHAPER_LEN + i - 1] >> 11)) ok = 0;
        if ((rt[i] >> 11) != (LUT3D_BIAS >> 11) || (rt[2 * LUT3D_RT_SHAPER_LEN + i] >> 11) != (LUT3D_BIAS >> 11))
            ok = 0;                                         /* R, B: only the BIAS */
    }
    CHECK(ok && (rt[2 * LUT3D_RT_SHAPER_LEN - 1] >> 11) == 31, "runtime fade levels");

    /* camera black 6 DN higher: coordinates shift by 3 entries */
    lut3d_build_runtime(rt, p, BLACK, BLACK + 6, WHITE, LUT3D_ONE, LUT3D_ONE);
    ok = 1;
    for (i = (BLACK + 6 + 1) / 2; i < LUT3D_RT_SHAPER_LEN; i++)
        if (RT_COORD(rt[LUT3D_RT_SHAPER_LEN + i]) != (p[i - 3] & ~1)) ok = 0;
    CHECK(ok, "runtime shaper not shifted for a higher black level");

    /* R scale 2.0: raw (v - black) looks up file raw 2(v - black) + black; R delta halved */
    lut3d_build_runtime(rt, p, BLACK, BLACK, WHITE, 2 * LUT3D_ONE, LUT3D_ONE);
    rc = (const short *)(rt + 3 * LUT3D_RT_SHAPER_LEN);
    ok = 1;
    for (i = (BLACK + 1) / 2; i < LUT3D_RT_SHAPER_LEN; i++)
        if (RT_COORD(rt[i]) != (p[(2 * (2 * i - BLACK) + BLACK) >> 1] & ~1)) ok = 0;
    for (i = 0; i < LUT3D_CUBE_LEN; i += 3) {
        const short *n = rc + i / 3 * LUT3D_SR;
        if (abs((n[0] - 2) - (fc[i] - 2) / 2) > 1 || n[1] != fc[i + 1] || n[2] != fc[i + 2]) ok = 0;
    }
    CHECK(ok, "runtime tables wrong for WB scale 2.0");

    CHECK(lut3d_wb_scale(1600, LUT3D_ONE, 1600) == LUT3D_ONE, "wb scale 1.0");
    CHECK(lut3d_wb_scale(1600, 2 * LUT3D_ONE, 1600) == 2 * LUT3D_ONE, "wb scale with calibration 2.0");
    CHECK(lut3d_wb_scale(2400, LUT3D_ONE, 1600) == LUT3D_ONE * 3 / 2, "wb scale 1.5");
    CHECK(lut3d_wb_scale(0, LUT3D_ONE, 1600) == LUT3D_ONE, "wb scale invalid input");
    CHECK(lut3d_wb_scale(3049, LUT3D_ONE, 1000) == (3049 * LUT3D_ONE + 500) / 1000, "wb scale 3.05 (tungsten, 1/1 file)");
    CHECK(lut3d_wb_scale(9000, LUT3D_ONE, 1000) == LUT3D_WB_MAX && lut3d_wb_scale(100, LUT3D_ONE, 1000) == LUT3D_WB_MIN, "wb scale clamp");
    free(rt);
    free(p);
}

/* Version 3 files: header, offsets, anchor checks, cube choice and blend */
static void put16(unsigned char *p, int v) { p[0] = v & 255; p[1] = (v >> 8) & 255; }

static void test_tables(void)
{
    unsigned char h[LUT3D_HEADER_SIZE], a[8 * 4];
    short dst[5] = {0, 100, -100, 32767, 7}, src[5] = {4096, -100, 100, -32768, 7};
    int t, i;

    memset(h, 0, sizeof(h));
    memcpy(h, "L3D3", 4);
    put16(h + 4, LUT3D_N); put16(h + 8, LUT3D_SHAPER_LEN); put16(h + 10, LUT3D_DELTA_SHIFT);
    put16(h + 16, 1000); put16(h + 18, 1000); put16(h + 20, 3); put16(h + 22, 1);
    CHECK(lut3d_parse_header(h) == 1 && lut3d_header_tables(h) == 3 && lut3d_header_default(h) == 1, "v3 header");
    put16(h + 22, 3);
    CHECK(lut3d_parse_header(h) == 0, "v3 header: default beyond the tables");
    put16(h + 22, 0); put16(h + 20, 1);
    CHECK(lut3d_parse_header(h) == 0, "v3 header: one table");
    put16(h + 20, LUT3D_MAX_TABLES + 1);
    CHECK(lut3d_parse_header(h) == 0, "v3 header: too many tables");
    h[3] = '2';
    CHECK(lut3d_header_tables(h) == 1 && lut3d_header_default(h) == 0, "v2 header: one table");
    CHECK(lut3d_shaper_offset(1) == 24 && lut3d_cube_offset(1, 0) == 24 + 8192, "v2 offsets");
    CHECK(lut3d_shaper_offset(3) == 48 && lut3d_cube_offset(3, 2) == 48 + 8192 + 2 * LUT3D_CUBE_BYTES, "v3 offsets");

    /* anchors: preset set daylight 1.46/1.87, lamp 1.10/3.00; Auto set
       shade-ish 1.80/1.50, daylight 1.46/1.87 */
    {
        static const int an[4][3] = {{0, 1460, 1870}, {0, 1100, 3000}, {1, 1800, 1500}, {1, 1460, 1870}};
        for (i = 0; i < 4; i++) {
            put16(a + 8 * i, an[i][0]); put16(a + 8 * i + 2, an[i][1]); put16(a + 8 * i + 4, an[i][2]); put16(a + 8 * i + 6, 0);
        }
    }
    CHECK(lut3d_anchors_ok(a, 4), "anchors: sets in order, B/R rising within a set");
    CHECK(lut3d_anchors_ok(a, 2), "anchors: preset set only");
    put16(a + 10, 1460); put16(a + 12, 1870);           /* anchor 1: R/G at +2, B/G at +4 */
    CHECK(!lut3d_anchors_ok(a, 4), "anchors: two with the same B/R");
    put16(a + 10, 1100); put16(a + 12, 0);
    CHECK(!lut3d_anchors_ok(a, 4), "anchors: zero light");
    put16(a + 12, 3000);
    put16(a, 1);
    CHECK(!lut3d_anchors_ok(a, 4), "anchors: Auto set before the preset set");
    put16(a, 0);

    i = lut3d_blend_pos(a, 4, 0, 1, 1460, 1870, &t);
    CHECK(i == 0 && t == 0, "preset, on an anchor: that cube alone (%d %d)", i, t);
    i = lut3d_blend_pos(a, 4, 1, 0, 1460, 1870, &t);
    CHECK(i == 3 && t == 0, "Auto, on an anchor: that cube of the Auto set (%d %d)", i, t);
    i = lut3d_blend_pos(a, 4, 0, 0, 2500, 1000, &t);
    CHECK(i == 0 && t == 0, "below the first anchor: first cube of the set (%d %d)", i, t);
    i = lut3d_blend_pos(a, 4, 1, 0, 800, 3500, &t);
    CHECK(i == 3 && t == 0, "Auto, beyond the last anchor: last cube of the set (%d %d)", i, t);
    i = lut3d_blend_pos(a, 4, 0, 1, 0, 3500, &t);
    CHECK(i == 1 && t == 0, "unknown light: default cube of the set (%d %d)", i, t);
    i = lut3d_blend_pos(a, 4, 1, 5, 0, 0, &t);
    CHECK(i == 3 && t == 0, "unknown light, default beyond the set: its last cube (%d %d)", i, t);
    i = lut3d_blend_pos(a, 2, LUT3D_SET_AUTO, 0, 1100, 3000, &t);
    CHECK(i == 1 && t == 0, "Auto WB, file without an Auto set: daylight set (%d %d)", i, t);
    i = lut3d_blend_pos(a, 4, LUT3D_SET_TUNGSTEN, 0, 1100, 3000, &t);
    CHECK(i == 1 && t == 0, "Tungsten, file without a Tungsten set: daylight set (%d %d)", i, t);
    put16(a + 24, LUT3D_SET_MAX + 1);
    CHECK(!lut3d_anchors_ok(a, 4), "anchors: set number beyond LUT3D_SET_MAX");
    put16(a + 24, LUT3D_SET_TUNGSTEN);
    CHECK(lut3d_anchors_ok(a, 4), "anchors: daylight, auto, tungsten sets");
    i = lut3d_blend_pos(a, 4, LUT3D_SET_TUNGSTEN, 0, 1460, 1870, &t);
    CHECK(i == 3 && t == 0, "Tungsten: its own cube (%d %d)", i, t);
    put16(a + 24, LUT3D_SET_AUTO);
    {   /* half way in B/R between daylight and lamp */
        int q0 = lut3d_wb_q(1460, 1870), q1 = lut3d_wb_q(1100, 3000), b = (1000 * (q0 + q1) / 2 + 2048) / 4096;
        i = lut3d_blend_pos(a, 4, 0, 0, 1000, b, &t);
        CHECK(i == 0 && t >= 2048 - 64 && t <= 2048 + 64 && (t & 63) == 0, "half way: cube 0 + 1/2 (%d %d)", i, t);
    }
    lut3d_blend_cube(dst, src, 5, 0);
    CHECK(dst[0] == 0 && dst[1] == 100 && dst[3] == 32767, "blend t = 0 keeps the cube");
    lut3d_blend_cube(dst, src, 5, 2048);
    CHECK(dst[0] == 2048 && dst[1] == 0 && dst[2] == 0 && dst[3] == 0 && dst[4] == 7, "blend t = 1/2 (%d %d %d %d %d)",
          dst[0], dst[1], dst[2], dst[3], dst[4]);
}

/* Scene light from the RAW (lut3d_light_wb) */
static void test_light(void)
{
    lut3d_job_t j;
    int r, b, x, y, ok;

    memset(&j, 0, sizeof(j));
    j.raw = raw; j.rowlen = ROWLEN; j.x1 = AX1; j.y1 = AY1; j.x2 = AX2; j.y2 = AY2;
    lut3d_cfa_from_pattern(CFA_PAT, j.cfa);
    fill_colour(BLACK + 800, BLACK + 1200, BLACK + 600);
    ok = lut3d_light_wb(&j, BLACK, WHITE, &r, &b);
    CHECK(ok && abs(r - 1500) <= 1 && abs(b - 2000) <= 1, "light of a flat colour: %d %d (want 1500 2000)", r, b);
    /* top half bright and warm, bottom half dark and blue: the brightest 30% decide */
    for (y = AY1; y < AY2; y++)
        for (x = AX1; x < AX2; x++) {
            int c = colour_at(x, y), top = y < (AY1 + AY2) / 2;
            setpx(x, y, BLACK + (c == 0 ? (top ? 1600 : 300) : c == 1 ? (top ? 2000 : 700) : (top ? 1000 : 900)));
        }
    ok = lut3d_light_wb(&j, BLACK, WHITE, &r, &b);
    CHECK(ok && abs(r - 1250) <= 1 && abs(b - 2000) <= 1, "light from the bright part: %d %d (want 1250 2000)", r, b);
    fill_colour(WHITE, WHITE, WHITE);                       /* all clipped: unknown */
    CHECK(!lut3d_light_wb(&j, BLACK, WHITE, &r, &b) && r == 0 && b == 0, "light of a blown frame is unknown");
}

/* Identity must stay exact for any camera WB */
/* render 'canon' files carry LUT3D_FLAG_NO_FADE; lut3d_no_fade clears the
   fade levels and nothing else, so a blown highlight gets the full delta */
static void test_no_fade(void)
{
    unsigned char hdr[LUT3D_HEADER_SIZE], hdr_lin[LUT3D_HEADER_SIZE];
    unsigned short *p = load_payload("MONOC.L3D", hdr), *q = load_payload("MONO.L3D", hdr_lin);
    unsigned short *rt = malloc(LUT3D_RT_SIZE), *ref = malloc(LUT3D_RT_SIZE);
    int i, ok = 1, dr, dg, db, fr, fg, fb;

    CHECK(lut3d_parse_header(hdr) == 1 && (lut3d_header_flags(hdr) & LUT3D_FLAG_NO_FADE), "canon file without no-fade flag");
    CHECK(lut3d_header_flags(hdr_lin) == 0, "linear file has flags");
    lut3d_build_runtime(rt, p, BLACK, BLACK, WHITE, LUT3D_ONE, LUT3D_ONE);
    memcpy(ref, rt, LUT3D_RT_SIZE);
    CHECK(lut3d_fade_level(rt, WHITE) == 31, "fade level at white before lut3d_no_fade");
    lut3d_no_fade(rt);
    for (i = 0; i < LUT3D_RT_SIZE / 2; i++) {
        unsigned short want = (i >= LUT3D_RT_SHAPER_LEN && i < 2 * LUT3D_RT_SHAPER_LEN) ? (ref[i] & LUT3D_XMASK) : ref[i];
        if (rt[i] != want) ok = 0;
    }
    CHECK(ok && lut3d_fade_level(rt, WHITE) == 0, "lut3d_no_fade changed more than the fade levels");
    /* a coloured block with a clipped photosite (m = white): full delta, not
       faded to 0 (mono changes a colour) */
    lut3d_delta(rt, 2000, 1200, 800, WHITE, &dr, &dg, &db);
    lut3d_delta_xy(rt, rt[1000] & LUT3D_XMASK, rt[LUT3D_RT_SHAPER_LEN + 600] & LUT3D_XMASK,
                   rt[2 * LUT3D_RT_SHAPER_LEN + 400] & LUT3D_XMASK, 0, &fr, &fg, &fb);
    CHECK(dr == fr && dg == fg && db == fb && (dr | dg | db), "no-fade delta in a clipped block %d %d %d", dr, dg, db);
    lut3d_delta(ref, 2000, 1200, 800, WHITE, &fr, &fg, &fb);
    CHECK(!(fr | fg | fb), "with the fade the same block is unchanged");
    /* a blown photosite takes the delta, a zeroed one (defect marker) never */
    CHECK(lut3d_add(WHITE, -900) == WHITE - 900 && lut3d_add(WHITE, 50) == WHITE, "clipped photosite not changed");
    CHECK(lut3d_add(0, 500) == 0 && lut3d_add(0, -5) == 0 && lut3d_add(3, -50) == 1, "zero / low photosite wrong");
    free(rt);
    free(ref);
    free(p);
    free(q);
}

/* corrupt shapers are rejected; a block whose G and left neighbour's G are
   both zeroed photosites gets the right neighbour's G */
static void test_checks(void)
{
    unsigned char hdr[LUT3D_HEADER_SIZE];
    unsigned short *p = load_payload("MONO.L3D", hdr);
    unsigned short keep;
    int r = 800, g = 0, b = 500;

    CHECK(lut3d_payload_ok(p), "good payload rejected");
    keep = p[100];
    p[100] = 0x1000;                                    /* cell 16: outside the grid */
    CHECK(!lut3d_payload_ok(p), "shaper entry outside the grid accepted");
    p[100] = p[99] ? p[99] - 1 : keep;                  /* decreasing */
    CHECK(p[99] == 0 || !lut3d_payload_ok(p), "decreasing shaper accepted");
    p[100] = keep;
    free(p);

    p = load_l3d("MONO.L3D");
    lut3d_robust(p, 820, 0, 510, &r, &g, &b, 790, 600, 490);
    CHECK(g == 600 && r == 800 && b == 500, "zeroed G next to a zeroed G: %d %d %d", r, g, b);
    free(p);
}

static void test_identity_any_wb(void)
{
    unsigned char hdr[LUT3D_HEADER_SIZE];
    unsigned short *p = load_payload("IDENTITY.L3D", hdr), *rt = runtime(p, 5000, 3000);
    lut3d_job_t j;
    fill_random(raw, 9);
    memcpy(ref, raw, RAWSIZE);
    setup_job(&j, rt, raw);
    lut3d_process(&j);
    CHECK(memcmp(raw, ref, RAWSIZE) == 0, "identity changes the RAW with WB scale 1.22/0.73");
    free(rt);
    free(p);
}

/* A LUT made for the reference WB and adapted at runtime to the camera WB
   (1.6 / 1.76) must be as accurate as a LUT made directly for that WB
   (MONOWB.L3D, --wb-mult 1.6,1.76), in mid tones and in highlights. Both are
   compared with the colour model at the camera WB (MONOWB.TXT). */
static void test_wb_adapt(const char *direct, const char *vectors, int cam_r, int cam_b, double fmid, double fhigh)
{
    unsigned char ha[LUT3D_HEADER_SIZE], hb[LUT3D_HEADER_SIZE];
    unsigned short *pa = load_payload("MONO.L3D", ha), *pb = load_payload(direct, hb);
    int s_r = lut3d_wb_scale(cam_r, LUT3D_ONE, lut3d_header_wb_r(ha));
    int s_b = lut3d_wb_scale(cam_b, LUT3D_ONE, lut3d_header_wb_b(ha));
    unsigned short *ra = runtime(pa, s_r, s_b), *rb = runtime(pb, LUT3D_ONE, LUT3D_ONE);
    char fn[512];
    FILE *f;
    int r, g, b, c, m, n = 0, nh = 0;
    double ie[3], me[3], ea = 0, eb = 0, eah = 0, ebh = 0;

    snprintf(fn, sizeof(fn), "%s/%s", dir, vectors);
    f = fopen(fn, "r");
    if (!f) { perror(fn); exit(2); }
    while (fscanf(f, "%d %d %d %lf %lf %lf %lf %lf %lf", &r, &g, &b,
                  &ie[0], &ie[1], &ie[2], &me[0], &me[1], &me[2]) == 9) {
        int da[3], db[3];
        lut3d_delta(ra, r + BLACK, g + BLACK, b + BLACK, MAX3(r, g, b) + BLACK, &da[0], &da[1], &da[2]);
        lut3d_delta(rb, r + BLACK, g + BLACK, b + BLACK, MAX3(r, g, b) + BLACK, &db[0], &db[1], &db[2]);
        m = r > g ? (r > b ? r : b) : (g > b ? g : b);
        for (c = 0; c < 3; c++) {
            if (m < (WHITE - BLACK) * 8 / 10) {
                ea += fabs(da[c] - me[c]); eb += fabs(db[c] - me[c]); n++;
            } else {
                eah += fabs(da[c] - me[c]); ebh += fabs(db[c] - me[c]); nh++;
            }
        }
    }
    fclose(f);
    CHECK(n > 0 && nh > 0, "%s: not enough vectors", vectors);
    if (!n || !nh) return;
    printf("WB adaptation (ref %d/%d -> camera %d/%d, scale %.2f/%.2f), mean error vs model:\n"
           "   below 80%%: adapted %.2f DN, LUT built for it %.2f DN\n"
           "   above 80%%: adapted %.2f DN, LUT built for it %.2f DN\n",
           lut3d_header_wb_r(ha), lut3d_header_wb_b(ha), cam_r, cam_b, s_r / 4096.0, s_b / 4096.0,
           ea / n, eb / n, eah / nh, ebh / nh);
    CHECK(ea / n <= eb / n * fmid + 1.0, "WB adaptation to %d/%d less accurate in mid tones", cam_r, cam_b);
    CHECK(eah / nh <= ebh / nh * fhigh + 2.0, "WB adaptation to %d/%d less accurate in highlights", cam_r, cam_b);
    free(ra); free(rb); free(pa); free(pb);
}
static void check_identity(const unsigned short *d, int slow)
{
    int x, y, maxerr = 0, outside_changed = 0, blocks;
    lut3d_job_t j;
    clock_t t;

    fill_random(raw, 1);
    memcpy(ref, raw, RAWSIZE);
    setup_job(&j, d, raw);
    j.force_slow = slow;

    t = clock();
    blocks = lut3d_process(&j);
    printf("identity (%s path): %d blocks in %.0f ms (host)\n", slow ? "slow" : "fast", blocks,
           (clock() - t) * 1000.0 / CLOCKS_PER_SEC);
    CHECK(blocks == (AX2 - AX1) / 2 * (AY2 - AY1) / 2, "block count %d", blocks);

    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            int a = getpx_buf(ref, x, y), b = getpx_buf(raw, x, y);
            if (x < AX1 || x >= AX2 || y < AY1 || y >= AY2) {
                if (a != b) outside_changed++;
            } else if (abs(b - a) > maxerr) {
                maxerr = abs(b - a);    /* exact, including pixels below black */
            }
        }
    CHECK(maxerr == 0, "identity (%s) max error %d != 0", slow ? "slow" : "fast", maxerr);
    CHECK(outside_changed == 0, "%d pixels outside active area changed", outside_changed);
}

/* fast word path and generic byte path must give identical results */
static void test_fast_equals_slow(const unsigned short *d)
{
    static const int patterns[4] = {
        0x02010100,     /* R G / G B */
        0x01020001,     /* G R / B G */
        0x01000201,     /* G B / R G (IXUS 105) */
        0x00010102,     /* B G / G R */
    };
    /* two word-aligned windows (fast path) and a misaligned one (generic) */
    static const int x1s[3] = {AX1, AX1 + 8, AX1 + 4}, x2s[3] = {AX2, AX2 - 16, AX2 - 4};
    int p, k;
    lut3d_job_t j;

    for (p = 0; p < 4; p++)
        for (k = 0; k < 3; k++) {
            fill_random(raw, 100 + p);
            memcpy(ref, raw, RAWSIZE);

            setup_job(&j, d, raw);
            lut3d_cfa_from_pattern(patterns[p], j.cfa);
            j.x1 = x1s[k];
            j.x2 = x2s[k];
            lut3d_process(&j);

            j.raw = ref;
            j.force_slow = 1;
            lut3d_process(&j);

            CHECK(memcmp(raw, ref, RAWSIZE) == 0, "fast != slow for pattern %08x, x1=%d", patterns[p], j.x1);
        }
}
/* Hot and dead photosites must not damage the healthy photosites of their
   block (that is what made black dots with the v0.1 mono look). Flat noisy
   wall, warm light, ~0.2% isolated defects of one kind at a time (no other
   defect within 2 blocks in the same row pair: the guard compares a block
   with its left and right neighbours only). Damaged = below 35% or above
   250% of the mean of healthy photosites of that colour. Without the guard
   every defect damaged 2-3 healthy photosites; a few borderline detections
   (a defect next to a noisy-dark neighbour block) are allowed: <= 2%. */
static int defect_near(const unsigned char (*defect)[AX2 / 8 + 1], int x, int y)
{
    int bx = x & ~1, by = y & ~1, xx, yy;
    for (yy = by; yy <= by + 1; yy++)
        for (xx = bx - 4; xx <= bx + 5; xx++)
            if (xx >= 0 && (defect[yy][xx >> 3] & (1 << (xx & 7))))
                return 1;
    return 0;
}
static double gauss01(void)
{
    double u1 = (rand() + 0.5) / (RAND_MAX + 1.0), u2 = (rand() + 0.5) / (RAND_MAX + 1.0);
    return sqrt(-2 * log(u1)) * cos(6.283185307 * u2);
}

static void test_defects(const unsigned short *d, const char *name)
{
    static const char *kinds[4] = {"hot R", "hot G", "hot B", "dead G"};
    static const double level[3] = {270, 300, 126};           /* R G B above black */
    static unsigned char defect[AY2][AX2 / 8 + 1];
    int kind, x, y, x2 = AX1 + 1024, y2 = AY1 + 512;
    lut3d_job_t j;

    for (kind = 0; kind < 4; kind++) {
        int want = kind == 3 ? 1 : kind, ndef = 0, dark = 0, bright = 0, c, n[3] = {0, 0, 0};
        double sum[3] = {0, 0, 0}, mean[3];
        srand(500 + kind);
        memset(defect, 0, sizeof(defect));
        for (y = AY1; y < y2; y++)
            for (x = AX1; x < x2; x++) {
                double v;
                c = colour_at(x, y);
                v = level[c] + gauss01() * sqrt(25 + 1.5 * level[c]) + BLACK;
                if (c == want && rand() % 500 == 0 && !defect_near(defect, x, y)) {
                    v = kind == 3 ? BLACK : v + 1500;
                    defect[y][x >> 3] |= 1 << (x & 7);
                    ndef++;
                }
                setpx(x, y, v < 0 ? 0 : v > 4095 ? 4095 : (int)v);
            }
        setup_job(&j, d, raw);
        j.x2 = x2; j.y2 = y2;
        lut3d_process(&j);

        for (y = AY1; y < y2; y++)
            for (x = AX1; x < x2; x++)
                if (!(defect[y][x >> 3] & (1 << (x & 7)))) {
                    c = colour_at(x, y);
                    sum[c] += getpx(x, y) - BLACK; n[c]++;
                }
        for (c = 0; c < 3; c++) mean[c] = sum[c] / n[c];
        for (y = AY1; y < y2; y++)
            for (x = AX1; x < x2; x++)
                if (!(defect[y][x >> 3] & (1 << (x & 7)))) {
                    int v = getpx(x, y) - BLACK;
                    c = colour_at(x, y);
                    if (v < mean[c] * 0.35) dark++;
                    if (v > mean[c] * 2.5) bright++;
                }
        printf("%s %-6s: %3d defects -> healthy photosites made dark %d, bright %d\n",
               name, kinds[kind], ndef, dark, bright);
        CHECK((dark + bright) * 50 <= ndef, "%s %s: %d defects damaged %d/%d healthy photosites",
              name, kinds[kind], ndef, dark, bright);
    }
}

/* The firmware zeroes the photosites of its factory defect map (about 0.1%,
   some in neighbouring blocks) and fills them in later. They must stay 0,
   and must not damage the healthy photosites of their block. */
static void test_zeroed(const unsigned short *d, const char *name)
{
    static const double level[3] = {250, 360, 210};           /* R G B above black, like the wall DNG */
    int x, y, c, nz = 0, kept = 0, dark = 0, bright = 0, n[3] = {0, 0, 0}, x2 = AX1 + 2048, y2 = AY1 + 1024;
    double sum[3] = {0, 0, 0}, mean[3];
    lut3d_job_t j;

    srand(77);
    for (y = AY1; y < y2; y++)
        for (x = AX1; x < x2; x++) {
            double v;
            c = colour_at(x, y);
            v = level[c] + gauss01() * 14 + BLACK;
            setpx(x, y, (int)v);
        }
    for (y = AY1; y < y2; y++)                  /* zeros, about 1 in 1000, plus pairs */
        for (x = AX1; x < x2; x++)
            if (rand() % 1000 == 0) {
                setpx(x, y, 0);
                if (rand() % 6 == 0 && x + 2 < x2) setpx(x + 2, y, 0);  /* same colour, next block */
            }
    memcpy(ref, raw, RAWSIZE);
    setup_job(&j, d, raw);
    j.x2 = x2; j.y2 = y2;
    lut3d_process(&j);

    for (y = AY1; y < y2; y++)
        for (x = AX1; x < x2; x++) {
            if (getpx_buf(ref, x, y) == 0) { nz++; kept += getpx(x, y) == 0; continue; }
            c = colour_at(x, y); sum[c] += getpx(x, y) - BLACK; n[c]++;
        }
    for (c = 0; c < 3; c++) mean[c] = sum[c] / n[c];
    for (y = AY1; y < y2; y++)
        for (x = AX1; x < x2; x++)
            if (getpx_buf(ref, x, y) != 0) {
                int v = getpx(x, y) - BLACK;
                c = colour_at(x, y);
                if (v < mean[c] * 0.6) dark++;
                if (v > mean[c] * 1.6) bright++;
            }
    printf("%s zeroed photosites: %d, kept at 0: %d, healthy photosites made dark %d, bright %d\n",
           name, nz, kept, dark, bright);
    CHECK(kept == nz, "%s: %d zeroed photosites were changed", name, nz - kept);
    CHECK(dark == 0 && bright == 0, "%s: zeroed photosites damaged %d/%d healthy ones", name, dark, bright);
}

/* Real features one block wide must keep their own colour delta (the hot
   pixel guard must not mistake them for defects), glints must be faded by
   their own photosites, and a lone hot photosite must not damage its block.
   One row pair, background blocks with one feature block in the middle. */
static int check_feature(const unsigned short *d, const char *name, const int bg[3], const int fg[3], int hot_r)
{
    int x, y, k, bad = 0, zero = 0, maxchg = 0, px[4], out[4], er, eg, eb, m, mask = 0, dr, dg, db;
    int x1 = AX1, x2 = AX1 + 64, fx = AX1 + 20;       /* feature block at x = fx */
    unsigned char cfa[4];
    lut3d_job_t j;
    lut3d_cfa_from_pattern(CFA_PAT, cfa);
    for (y = AY1; y < AY1 + 2; y++)
        for (x = x1; x < x2; x++) {
            int c = colour_at(x, y);
            const int *v = (x >> 1) == (fx >> 1) ? fg : bg;
            setpx(x, y, v[c]);
        }
    if (hot_r) setpx(fx, AY1 + 1, fg[0] + hot_r);     /* R photosite of the block (G B / R G) */
    for (k = 0; k < 4; k++) px[k] = getpx(fx + (k & 1), AY1 + (k >> 1));    /* G1 B R G2 */
    setup_job(&j, d, raw);
    j.x1 = x1; j.x2 = x2; j.y2 = AY1 + 2;
    lut3d_process(&j);
    for (k = 0; k < 4; k++) out[k] = getpx(fx + (k & 1), AY1 + (k >> 1));

    /* expected: the block's own estimate, or the background R if R is a hot photosite */
    er = hot_r ? bg[0] : px[2]; eg = lut3d_gavg(px[0], px[3]); eb = px[1];
    if (hot_r) mask = 1;
    m = lut3d_block_max(px[2], px[0], px[3], px[1], er, eg, eb, mask);
    lut3d_delta(d, er, eg, eb, m, &dr, &dg, &db);
    {
        int exp[4] = {lut3d_add(px[0], dg), lut3d_add(px[1], db), lut3d_add(px[2], dr), lut3d_add(px[3], dg)};
        for (k = 0; k < 4; k++) {
            if (hot_r && k == 2) continue;                /* the hot photosite itself */
            if (abs(out[k] - exp[k]) > 2) bad++;
            if (out[k] == 0) zero++;
            if (abs(out[k] - px[k]) > maxchg) maxchg = abs(out[k] - px[k]);
        }
        printf("%s: in G%d B%d R%d G%d -> out G%d B%d R%d G%d (expected G%d B%d R%d G%d)\n", name,
               px[0], px[1], px[2], px[3], out[0], out[1], out[2], out[3], exp[0], exp[1], exp[2], exp[3]);
    }
    CHECK(bad == 0, "%s: feature block did not get its own delta", name);
    CHECK(zero == 0, "%s: a photosite was written as 0 (defect marker)", name);
    return maxchg;
}

static void test_features(const unsigned short *swap, const unsigned short *mono)
{
    static const int red[3] = {BLACK + 1200, BLACK + 300, BLACK + 150};
    static const int grey[3] = {BLACK + 1011, BLACK + 1500, BLACK + 860};
    static const int dark[3] = {BLACK + 100, BLACK + 150, BLACK + 86};
    static const int sky[3] = {BLACK + 300, BLACK + 700, BLACK + 1400};
    static const int glint[3] = {4000, 4000, 4000};
    static const int wall[3] = {BLACK + 600, BLACK + 900, BLACK + 520};
    int chg;
    check_feature(swap, "swap-rb: grey line on red", red, grey, 0);
    check_feature(swap, "swap-rb: dark line on red", red, dark, 0);
    check_feature(mono, "mono: grey line on red", red, grey, 0);
    check_feature(mono, "mono: dark wire on blue sky", sky, dark, 0);
    chg = check_feature(swap, "swap-rb: near-clipped glint on red", red, glint, 0);
    {
        int dr, dg, db, full;                   /* the same delta without fade (m = 0) */
        lut3d_delta(swap, glint[0], glint[1], glint[2], 0, &dr, &dg, &db);
        full = MAX3(abs(dr), abs(dg), abs(db));
        printf("   glint change %d DN, without highlight fade %d DN\n", chg, full);
        CHECK(chg * 10 < full * 6, "glint changed by %d of %d DN: highlight fade not applied", chg, full);
    }
    check_feature(swap, "swap-rb: hot R photosite on a wall", wall, wall, 1500);
}

static void test_swap(const unsigned short *d)
{
    int r, g1, g2, b;
    lut3d_job_t j;
    setup_job(&j, d, raw);

    /* a strongly red subject under daylight (camera RGB, mid exposure) */
    fill_colour(BLACK + 1200, BLACK + 300, BLACK + 150);
    lut3d_process(&j);
    read_block(&r, &g1, &g2, &b);
    printf("swap-rb: red in  R=%d G=%d B=%d -> out R=%d G=%d B=%d\n",
           BLACK + 1200, BLACK + 300, BLACK + 150, r, g1, b);
    /* after swapping R/B in sRGB the camera B must rise a lot, R must drop */
    CHECK(b > BLACK + 150 * 3 && r < BLACK + 1200 / 2, "swap-rb did not swap red to blue");
    CHECK(g1 == g2, "G1/G2 got different deltas");

    /* clipped highlights must stay untouched */
    fill_colour(WHITE, WHITE, WHITE);
    lut3d_process(&j);
    read_block(&r, &g1, &g2, &b);
    CHECK(r == WHITE && g1 == WHITE && g2 == WHITE && b == WHITE, "white not preserved: %d %d %d", r, g1, b);

    /* a red highlight with a clipped R channel: the look is faded out */
    fill_colour(WHITE, BLACK + 1500, BLACK + 700);
    lut3d_process(&j);
    read_block(&r, &g1, &g2, &b);
    printf("swap-rb: clipped red highlight -> R=%d G=%d B=%d\n", r, g1, b);
    CHECK(abs(r - WHITE) <= 16 && abs(g1 - (BLACK + 1500)) <= 16 && abs(b - (BLACK + 700)) <= 16,
          "highlight not protected");
}

/* ---- reference: the whole algorithm written plainly (unpacked pixels, one
   block at a time, no packed words, no ring buffer, no fast path), to check
   lut3d_process bit for bit. Shares only the unit-tested helpers: guard,
   block max, shapers, delta from coordinates, add. ---- */
typedef struct { int e[3], m, xr, xg, xb; } ref_block_t;

static void ref_process(const unsigned short *lut, unsigned char *buf, int x1, int x2, int y1, int y2, int pattern)
{
    unsigned char cfa[4];
    int idx[4] = {-1, -1, -1, -1}, k, nb = (x2 - x1) / 2, nr = (y2 - y1) / 2, r, c;
    const unsigned short *thr = lut + LUT3D_RT_CHROMA;
    ref_block_t *bl = malloc(sizeof(ref_block_t) * nb * nr);
    int (*orig)[3] = malloc(sizeof(int[3]) * nb);

    lut3d_cfa_from_pattern(pattern, cfa);
    for (k = 0; k < 4; k++) {
        if (cfa[k] == 0) idx[0] = k;
        else if (cfa[k] == 2) idx[3] = k;
        else if (idx[1] < 0) idx[1] = k;
        else idx[2] = k;
    }
#define RPX(x, y, i) getpx_buf(buf, (x) + ((i) & 1), (y) + ((i) >> 1))
    /* estimates, guard, coordinates */
    for (r = 0; r < nr; r++) {
        int y = y1 + 2 * r;
        for (c = 0; c < nb; c++) {
            int x = x1 + 2 * c;
            orig[c][0] = RPX(x, y, idx[0]);
            orig[c][1] = lut3d_gavg(RPX(x, y, idx[1]), RPX(x, y, idx[2]));
            orig[c][2] = RPX(x, y, idx[3]);
        }
        for (c = 0; c < nb; c++) {
            int x = x1 + 2 * c, l = c > 0 ? c - 1 : (nb > 1 ? 1 : 0), rr = c + 1 < nb ? c + 1 : (nb > 1 ? nb - 2 : 0);
            ref_block_t *b = &bl[r * nb + c];
            int mask;
            b->e[0] = orig[c][0]; b->e[1] = orig[c][1]; b->e[2] = orig[c][2];
            mask = lut3d_robust(lut, orig[l][0], orig[l][1], orig[l][2], &b->e[0], &b->e[1], &b->e[2],
                                orig[rr][0], orig[rr][1], orig[rr][2]);
            b->m = lut3d_block_max(RPX(x, y, idx[0]), RPX(x, y, idx[1]), RPX(x, y, idx[2]), RPX(x, y, idx[3]),
                                   b->e[0], b->e[1], b->e[2], mask);
            b->xr = lut[b->e[0] >> 1] & LUT3D_XMASK;
            b->xg = lut[LUT3D_RT_SHAPER_LEN + (b->e[1] >> 1)] & LUT3D_XMASK;
            b->xb = lut[2 * LUT3D_RT_SHAPER_LEN + (b->e[2] >> 1)] & LUT3D_XMASK;
        }
    }
    /* chroma smoothing and apply */
    for (r = 0; r < nr; r++)
        for (c = 0; c < nb; c++) {
            int rows[3], cols[3], ch, s[2], along_col = 0, along_row = 0, i, jj, dr, dg, db, out[4];
            int d[2][3][3];             /* channel (R, B), row, column */
            ref_block_t *b = &bl[r * nb + c];
            int t[2];
            rows[0] = r > 0 ? r - 1 : (r + 1 < nr ? r + 1 : r);
            rows[1] = r;
            rows[2] = r + 1 < nr ? r + 1 : (r > 0 ? r - 1 : r);
            cols[0] = c > 0 ? c - 1 : (nb > 1 ? 1 : 0);
            cols[1] = c;
            cols[2] = c + 1 < nb ? c + 1 : (nb > 1 ? nb - 2 : 0);
            for (i = 0; i < 3; i++)
                for (jj = 0; jj < 3; jj++) {
                    ref_block_t *n = &bl[rows[i] * nb + cols[jj]];
                    d[0][i][jj] = n->xr - n->xg;
                    d[1][i][jj] = n->xb - n->xg;
                }
            t[0] = thr[b->xg >> 7];
            t[1] = thr[16 + (b->xg >> 7)];
            for (ch = 0; ch < 2; ch++) {
                int (*v)[3] = d[ch];
                int corners = v[0][0] + v[0][2] + v[2][0] + v[2][2];
                int left = v[0][0] + 2 * v[1][0] + v[2][0], right = v[0][2] + 2 * v[1][2] + v[2][2];
                int top = v[0][0] + 2 * v[0][1] + v[0][2], bottom = v[2][0] + 2 * v[2][1] + v[2][2];
                if (abs(right - left) > t[ch] || abs(2 * (v[0][1] + v[2][1]) - corners) > t[ch]) along_col = 1;
                if (abs(bottom - top) > t[ch] || abs(2 * (v[1][0] + v[1][2]) - corners) > t[ch]) along_row = 1;
            }
            /* one direction only: that line must be one colour, the block included */
            if (along_col != along_row)
                for (ch = 0; ch < 2; ch++) {
                    int (*v)[3] = d[ch], t2 = (t[ch] * 181) >> 8;
                    int u = along_row ? 2 * v[1][1] - v[1][0] - v[1][2] : 2 * v[1][1] - v[0][1] - v[2][1];
                    if (abs(u) > t2) along_col = along_row = 1;
                }
            for (ch = 0; ch < 2; ch++) {
                int (*v)[3] = d[ch], sum = 0, x;
                for (i = 0; i < 3; i++)
                    for (jj = 0; jj < 3; jj++) {
                        int w = (i == 1 ? 2 : 1) * (jj == 1 ? 2 : 1);
                        if (along_col && jj != 1) continue;
                        if (along_row && i != 1) continue;
                        if (along_col && !along_row) w = (i == 1 ? 2 : 1) * 4;
                        if (along_row && !along_col) w = (jj == 1 ? 2 : 1) * 4;
                        if (along_col && along_row) w = 16;
                        sum += w * v[i][jj];
                    }
                x = b->xg + ((sum + 8 + 16 * LUT3D_BIAS) >> 4) - LUT3D_BIAS;   /* floor((sum + 8) / 16) */
                s[ch] = x < 0 ? 0 : x > LUT3D_XMASK ? LUT3D_XMASK : x;
            }
            lut3d_delta_xy(lut, s[0], b->xg, s[1], lut3d_fade_level(lut, b->m), &dr, &dg, &db);
            for (i = 0; i < 4; i++) out[i] = RPX(x1 + 2 * c, y1 + 2 * r, i);
            out[idx[0]] = lut3d_add(out[idx[0]], dr);
            out[idx[1]] = lut3d_add(out[idx[1]], dg);
            out[idx[2]] = lut3d_add(out[idx[2]], dg);
            out[idx[3]] = lut3d_add(out[idx[3]], db);
            /* written to the other buffer (raw) so the estimates above stay original */
            for (i = 0; i < 4; i++) {
                int p[4], xx = x1 + 2 * c + (i & 1), yy = y1 + 2 * r + (i >> 1);
                unsigned char *a = raw + yy * ROWLEN + (xx / 4) * 6;
                lut3d_unpack4(a, p);
                p[xx % 4] = out[i];
                lut3d_pack4(a, p);
            }
        }
#undef RPX
    free(bl);
    free(orig);
}

/* noisy scene with flat areas, edges, lines, defects and zeros */
static void fill_scene(unsigned char *buf, unsigned seed, int iso)
{
    static const double cols[6][3] = {{1200, 300, 150}, {600, 900, 520}, {300, 700, 1400},
                                      {150, 450, 120}, {2500, 3000, 2200}, {40, 60, 35}};
    double k = iso / 100.0, rd = 13.5 + 4.85 * (k - 0.75);
    int x, y;
    srand(seed);
    for (y = 0; y < AY1 + 210; y++)                 /* covers the windows of test_reference */
        for (x = 0; x < AX1 + 600; x++) {
            int c = colour_at(x, y), bx = (x - AX1) >> 1, by = (y - AY1) >> 1, reg;
            double v;
            reg = ((bx / 37) + (by / 23)) % 6;                  /* patches with sharp edges */
            if (bx % 61 == 7) reg = (reg + 2) % 6;              /* vertical lines */
            if (by % 43 == 5) reg = (reg + 3) % 6;              /* horizontal lines */
            v = cols[reg][c] + gauss01() * sqrt(rd * rd + 0.78 * k * cols[reg][c]) + BLACK;
            if (rand() % 3000 == 0) v = rand() % 2 ? v + 1500 : BLACK;      /* defects */
            if (rand() % 1500 == 0) v = 0;                                   /* zeroed */
            setpx_buf(buf, x, y, v < 0 ? 0 : v > 4095 ? 4095 : (int)v);
        }
}

/* lut3d_process (fast and generic paths, several windows and Bayer layouts)
   must match the plain reference exactly */
static void test_reference(const unsigned short *d, const char *name)
{
    static const int patterns[4] = {0x02010100, 0x01020001, 0x01000201, 0x00010102};
    static const int win[4][4] = {      /* x1, x2, y1, y2 */
        {AX1, AX1 + 512, AY1, AY1 + 200},
        {AX1 + 8, AX1 + 264, AY1 + 2, AY1 + 4},                 /* one row pair */
        {AX1 + 4, AX1 + 300, AY1, AY1 + 64},                    /* generic path */
        {AX1, AX1 + 8, AY1, AY1 + 40},                          /* 4 blocks wide */
    };
    int p, w, slow, bad = 0;
    lut3d_job_t j;
    for (p = 0; p < 4; p++)
        for (w = 0; w < 4; w++)
            for (slow = 0; slow < 2; slow++) {
                fill_scene(ref, 300 + p, 400);
                memcpy(raw, ref, RAWSIZE);
                ref_process(d, ref, win[w][0], win[w][1], win[w][2], win[w][3], patterns[p]);   /* -> raw */
                memcpy(ref, raw, RAWSIZE);                     /* expected */
                fill_scene(raw, 300 + p, 400);
                setup_job(&j, d, raw);
                lut3d_cfa_from_pattern(patterns[p], j.cfa);
                j.x1 = win[w][0]; j.x2 = win[w][1]; j.y1 = win[w][2]; j.y2 = win[w][3];
                j.force_slow = slow;
                lut3d_process(&j);
                if (memcmp(raw, ref, RAWSIZE) != 0) {
                    if (bad < 4) printf("  %s: pattern %08x window %d %s path differs from the reference\n",
                                        name, patterns[p], w, slow ? "generic" : "fast");
                    bad++;
                }
            }
    printf("%s: lut3d_process vs plain reference, 4 layouts x 4 windows x 2 paths: %d differ\n", name, bad);
    CHECK(bad == 0, "%s: %d runs differ from the reference implementation", name, bad);
}

/* original (guarded) estimate of block bx of the row pair at y in buf, as
   lut3d_process sees it: G B / R G, the guard against the left and right
   blocks (mirrored at the ends of nb blocks), the fade from the block max */
static void own_estimate(const unsigned short *lut, const unsigned char *buf, int bx, int y, int nb, int e[3], int *m)
{
    int n[3][3], k, mask, px[4];
    for (k = 0; k < 3; k++) {
        int c = bx + k - 1, x;
        if (c < 0) c = 1;
        if (c >= nb) c = nb - 2;
        x = AX1 + 2 * c;
        n[k][0] = getpx_buf(buf, x, y + 1);
        n[k][1] = lut3d_gavg(getpx_buf(buf, x, y), getpx_buf(buf, x + 1, y + 1));
        n[k][2] = getpx_buf(buf, x + 1, y);
    }
    for (k = 0; k < 4; k++) px[k] = getpx_buf(buf, AX1 + 2 * bx + (k & 1), y + (k >> 1));    /* G1 B R G2 */
    e[0] = n[1][0]; e[1] = n[1][1]; e[2] = n[1][2];
    mask = lut3d_robust(lut, n[0][0], n[0][1], n[0][2], &e[0], &e[1], &e[2], n[2][0], n[2][1], n[2][2]);
    *m = lut3d_block_max(px[2], px[0], px[3], px[1], e[0], e[1], e[2], mask);
}

/* Chroma smoothing must not mix colours across edges or into thin lines:
   on a noise-free image of patches, 1-block lines and a rectangle, every
   block must get exactly the delta of its own colour. */
static void test_no_bleed(const unsigned short *d, const char *name)
{
    static const int cols[5][3] = {{BLACK + 1200, BLACK + 300, BLACK + 150}, {BLACK + 600, BLACK + 900, BLACK + 520},
                                   {BLACK + 300, BLACK + 700, BLACK + 1400}, {BLACK + 150, BLACK + 450, BLACK + 120},
                                   {BLACK + 900, BLACK + 1000, BLACK + 1100}};
    int x, y, bx, by, bad = 0, nb = 256, nr = 128, k;
    lut3d_job_t j;
    for (y = AY1; y < AY1 + 2 * nr; y++)
        for (x = AX1; x < AX1 + 2 * nb; x++) {
            int reg;
            bx = (x - AX1) >> 1; by = (y - AY1) >> 1;
            reg = bx < 64 ? 0 : bx < 128 ? 1 : bx < 192 ? 2 : 3;             /* vertical edges */
            if (by >= 64) reg = (reg + 1) % 4;                                 /* horizontal edge */
            if (bx == 30 || bx == 100 || by == 20 || by == 100) reg = 4;       /* 1-block lines */
            if (bx >= 150 && bx < 170 && by >= 30 && by < 50) reg = 0;         /* rectangle */
            setpx(x, y, cols[reg][colour_at(x, y)]);
        }
    memcpy(ref, raw, RAWSIZE);
    setup_job(&j, d, raw);
    j.x2 = AX1 + 2 * nb; j.y2 = AY1 + 2 * nr;
    lut3d_process(&j);
    for (by = 0; by < nr; by++)
        for (bx = 0; bx < nb; bx++) {
            int x0 = AX1 + 2 * bx, y0 = AY1 + 2 * by, in[4], e[3], m, dr, dg, db;
            for (k = 0; k < 4; k++) in[k] = getpx_buf(ref, x0 + (k & 1), y0 + (k >> 1));   /* G1 B R G2 */
            own_estimate(d, ref, bx, y0, nb, e, &m);
            lut3d_delta(d, e[0], e[1], e[2], m, &dr, &dg, &db);
            if (getpx(x0, y0) != lut3d_add(in[0], dg) || getpx(x0 + 1, y0) != lut3d_add(in[1], db) ||
                getpx(x0, y0 + 1) != lut3d_add(in[2], dr) || getpx(x0 + 1, y0 + 1) != lut3d_add(in[3], dg)) {
                if (bad < 4) printf("  %s: block (%d,%d) did not get its own colour's delta\n", name, bx, by);
                bad++;
            }
        }
    printf("%s: edges, lines, rectangle: %d of %d blocks mixed with a neighbour colour\n", name, bad, nb * nr);
    CHECK(bad == 0, "%s: colours bleed across edges or into lines (%d blocks)", name, bad);
}

/* The point of the chroma smoothing: with MONO, colour noise must not turn
   into brightness noise (that made dark dots). Flat noisy grey at ISO 400:
   brightness noise of the 2x2 blocks after the LUT vs before. */
static void test_mono_noise(const unsigned short *d)
{
    static const double level[3] = {420, 620, 355};            /* camera-neutral grey: R 1.483, B 1.745 */
    double k = 4.0, rd = 13.5 + 4.85 * (k - 0.75), si = 0, si2 = 0, so = 0, so2 = 0, ri, ro;
    int x, y, n = 0, x2 = AX1 + 1024, y2 = AY1 + 512;
    lut3d_job_t j;
    unsigned short *rt = malloc(LUT3D_RT_SIZE);
    memcpy(rt, d, LUT3D_RT_SIZE);
    lut3d_set_noise(rt, 400, BLACK);
    srand(4242);
    for (y = AY1; y < y2; y++)
        for (x = AX1; x < x2; x++) {
            int c = colour_at(x, y);
            double v = level[c] + gauss01() * sqrt(rd * rd + 0.78 * k * level[c]) + BLACK;
            setpx(x, y, (int)v);
        }
    memcpy(ref, raw, RAWSIZE);
    setup_job(&j, rt, raw);
    j.x2 = x2; j.y2 = y2;
    lut3d_process(&j);
    for (y = AY1; y < y2; y += 2)
        for (x = AX1; x < x2; x += 2) {
            double yi = (1.483 * (getpx_buf(ref, x, y + 1) - BLACK) + getpx_buf(ref, x, y) + getpx_buf(ref, x + 1, y + 1)
                         - 2 * BLACK + 1.745 * (getpx_buf(ref, x + 1, y) - BLACK)) / 4;
            double yo = (1.483 * (getpx(x, y + 1) - BLACK) + getpx(x, y) + getpx(x + 1, y + 1)
                         - 2 * BLACK + 1.745 * (getpx(x + 1, y) - BLACK)) / 4;
            si += yi; si2 += yi * yi; so += yo; so2 += yo * yo; n++;
        }
    ri = sqrt(si2 / n - (si / n) * (si / n));
    ro = sqrt(so2 / n - (so / n) * (so / n));
    printf("MONO on flat grey, ISO 400: brightness noise of 2x2 blocks %.1f -> %.1f DN (x%.2f; without chroma smoothing x2)\n",
           ri, ro, ro / ri);
    CHECK(ro < ri * 1.15, "MONO turns colour noise into brightness noise: x%.2f", ro / ri);
    free(rt);
}

/* LUT accuracy, see gen_vectors.py:
   - against float interpolation of the same grid at the same shaper
     coordinates: checks the fixed point code (tetrahedron choice, strides,
     delta storage and rounding) -> must be within 1 DN
   - against the full colour model: grid resolution and shaper buckets,
     reported with a loose bound on the mean to catch gross regressions */
static void test_accuracy(const unsigned short *d, const char *name, double model_mean_max)
{
    char fn[512];
    FILE *f;
    int r, g, b, n = 0, bad = 0;
    double ie[3], me[3], imax = 0, mmax = 0, isum = 0, msum = 0;

    snprintf(fn, sizeof(fn), "%s/%s", dir, name);
    f = fopen(fn, "r");
    if (!f) { perror(fn); exit(2); }
    while (fscanf(f, "%d %d %d %lf %lf %lf %lf %lf %lf", &r, &g, &b,
                  &ie[0], &ie[1], &ie[2], &me[0], &me[1], &me[2]) == 9) {
        int dd[3], c;
        lut3d_delta(d, r + BLACK, g + BLACK, b + BLACK, MAX3(r, g, b) + BLACK, &dd[0], &dd[1], &dd[2]);
        for (c = 0; c < 3; c++) {
            double ei = fabs(dd[c] - ie[c]), em = fabs(dd[c] - me[c]);
            if (ei > 1.0) {
                if (bad < 5) printf("  %s: rgb %d %d %d ch %d: got %d, interp %.2f\n", name, r, g, b, c, dd[c], ie[c]);
                bad++;
            }
            if (ei > imax) imax = ei;
            if (em > mmax) mmax = em;
            isum += ei;
            msum += em;
        }
        n++;
    }
    fclose(f);
    CHECK(n > 0, "%s: no vectors", name);
    if (!n) return;
    printf("%s: %d samples | vs float interpolation: mean %.2f max %.2f DN | vs colour model: mean %.2f max %.1f DN\n",
           name, n, isum / (3 * n), imax, msum / (3 * n), mmax);
    CHECK(bad == 0, "%s: %d values differ from float interpolation by > 1 DN", name, bad);
    CHECK(msum / (3 * n) <= model_mean_max, "%s: mean error vs colour model %.2f > %.1f DN",
          name, msum / (3 * n), model_mean_max);
}

int main(int argc, char **argv)
{
    unsigned short *id, *swap, *mono;
    if (argc < 2) {
        printf("usage: %s DIR  (with IDENTITY.L3D SWAPRB.L3D MONO.L3D MONOWB.L3D SWAPRB.TXT MONO.TXT MONOWB.TXT)\n", argv[0]);
        return 2;
    }
    dir = argv[1];
    raw = malloc(RAWSIZE);
    ref = malloc(RAWSIZE);
    {
        lut3d_job_t j;
        memset(&j, 0, sizeof(j));
        j.x1 = 0; j.x2 = W; j.y1 = 0; j.y2 = H;
        work = malloc(lut3d_work_size(&j));
        printf("work buffer for the IXUS 105 active area: %d bytes\n",
               (j.x1 = AX1, j.x2 = AX2, lut3d_work_size(&j)));
    }
    id = load_l3d("IDENTITY.L3D");
    swap = load_l3d("SWAPRB.L3D");
    mono = load_l3d("MONO.L3D");

    test_pack();
    test_runtime();
    test_no_fade();
    test_checks();
    test_tables();
    test_light();
    test_identity_any_wb();
    test_wb_adapt("MONOWB.L3D", "MONOWB.TXT", 1600, 1760, 1.25, 1.25);  /* near the reference */
    /* tungsten, scale 0.60/1.75: mid tones as good, highlights coarser (the grid
       above 100% has 2 cells); for such light a LUT made with --wb tungsten is better */
    test_wb_adapt("MONOT.L3D", "MONOT.TXT", 895, 3049, 1.25, 3.0);
    check_identity(id, 0);
    check_identity(id, 1);
    test_fast_equals_slow(swap);
    test_reference(swap, "SWAPRB");
    test_reference(mono, "MONO");
    test_no_bleed(swap, "SWAPRB");
    test_no_bleed(mono, "MONO");
    test_mono_noise(mono);
    test_swap(swap);
    test_features(swap, mono);
    test_defects(mono, "MONO");
    test_zeroed(mono, "MONO");
    test_zeroed(swap, "SWAPRB");
    test_defects(swap, "SWAPRB");
    test_accuracy(swap, "SWAPRB.TXT", 8.0);
    test_accuracy(mono, "MONO.TXT", 12.0);

    printf(failures ? "%d FAILED\n" : "all tests passed\n", failures);
    return failures ? 1 : 0;
}
