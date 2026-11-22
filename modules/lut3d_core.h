/*
 * lut3d_core.h - 3D LUT for 12-bit packed CHDK RAW buffers.
 *
 * No CHDK dependencies: built into lut3d.flt and tested on a PC
 * (tools/lut3d/test_core.c). All colour work (Canon model, the look, white
 * balance reference) is done by tools/lut3d/cube2l3d.py; the camera only
 * does integer lookups.
 *
 * Per 2x2 Bayer block (one R, two G, one B):
 *   block colour (R, mean G, B), hot/dead pixel guard
 *   -> runtime shapers (indexed by raw >> 1; black level, WB scale and, in
 *      the G shaper, a highlight fade level) -> grid coordinates
 *   -> chroma smoothing over 3x3 blocks
 *   -> tetrahedral interpolation in a 17^3 grid of RAW deltas
 *   -> the delta is added to every photosite of the block.
 * Deltas instead of outputs: an identity file is all zeros, G1/G2 detail and
 * noise are kept, and no inverse shaper is needed.
 *
 * White balance: a file is built for reference multipliers (header). Per
 * shot the runtime shapers see (raw - black) * s + file black, s = camera WB /
 * reference, and the R and B deltas are scaled by 1/s. The grid covers twice
 * the RAW range (nodes 0..14: 0..100% with gamma 2.2, nodes 15, 16: 140%,
 * 200%); scaled values beyond it stop at the top.
 *
 * Highlights: files without LUT3D_FLAG_NO_FADE fade the delta out from
 * LUT3D_KNEE_256/256 of the range to white, by the block's highest photosite
 * (fade level 0..31 in the G shaper). With the flag (cube2l3d --render canon)
 * the file maps clipped colours itself and there is no fade.
 *
 * Hot/dead pixel guard: a defective photosite makes its block look strongly
 * coloured and the look would then move the healthy photosites. A channel
 * that sticks out above or below both horizontal neighbour blocks by more
 * than max(LUT3D_OUTLIER_T0 + value/4, 6 noise sigma for the ISO) takes the
 * nearer neighbour's value, but only if it is the only such channel: a real
 * 1-block feature (wire, glint, text) moves all channels. Row ends mirror the
 * missing neighbour. The highlight fade ignores a photosite found defective.
 *
 * Zeroed photosites: the firmware writes 0 into its factory defect map
 * (~12700 on the IXUS 105) and fills them in when it makes the JPEG. A zero
 * G is left out of the G mean, a zero channel takes the neighbours' value,
 * and a zero photosite is never changed (lut3d_add).
 *
 * Chroma smoothing: one R and one B per block make the block colour noisy,
 * and a colour-dependent look turns that into brightness noise (dark dots
 * with MONO). The colour, i.e. the coordinate differences xR - xG and
 * xB - xG, is averaged over 3x3 blocks ([1 2 1] x [1 2 1]); xG stays the
 * block's own. Tests on the neighbours keep edges and lines apart:
 *   left vs right column, or a vertical line: average along the column only
 *   top vs bottom row, or a horizontal line: along the row only
 *   both: no averaging
 * and averaging along a line needs that line to be one colour. Thresholds:
 * LUT3D_CHROMA_K10 / 10 noise sigmas for the ISO and level (lut3d_set_noise).
 *
 * Passes per block row: 1 gather the colours of the next row pair, guard,
 * coordinates (RAW only read); 2 smoothing and delta of this row, then add
 * the deltas. Work buffer: lut3d_work_size.
 *
 * Speed (ARM946E-S, CHDK builds with -fno-inline): always_inline helpers,
 * RAW read and written as 32-bit words (8 pixels), one loop per Bayer order,
 * no divisions, runtime tables contiguous (3 shapers x 4 KB + 39 KB cube).
 * The camera build uses ARM assembly for the hot loops (lut3d_ge_gbrg_arm,
 * lut3d_chroma_row_arm, lut3d_apply_gbrg_arm). They must stay bit-exact
 * with the C code: run tools/lut3d/armcheck after a change.
 *
 * .L3D file, version 2 (little endian)
 *   off  field
 *     0  "L3D2"
 *     4  u16 N            grid points per axis, LUT3D_N (17)
 *     6  u16 flags        bit 0: LUT3D_FLAG_NO_FADE
 *     8  u16 shaper_len   LUT3D_SHAPER_LEN (4096)
 *    10  u16 delta_shift  LUT3D_DELTA_SHIFT (2)
 *    12  u16 range        white - black the file was built for (info)
 *    14  u16 black        black level of the shaper
 *    16  u16 wb_r         reference WB R/G * 1000
 *    18  u16 wb_b         reference WB B/G * 1000
 *    20  u32 reserved, 0
 *    24  u16 shaper[4096]   index raw >> 1 (black included, up to 2x the
 *                           range), value (cell << 8) | 8-bit fraction
 *        s16 cube[17^3][3]  R, G, B delta, R index fastest, DN * 4 + 2
 *                           (the +2 makes the final shift round)
 *
 * .L3D file, version 3: one cube per scene light and WB setting
 * ("anchor"), for looks on a base profile that follows the light: each WB
 * setting renders at its own colour temperature, Auto per scene light.
 * Same header with "L3D3" and
 *    20  u16 tables       K, 2..LUT3D_MAX_TABLES
 *    22  u16 default      cube (within its set) when the light is unknown
 *    24  anchor[K]        u16 set (the camera's WB setting, LUT3D_SET_*),
 *                         u16 R/G, u16 B/G * 1000 of the scene light, u16 0;
 *                         sets rising, B/R rising within a set
 *        u16 shaper[4096]   as version 2
 *        s16 cube[K][17^3][3]
 * Each cube is like a version 2 cube (white-balanced grid, the shot's own
 * WB). The module estimates the scene light from the RAW (lut3d_light_wb),
 * blends the two cubes of the shot's set around it (lut3d_blend_pos,
 * lut3d_blend_cube) and uses the result like a version 2 cube.
 */
#ifndef LUT3D_CORE_H
#define LUT3D_CORE_H

#define LUT3D_INLINE        static inline __attribute__((always_inline))

/* ARM state builds (the camera) use the assembly loops */
#if defined(__arm__) && !defined(__thumb__) && !defined(LUT3D_NO_ASM)
#define LUT3D_ASM 1
#endif

#define LUT3D_HEADER_SIZE   24
#define LUT3D_N             17
#define LUT3D_SHAPER_LEN    4096    /* file shaper entries */
#define LUT3D_RT_SHAPER_LEN 2048    /* runtime shaper entries (raw 0..4095) */
#define LUT3D_DELTA_SHIFT   2
#define LUT3D_FRAC_BITS     7       /* runtime: bits 0-6 fraction, 7-10 cell, 11-15 fade (G only) */
#define LUT3D_CUBE_LEN      (3 * LUT3D_N * LUT3D_N * LUT3D_N)                  /* file cube */
#define LUT3D_DATA_SIZE     ((LUT3D_SHAPER_LEN + LUT3D_CUBE_LEN) * 2)           /* file payload */
/* runtime cube: R, G, B, 0 per node (two words, see lut3d_chroma_row_arm) */
#define LUT3D_SR            4                                                   /* stride: r */
#define LUT3D_SG            (LUT3D_SR * LUT3D_N)                                /* g */
#define LUT3D_SB            (LUT3D_SR * LUT3D_N * LUT3D_N)                      /* b */
#define LUT3D_RT_CUBE_LEN   (LUT3D_SR * LUT3D_N * LUT3D_N * LUT3D_N)
#define LUT3D_RT_NOISE      (3 * LUT3D_RT_SHAPER_LEN + LUT3D_RT_CUBE_LEN)       /* 16 guard thresholds */
#define LUT3D_RT_CHROMA     (LUT3D_RT_NOISE + 16)                               /* 2 x 16 edge thresholds */
#define LUT3D_RT_SIZE       ((LUT3D_RT_CHROMA + 32) * 2)                        /* runtime tables */
#define LUT3D_XMASK         0x7FF   /* runtime shaper: grid coordinate (cell << 7 | frac) */
#define LUT3D_BIAS          2048    /* runtime R and B shaper entries: coordinate + BIAS */
#define LUT3D_TMAX          16000   /* chroma smoothing: largest test threshold (see LUT3D_B15) */
#define LUT3D_ONE           4096    /* 1.0 in the Q12 WB scale factors */
#define LUT3D_KNEE_256      243     /* highlight fade starts at 243/256 (95%) of the range */
#ifndef LUT3D_OUTLIER_T0
#define LUT3D_OUTLIER_T0    24      /* hot/dead pixel guard threshold, DN ... */
#endif
#ifndef LUT3D_OUTLIER_SHIFT
#define LUT3D_OUTLIER_SHIFT 2       /* ... plus value >> this */
#endif
#ifndef LUT3D_CHROMA_K10
#define LUT3D_CHROMA_K10    40      /* chroma smoothing: edge/line threshold, tenths of a sigma */
#endif

#ifdef LUT3D_COUNT_REPLACED
static long lut3d_replaced;  /* tests: guard replacements */
#endif

/* LUT3D_PROFILE: time per pass (gather, guard + coordinates, smoothing +
   delta, adding) in lut3d_prof[], clock from the module (lut3d_prof_clock);
   the ARM loop lut3d_ge_gbrg_arm counts as gather */
#ifdef LUT3D_PROFILE
extern int lut3d_prof_clock(void);
static int lut3d_prof[4];
#define LUT3D_PT(k, stmt) do { int t0_ = lut3d_prof_clock(); stmt; lut3d_prof[k] += lut3d_prof_clock() - t0_; } while (0)
#else
#define LUT3D_PT(k, stmt) do { stmt; } while (0)
#endif

/* delta scale (Q8) for fade level 0..31 */
static const unsigned short lut3d_fade_tab[32] = {
    256, 248, 239, 231, 223, 215, 206, 198, 190, 182, 173, 165, 157, 149, 140, 132,
    124, 116, 107,  99,  91,  83,  74,  66,  58,  50,  41,  33,  25,  17,   8,   0
};

typedef struct {
    /* runtime tables from lut3d_build_runtime */
    const unsigned short *lut;

    /* RAW buffer description */
    unsigned char *raw;
    int rowlen;             /* bytes per row */
    int x1, y1, x2, y2;     /* area to process (x2/y2 exclusive); y1 even */
    /* Colour (0=R,1=G,2=B) of the 2x2 block photosites, in the order
       (x,y) (x+1,y) (x,y+1) (x+1,y+1) for even x,y. */
    unsigned char cfa[4];
    int force_slow;         /* tests only: use the byte-wise generic path */
    unsigned *work;         /* work buffer of lut3d_work_size(job) bytes */
} lut3d_job_t;

static inline unsigned lut3d_rd16(const unsigned char *p)
{
    return p[0] | (p[1] << 8);
}

#define LUT3D_MAX_TABLES    8
#define LUT3D_CUBE_BYTES    (LUT3D_CUBE_LEN * 2)

/* Validate a header. Returns 1 if usable, -1 for an old "L3D1" file, else 0. */
static inline int lut3d_parse_header(const unsigned char *h)
{
    if (!(h[0] == 'L' && h[1] == '3' && h[2] == 'D')) return 0;
    if (h[3] == '1') return -1;
    if (h[3] == '3') {
        int k = lut3d_rd16(h + 20);
        if (k < 2 || k > LUT3D_MAX_TABLES || (int)lut3d_rd16(h + 22) >= k) return 0;
    } else if (h[3] != '2') {
        return 0;
    }
    if (lut3d_rd16(h + 4) != LUT3D_N) return 0;
    if (lut3d_rd16(h + 8) != LUT3D_SHAPER_LEN) return 0;
    if (lut3d_rd16(h + 10) != LUT3D_DELTA_SHIFT) return 0;
    if (lut3d_rd16(h + 16) == 0 || lut3d_rd16(h + 18) == 0) return 0;
    return 1;
}

/* Payload check: shaper entries inside the grid and never decreasing.
   A corrupt or foreign file would otherwise break the coordinate fields. */
static inline int lut3d_payload_ok(const unsigned short *payload)
{
    int i;
    for (i = 0; i < LUT3D_SHAPER_LEN; i++)
        if (payload[i] > ((LUT3D_N - 1) << 8) - 1 || (i && payload[i] < payload[i - 1]))
            return 0;
    return 1;
}

/* Black level the file's shaper was built for */
static inline int lut3d_header_black(const unsigned char *h)
{
    return lut3d_rd16(h + 14);
}

/* Reference WB multipliers (R/G, B/G) * 1000 the file was built for */
static inline int lut3d_header_wb_r(const unsigned char *h) { return lut3d_rd16(h + 16); }
static inline int lut3d_header_wb_b(const unsigned char *h) { return lut3d_rd16(h + 18); }

/* Flags (offset 6, 0 in older files, which older modules ignore) */
#define LUT3D_FLAG_NO_FADE  1   /* the file maps clipped highlights itself: no highlight fade */
static inline int lut3d_header_flags(const unsigned char *h) { return lut3d_rd16(h + 6); }

/* Version 3: number of cubes (1 for version 2), default cube, file offsets */
#define LUT3D_ANCHOR_BYTES  8
static inline int lut3d_header_tables(const unsigned char *h) { return h[3] == '3' ? (int)lut3d_rd16(h + 20) : 1; }
static inline int lut3d_header_default(const unsigned char *h) { return h[3] == '3' ? (int)lut3d_rd16(h + 22) : 0; }
static inline long lut3d_shaper_offset(int tables)
{
    return LUT3D_HEADER_SIZE + (tables > 1 ? (long)LUT3D_ANCHOR_BYTES * tables : 0);
}
static inline long lut3d_cube_offset(int tables, int i)
{
    return lut3d_shaper_offset(tables) + 2L * LUT3D_SHAPER_LEN + (long)i * LUT3D_CUBE_BYTES;
}

/* B/R of a WB (R/G, B/G * 1000) in Q12, limited to 0..65535 (B/R 16):
   the axis along which light sources lie, from candle light to shade */
static inline int lut3d_wb_q(int r_x1000, int b_x1000)
{
    long q;
    if (r_x1000 <= 0 || b_x1000 <= 0) return -1;
    q = ((long)b_x1000 * 4096 + r_x1000 / 2) / r_x1000;
    return q > 65535 ? 65535 : (int)q;
}

/* Anchor i of a version 3 file: set (the camera's WB setting), and the scene
   light it is for, as the WB that makes that light grey (lut3d_light_wb).
   A setting the file has no set for uses LUT3D_SET_DAYLIGHT. */
#define LUT3D_SET_DAYLIGHT  0   /* also settings without their own set (Fluorescent H, Custom, ...) */
#define LUT3D_SET_AUTO      1
#define LUT3D_SET_CLOUDY    2
#define LUT3D_SET_TUNGSTEN  3
#define LUT3D_SET_FLUOR     4
#define LUT3D_SET_MAX       7
static inline int lut3d_anchor_set(const unsigned char *a, int i) { return lut3d_rd16(a + LUT3D_ANCHOR_BYTES * i); }
static inline int lut3d_anchor_q(const unsigned char *a, int i)
{
    return lut3d_wb_q(lut3d_rd16(a + LUT3D_ANCHOR_BYTES * i + 2), lut3d_rd16(a + LUT3D_ANCHOR_BYTES * i + 4));
}

/* Anchor table check: sets rising from LUT3D_SET_DAYLIGHT (always present),
   every light valid, B/R strictly rising within a set. */
static inline int lut3d_anchors_ok(const unsigned char *a, int k)
{
    int i, q, set, prev_set = 0, prev = -1;
    for (i = 0; i < k; i++) {
        int r = lut3d_rd16(a + LUT3D_ANCHOR_BYTES * i + 2), b = lut3d_rd16(a + LUT3D_ANCHOR_BYTES * i + 4);
        set = lut3d_anchor_set(a, i);
        if (set < prev_set || set > LUT3D_SET_MAX || (i == 0 && set != LUT3D_SET_DAYLIGHT)) return 0;
        if (r <= 0 || b <= 0 || r > 20000 || b > 20000) return 0;
        if (set != prev_set) prev = -1;
        q = lut3d_wb_q(r, b);
        if (q <= prev) return 0;
        prev = q;
        prev_set = set;
    }
    return 1;
}

/* Cube to use: the anchors of [set] (the shot's WB setting; LUT3D_SET_DAYLIGHT
   if the file has none for it), along B/R of the scene light (lut3d_light_wb;
   0 = unknown). Returns the cube index i, and *t (Q12, steps of 1/64 so small
   changes between shots reuse the cube) of cube i + 1 to blend in. Linear
   between the anchors, the end cubes beyond them, cube `def` of the set
   (clamped) if the light is unknown. */
static inline int lut3d_blend_pos(const unsigned char *a, int k, int set, int def, int light_r, int light_b, int *t)
{
    int i, s0 = 0, n = 0, q, q0, q1;
    *t = 0;
    for (i = 0; i < k; i++)
        if (lut3d_anchor_set(a, i) == set) { if (!n) s0 = i; n++; }
    if (!n) {                                   /* no cubes for this setting */
        s0 = 0;
        for (n = 0; n < k && lut3d_anchor_set(a, n) == LUT3D_SET_DAYLIGHT; n++) ;
    }
    if (light_r <= 0 || light_b <= 0 || light_r > 20000 || light_b > 20000)
        return s0 + (def < n ? def : n - 1);
    q = lut3d_wb_q(light_r, light_b);
    if (q <= lut3d_anchor_q(a, s0))
        return s0;
    for (i = s0; i < s0 + n - 1; i++) {
        q0 = lut3d_anchor_q(a, i);
        q1 = lut3d_anchor_q(a, i + 1);
        if (q < q1) {
            int f = (int)((((long)(q - q0) << 12) + (q1 - q0) / 2) / (q1 - q0));
            f = ((f + 32) >> 6) << 6;
            if (f >= LUT3D_ONE) return i + 1;
            *t = f;
            return i;
        }
    }
    return s0 + n - 1;
}

/* dst += (src - dst) * t / 4096 for n file cube values (blend of two cubes) */
static void lut3d_blend_cube(short *dst, const short *src, int n, int t)
{
    int i;
    for (i = 0; i < n; i++)
        dst[i] = (short)(dst[i] + ((((int)src[i] - dst[i]) * t + 2048) >> 12));
}

/* Q12 WB scale factor for one channel: camera multiplier (cam_x1000 =
   R/G or B/G * 1000) times an optional camera calibration (Q12) divided by
   the file's reference. Clamped to 1/4..4: the grid covers up to 2x the
   range, scaled values beyond that end at the top of the shaper (one value
   at a time; a white-balanced file, reference 1/1, has scale = camera WB,
   up to B/G 3 under tungsten light). Returns LUT3D_ONE if an input is invalid. */
#define LUT3D_WB_MIN (LUT3D_ONE / 4)
#define LUT3D_WB_MAX (LUT3D_ONE * 4)
static inline int lut3d_wb_scale(int cam_x1000, int calib_q12, int ref_x1000)
{
    int m;
    if (cam_x1000 <= 0 || cam_x1000 > 20000 || ref_x1000 <= 0 || calib_q12 <= 0 || calib_q12 > 4 * LUT3D_ONE)
        return LUT3D_ONE;
    m = (cam_x1000 * calib_q12 + 2048) >> 12;          /* calibrated, * 1000 */
    m = (m * LUT3D_ONE + ref_x1000 / 2) / ref_x1000;   /* / reference, Q12 */
    if (m < LUT3D_WB_MIN) m = LUT3D_WB_MIN;
    if (m > LUT3D_WB_MAX) m = LUT3D_WB_MAX;
    return m;
}

static unsigned lut3d_isqrt(unsigned v)
{
    unsigned r = 0, bit = 1u << 30;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

/* first raw value (even) whose grid coordinate in shaper sh reaches x
   (the coordinate never decreases with the raw value) */
static int lut3d_raw_at(const unsigned short *sh, int x)
{
    int lo = 0, hi = LUT3D_RT_SHAPER_LEN - 1;
    if ((sh[hi] & LUT3D_XMASK) < x)
        return 2 * hi;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if ((sh[mid] & LUT3D_XMASK) >= x) hi = mid;
        else lo = mid + 1;
    }
    return 2 * lo;
}

static int lut3d_coord_at(const unsigned short *sh, int v)
{
    if (v < 0) v = 0;
    if (v > 2 * LUT3D_RT_SHAPER_LEN - 1) v = 2 * LUT3D_RT_SHAPER_LEN - 1;
    return sh[v >> 1] & LUT3D_XMASK;
}

/* Noise thresholds for the ISO of this shot. Noise model fitted on IXUS 105
   DNGs (ISO 75 and 654): sigma^2 = (13.5 + 4.85 (k - 0.75))^2 +
   0.78 k (raw - black), k = ISO / 100, one photosite (G estimate: / sqrt 2).
   - rt[LUT3D_RT_NOISE + i], hot pixel guard: 6 sigma at raw values
     i * 256 + 128
   - rt[LUT3D_RT_CHROMA + i] (R) and [+ 16 + i] (B), chroma smoothing: for
     blocks whose xG is in grid cell i, LUT3D_CHROMA_K10 / 10 sigma of the
     edge and line tests of lut3d_chroma_row. Those are combinations of
     coordinate differences with sigma = sqrt(12) sigma_d (the one-line
     test of lut3d_chroma_edge: sqrt(6), it uses t * 181 / 256),
     sigma_d^2 = sigma_xC^2 + sigma_xG^2, the noise of xC and xG in grid
     coordinates, from the runtime shapers (so WB and gamma are included).
   Needs the runtime shapers (lut3d_build_runtime). */
static void lut3d_set_noise(unsigned short *rt, int iso, int black)
{
    int i, c, read_x10, var_x100, gain_x100;
    if (iso < 50) iso = 50;
    if (iso > 3200) iso = 3200;
    read_x10 = 135 + (485 * (iso - 75)) / 1000;
    gain_x100 = 78 * iso / 100;
    for (i = 0; i < 16; i++) {
        c = i * 256 + 128 - black;
        if (c < 0) c = 0;
        var_x100 = read_x10 * read_x10 + gain_x100 * c;
        rt[LUT3D_RT_NOISE + i] = (unsigned short)(lut3d_isqrt(var_x100) * 6 / 10);
    }
    for (i = 0; i < 16; i++) {
        int sx[3], t;
        for (c = 0; c < 3; c++) {
            const unsigned short *sh = rt + c * LUT3D_RT_SHAPER_LEN;
            int v = lut3d_raw_at(sh, i * 128 + 64), s10, s;
            int above = v - black < 0 ? 0 : v - black;
            s10 = lut3d_isqrt(read_x10 * read_x10 + gain_x100 * above);   /* sigma * 10 */
            if (c == 1) s10 = (s10 * 181) >> 8;
            s = (s10 + 5) / 10;
            if (s < 1) s = 1;
            sx[c] = lut3d_coord_at(sh, v + s) - lut3d_coord_at(sh, v - s);  /* 2 sigma_x */
        }
        for (c = 0; c < 2; c++) {
            int x = sx[c ? 2 : 0];
            /* k * sqrt(12) * sigma_d, sigma_d = sqrt(sx^2 + sxG^2) / 2 */
            t = (LUT3D_CHROMA_K10 * 1732 * (int)lut3d_isqrt(x * x + sx[1] * sx[1]) + 5000) / 10000;
            rt[LUT3D_RT_CHROMA + 16 * c + i] = (unsigned short)(t > LUT3D_TMAX ? LUT3D_TMAX : t);
        }
    }
}

/* Build the runtime tables rt[LUT3D_RT_SIZE / 2] from a file payload:
     rt = [shaper R][shaper G][shaper B][cube][guard thresholds][chroma thresholds],
     shapers indexed by raw >> 1. The thresholds are set for ISO 100;
     call lut3d_set_noise() for the shot's ISO.
   cam_black / white: black and white level of this shot; s_r, s_b: Q12 WB
   scale factors (lut3d_wb_scale). Each shaper entry holds the grid
   coordinate of (raw - black) * s + file black, the G shaper also the fade
   level of raw; the R and B deltas of the cube are scaled by 1/s. */
static void lut3d_build_runtime(unsigned short *rt, const unsigned short *payload,
                                int file_black, int cam_black, int white, int s_r, int s_b)
{
    const short *fcube = (const short *)(payload + LUT3D_SHAPER_LEN);
    short *cube = (short *)(rt + 3 * LUT3D_RT_SHAPER_LEN);
    int s[3], inv[3], c, i, k, v, f, bias = 1 << (LUT3D_DELTA_SHIFT - 1);
    int knee = cam_black + (((white - cam_black) * LUT3D_KNEE_256) >> 8);
    int span = white - knee;
    unsigned coord;

    if (span < 1) span = 1;
    s[0] = s_r; s[1] = LUT3D_ONE; s[2] = s_b;
    for (c = 0; c < 3; c++) {
        inv[c] = (LUT3D_ONE * LUT3D_ONE + s[c] / 2) / s[c];   /* Q12 1/s */
        for (i = 0; i < LUT3D_RT_SHAPER_LEN; i++) {
            v = 2 * i - cam_black;                  /* bucket start, black subtracted */
            if (v < 0) v = 0;
            k = (((v * s[c] + LUT3D_ONE / 2) >> 12) + file_black) >> 1;
            if (k > LUT3D_SHAPER_LEN - 1) k = LUT3D_SHAPER_LEN - 1;
            coord = payload[k];                     /* (cell << 8) | 8-bit fraction */
            f = 2 * i + 1 - knee;                   /* fade from the actual raw value */
            f = f <= 0 ? 0 : (f * 31 + span / 2) / span;
            if (f > 31) f = 31;
            if (c != 1) f = LUT3D_BIAS >> 11;       /* fade read from the G shaper only */
            rt[c * LUT3D_RT_SHAPER_LEN + i] = (unsigned short)((f << 11) | ((coord >> 8) << 7) | ((coord & 255) >> 1));
        }
    }
    for (k = 0; k < LUT3D_CUBE_LEN; k += 3, cube += LUT3D_SR) {
        for (c = 0; c < 3; c++) {
            if (c == 1) {
                cube[c] = fcube[k + c];
            } else {
                v = (((fcube[k + c] - bias) * inv[c] + LUT3D_ONE / 2) >> 12) + bias;
                cube[c] = v < -32768 ? -32768 : v > 32767 ? 32767 : v;
            }
        }
        cube[3] = 0;
    }
    lut3d_set_noise(rt, 100, cam_black);
}

/* For files with LUT3D_FLAG_NO_FADE: clear the fade levels of the runtime G
   shaper (after lut3d_build_runtime), so the look applies up to the white level */
static void lut3d_no_fade(unsigned short *rt)
{
    int i;
    for (i = 0; i < LUT3D_RT_SHAPER_LEN; i++)
        rt[LUT3D_RT_SHAPER_LEN + i] &= LUT3D_XMASK;
}
/* Convert a CHDK/DNG cfa_pattern word into lut3d_job_t.cfa.
   Returns 1 if it is a usable pattern (one R, two G, one B). */
static inline int lut3d_cfa_from_pattern(int pattern, unsigned char cfa[4])
{
    int i, r = 0, g = 0, b = 0;
    for (i = 0; i < 4; i++) {
        cfa[i] = (pattern >> (8 * i)) & 0xFF;
        if (cfa[i] == 0) r++;
        else if (cfa[i] == 1) g++;
        else if (cfa[i] == 2) b++;
    }
    return r == 1 && g == 2 && b == 1;
}

/* fade scaling with symmetric rounding (a plain >> would bias negative deltas) */
LUT3D_INLINE int lut3d_fscale(int d, int sc)
{
    return d >= 0 ? (d * sc + 128) >> 8 : -((-d * sc + 128) >> 8);
}

/* cube offsets of the cells 0..15 of each axis (a table is cheaper than
   the multiplications on the ARM946) */
#define LUT3D_CELLS(S) 0, S, 2 * S, 3 * S, 4 * S, 5 * S, 6 * S, 7 * S, 8 * S, 9 * S, 10 * S, \
                       11 * S, 12 * S, 13 * S, 14 * S, 15 * S
static const int lut3d_cell_r[16] = { LUT3D_CELLS(LUT3D_SR) };
static const int lut3d_cell_g[16] = { LUT3D_CELLS(LUT3D_SG) };
static const int lut3d_cell_b[16] = { LUT3D_CELLS(LUT3D_SB) };

/* LUT delta for one sample given as grid coordinates cr, cg, cb (0..2047,
   cell << 7 | 7-bit fraction, as in the runtime shapers, no fade bits);
   f: the highlight fade level 0..31 of the block (lut3d_fade_level).
   Outputs: delta in DN, to be added to the photosites. */
LUT3D_INLINE void lut3d_delta_xy(const unsigned short *lut, unsigned cr, unsigned cg, unsigned cb, unsigned f,
                                 int *dr, int *dg, int *db)
{
    const short *cube = (const short *)(lut + 3 * LUT3D_RT_SHAPER_LEN);
    int fr = cr & 127, fg = cg & 127, fb = cb & 127;
    const short *p0 = cube + lut3d_cell_b[cb >> 7] + lut3d_cell_g[cg >> 7] + lut3d_cell_r[cr >> 7];
    const short *p1 = p0 + LUT3D_SB;                /* b + 1 layer */
    const short *pc = p1 + LUT3D_SG + LUT3D_SR;     /* c111 */
    const short *pa, *pb;
    int w0, wa, wb, wc;

    /* tetrahedral: out = w0*c000 + wa*A + wb*B + wc*c111, weights sum to 128 */
    if (fr >= fg) {
        if (fg >= fb)      { pa = p0 + LUT3D_SR; pb = p0 + LUT3D_SG + LUT3D_SR; w0 = 128 - fr; wa = fr - fg; wb = fg - fb; wc = fb; } /* r>=g>=b */
        else if (fr >= fb) { pa = p0 + LUT3D_SR; pb = p1 + LUT3D_SR;            w0 = 128 - fr; wa = fr - fb; wb = fb - fg; wc = fg; } /* r>=b>g  */
        else               { pa = p1;            pb = p1 + LUT3D_SR;            w0 = 128 - fb; wa = fb - fr; wb = fr - fg; wc = fg; } /* b>r>=g  */
    } else {
        if (fb >= fg)      { pa = p1;            pb = p1 + LUT3D_SG;            w0 = 128 - fb; wa = fb - fg; wb = fg - fr; wc = fr; } /* b>=g>r  */
        else if (fb >= fr) { pa = p0 + LUT3D_SG; pb = p1 + LUT3D_SG;            w0 = 128 - fg; wa = fg - fb; wb = fb - fr; wc = fr; } /* g>b>=r  */
        else               { pa = p0 + LUT3D_SG; pb = p0 + LUT3D_SG + LUT3D_SR; w0 = 128 - fg; wa = fg - fr; wb = fr - fb; wc = fb; } /* g>r>b   */
    }

    /* the +2 bias stored in the cube turns the shift into rounding */
    *dr = (w0 * p0[0] + wa * pa[0] + wb * pb[0] + wc * pc[0]) >> (LUT3D_FRAC_BITS + LUT3D_DELTA_SHIFT);
    *dg = (w0 * p0[1] + wa * pa[1] + wb * pb[1] + wc * pc[1]) >> (LUT3D_FRAC_BITS + LUT3D_DELTA_SHIFT);
    *db = (w0 * p0[2] + wa * pa[2] + wb * pb[2] + wc * pc[2]) >> (LUT3D_FRAC_BITS + LUT3D_DELTA_SHIFT);

    /* highlight fade */
    if (f) {
        int sc = lut3d_fade_tab[f];
        *dr = lut3d_fscale(*dr, sc);
        *dg = lut3d_fscale(*dg, sc);
        *db = lut3d_fscale(*db, sc);
    }
}

/* highlight fade level 0..31 of a block whose highest actual photosite is m
   (it depends only on the raw value; it is in the G shaper) */
LUT3D_INLINE unsigned lut3d_fade_level(const unsigned short *lut, int m)
{
    return lut[LUT3D_RT_SHAPER_LEN + (m >> 1)] >> 11;
}

/* LUT delta for one RGB sample of raw values r,g,b 0..4095 (incl. black),
   highest photosite m, without chroma smoothing (tests, single samples) */
LUT3D_INLINE void lut3d_delta(const unsigned short *lut, int r, int g, int b, int m,
                              int *dr, int *dg, int *db)
{
    lut3d_delta_xy(lut, lut[r >> 1] & LUT3D_XMASK, lut[LUT3D_RT_SHAPER_LEN + (g >> 1)] & LUT3D_XMASK,
                   lut[2 * LUT3D_RT_SHAPER_LEN + (b >> 1)] & LUT3D_XMASK, lut3d_fade_level(lut, m), dr, dg, db);
}
/* add a delta to a photosite and clamp to 1..4095. 0 is left alone: it marks
   a defective photosite from the factory map (the firmware zeroes about 12700
   of them in the RAW and fills them in later; if the LUT made one non-zero it
   would show as a black dot). Clipped photosites (4095) may change: with the
   highlight fade a block holding one gets no delta anyway, and files without
   the fade (LUT3D_FLAG_NO_FADE) set blown highlights to what the look makes
   of white (the camera shows them white only while they stay at 4095). */
LUT3D_INLINE int lut3d_add(int v, int d)
{
    if ((unsigned)(v - 1) < 0xFFFu) {               /* v is 1..4095 */
        v += d;
        if (v < 1) v = 1;                           /* never make a new 0 (defect marker) */
        if (v >= 0x1000) v = 0x1000 - 1;
    }
    return v;
}

/* average of the two G photosites, ignoring a zeroed (defective) one */
LUT3D_INLINE int lut3d_gavg(int g1, int g2)
{
    if (g1 && g2)
        return (g1 + g2) >> 1;
    return g1 | g2;
}

/* One channel of the hot/dead pixel guard. l and r are the original
   estimates of the same channel in the left and right blocks. Returns the
   value to use instead of c and sets *out:
     2      c is 0, a zeroed defective photosite: no data, use the mean of
            the (non-zero) neighbours
     +1/-1  c sticks out above/below both neighbours by more than the larger
            of T0 + c/4 and the noise threshold of this shot (6 sigma, from
            lut3d_set_noise; for G, the mean of two photosites, / sqrt(2));
            the return value is the nearer neighbour (median of three)
     0      c is fine */
LUT3D_INLINE int lut3d_check(int l, int c, int r, const unsigned short *noise, int is_g, int *out)
{
    int hi, lo, t, tn;
    if (l == 0) l = r;              /* a zeroed neighbour is no reference */
    if (r == 0) r = l;
    if (c == 0) {
        *out = 2;
        return (l + r) >> 1;
    }
    *out = 0;
    if (l == 0)
        return c;
    hi = l > r ? l : r;
    lo = l > r ? r : l;
    t = LUT3D_OUTLIER_T0 + (c >> LUT3D_OUTLIER_SHIFT);
    tn = noise[c >> 8];
    if (is_g)
        tn = (tn * 181) >> 8;
    if (tn > t)
        t = tn;
    if (c - hi > t) { *out = 1; return hi; }
    if (lo - c > t) { *out = -1; return lo; }
    return c;
}
/* |c - l| > T0 + c/4 ? If not, c cannot stick out of both neighbours
   (l lies between them), so lut3d_check would report it as fine. */
LUT3D_INLINE int lut3d_far(int l, int c)
{
    int t = LUT3D_OUTLIER_T0 + (c >> LUT3D_OUTLIER_SHIFT);
    return (unsigned)(c - l + t) > (unsigned)(2 * t);
}

/* Hot/dead pixel guard (see top of file). (lr,lg,lb) and (rr,rg,rb) are the
   original estimates of the left and right neighbour blocks; (*r,*g,*b) the
   block's own estimate, corrected in place. A defective photosite moves one
   channel only, while a real feature one block wide (a line, a glint, text)
   moves all of them, so a channel that sticks out is only replaced when it
   is the only one. Zeroed channels are always replaced. Returns a mask of
   the channels replaced as outliers (1 R, 2 G, 4 B), 0 almost always.
   The quick test against the left neighbour skips the full check for
   almost every block. */
LUT3D_INLINE int lut3d_robust(const unsigned short *lut, int lr, int lg, int lb, int *r, int *g, int *b,
                              int rr, int rg, int rb)
{
    int mask = 0;
    if (lut3d_far(lr, *r) | lut3d_far(lg, *g) | lut3d_far(lb, *b) | !*r | !*g | !*b) {
        const unsigned short *noise = lut + LUT3D_RT_NOISE;
        int or_, og, ob;
        int vr = lut3d_check(lr, *r, rr, noise, 0, &or_);
        int vg = lut3d_check(lg, *g, rg, noise, 1, &og);
        int vb = lut3d_check(lb, *b, rb, noise, 0, &ob);
        if (or_ == 2) *r = vr;
        if (og == 2) *g = vg;
        if (ob == 2) *b = vb;
        if ((or_ & 1) + (og & 1) + (ob & 1) == 1) {
            if (or_ & 1) { *r = vr; mask = 1; }
            if (og & 1)  { *g = vg; mask = 2; }
            if (ob & 1)  { *b = vb; mask = 4; }
#ifdef LUT3D_COUNT_REPLACED
            lut3d_replaced++;
#endif
        }
    }
    return mask;
}

/* Highest photosite value of a block for the highlight fade (lut3d_delta).
   A photosite the guard has found defective (mask) does not count: its
   channel's corrected estimate is used instead. */
LUT3D_INLINE int lut3d_block_max(int r, int g1, int g2, int b, int er, int eg, int eb, int mask)
{
    int m;
    if (mask & 1) r = er;
    if (mask & 2) g1 = g2 = eg;
    if (mask & 4) b = eb;
    m = g1 > g2 ? g1 : g2;
    if (r > m) m = r;
    if (b > m) m = b;
    return m;
}
/* --- Bayer layouts: photosite selectors, a=(x,y) b=(x+1,y) c=(x,y+1) d=(x+1,y+1) --- */
#define LUT3D_RGGB_R(a, b, c, d)  a
#define LUT3D_RGGB_G1(a, b, c, d) b
#define LUT3D_RGGB_G2(a, b, c, d) c
#define LUT3D_RGGB_B(a, b, c, d)  d
#define LUT3D_GRBG_R(a, b, c, d)  b
#define LUT3D_GRBG_G1(a, b, c, d) a
#define LUT3D_GRBG_G2(a, b, c, d) d
#define LUT3D_GRBG_B(a, b, c, d)  c
#define LUT3D_GBRG_R(a, b, c, d)  c
#define LUT3D_GBRG_G1(a, b, c, d) a
#define LUT3D_GBRG_G2(a, b, c, d) d
#define LUT3D_GBRG_B(a, b, c, d)  b
#define LUT3D_BGGR_R(a, b, c, d)  d
#define LUT3D_BGGR_G1(a, b, c, d) b
#define LUT3D_BGGR_G2(a, b, c, d) c
#define LUT3D_BGGR_B(a, b, c, d)  a
#define LUT3D_SLOW_R(a, b, c, d)  a     /* generic path: already in R, G1, G2, B order */
#define LUT3D_SLOW_G1(a, b, c, d) b
#define LUT3D_SLOW_G2(a, b, c, d) c
#define LUT3D_SLOW_B(a, b, c, d)  d

/* --- per block data between the passes ---
   P word: (xR - xG + BIAS) << 16 | (xB - xG + BIAS), grid coordinate
   differences (the colour of the estimate), 12 bits each, so a sum of
   [1 2 1] x [1 2 1] = 16 P words still has separate 16-bit fields
   (the R and B shaper entries carry the BIAS: P = (xR << 16 | xB) -
   (xG << 16 | xG));
   Q word: f << 11 | xG, f = the highlight fade level of the block's highest
   photosite m (the fade bits of the G shaper entry of m). */
LUT3D_INLINE void lut3d_store(const unsigned short *lut, int er, int eg, int eb, int m, unsigned *p, unsigned *q)
{
    int xr = lut[er >> 1];                                          /* coordinate + BIAS */
    int xg = lut[LUT3D_RT_SHAPER_LEN + (eg >> 1)] & LUT3D_XMASK;
    int xb = lut[2 * LUT3D_RT_SHAPER_LEN + (eb >> 1)];
    *p = ((unsigned)(xr - xg) << 16) | (unsigned)(xb - xg);
    *q = (lut[LUT3D_RT_SHAPER_LEN + (m >> 1)] & ~LUT3D_XMASK) | (unsigned)xg;
}

/* pass 1a: the colour of the block a b c d, two words at E:
   E[0] = R << 16 | B, E[1] = max(G1, G2) << 16 | G estimate (lut3d_gavg) */
#define LUT3D_GATHER(PAT, a, b, c, d, E) do { \
    int g1_ = LUT3D_##PAT##_G1(a, b, c, d), g2_ = LUT3D_##PAT##_G2(a, b, c, d); \
    (E)[0] = ((unsigned)LUT3D_##PAT##_R(a, b, c, d) << 16) | (unsigned)LUT3D_##PAT##_B(a, b, c, d); \
    (E)[1] = ((unsigned)(g1_ > g2_ ? g1_ : g2_) << 16) | (unsigned)lut3d_gavg(g1_, g2_); \
} while (0)

/* pass 1b: hot pixel guard, block max and grid coordinates of every block
   of a row, from the gathered colours (e[-2], e[-1] and e[2 nb], e[2 nb + 1]
   hold the mirrored neighbours of the end blocks) -> P words, and the Q
   word of block k into e[2k + 1] (no longer needed then). The guard
   compares with the original colours of the left and right blocks, which
   slide along in registers. */
/* one block of pass 1b: colour (cr, cg, cb, gm = max(G1, G2)) and the
   original colours of the left and right blocks -> stores the P word,
   returns the Q word */
LUT3D_INLINE unsigned lut3d_est_one(const unsigned short *lut, int lr, int lg, int lb, int cr, int cg, int cb,
                                    int gm, int rr, int rg, int rb, unsigned *p)
{
    int er = cr, eg = cg, eb = cb, m, x;
    unsigned q;
    int mask = lut3d_robust(lut, lr, lg, lb, &er, &eg, &eb, rr, rg, rb);
    /* highest photosite; a channel found defective counts with its estimate */
    m = (mask & 2) ? eg : gm;
    x = (mask & 1) ? er : cr;
    if (x > m) m = x;
    x = (mask & 4) ? eb : cb;
    if (x > m) m = x;
    lut3d_store(lut, er, eg, eb, m, p, &q);
    return q;
}

static void lut3d_est_blocks(unsigned *e, int nb, const unsigned short *lut, unsigned *p)
{
    const unsigned *end = e + 2 * nb;
    int lr = (int)(e[-2] >> 16), lb = (int)(e[-2] & 0xFFFF), lg = (int)(e[-1] & 0xFFFF);
    int cr = (int)(e[0] >> 16), cb = (int)(e[0] & 0xFFFF), cg = (int)(e[1] & 0xFFFF);
    for (; e < end; e += 2, p++) {
        int rr = (int)(e[2] >> 16), rb = (int)(e[2] & 0xFFFF), rg = (int)(e[3] & 0xFFFF);
        e[1] = lut3d_est_one(lut, lr, lg, lb, cr, cg, cb, (int)(e[1] >> 16), rr, rg, rb, p);
        lr = cr; lb = cb; lg = cg;
        cr = rr; cb = rb; cg = rg;
    }
}

/* lut3d_est_one for block e whose neighbours e[-2], e[-1], e[2], e[3] are
   all original (the rare path of the ARM loop) */
static __attribute__((used, noinline)) unsigned lut3d_est_rare(const unsigned short *lut, const unsigned *e, unsigned *p)
{
    return lut3d_est_one(lut, (int)(e[-2] >> 16), (int)(e[-1] & 0xFFFF), (int)(e[-2] & 0xFFFF),
                         (int)(e[0] >> 16), (int)(e[1] & 0xFFFF), (int)(e[0] & 0xFFFF), (int)(e[1] >> 16),
                         (int)(e[2] >> 16), (int)(e[3] & 0xFFFF), (int)(e[2] & 0xFFFF), p);
}

/* The edge and line tests of lut3d_chroma_row check both fields of a packed
   word at once. A test value x is a signed combination of P words, |x| <=
   16380 per field, whose biases cancel. With k1 = 32768 + t and k2 = 32767 - t
   per field (t <= LUT3D_TMAX), bit 15 of each field of x + k1 is set when
   x >= -t and bit 15 of x + k2 when x > t; the 32-bit sums have no carries
   between the fields (each field of the true sum stays in 0..65535).
   K: LUT3D_K_WORDS per grid cell of xG (lut3d_process): edge k1, k2 - k1,
   the cube address of the cell (these three for the ARM loop), edge k2,
   line k1, k2. */
#define LUT3D_B15       0x80008000u
#define LUT3D_K_WORDS   8

/* pass 2a: smoothed colour and LUT delta of every block of a row.
   t, m, b: P words of the rows above, this one and below (index -1 and nb
   valid); c: two words per block, in: Q word at c[2j + 1], out: c[2j] =
   dR << 16 | dB (signed 16 bit each), c[2j + 1] = dG; K: test constants.
   The delta is computed here, not in the RAW loop, so the photosites of a
   group are not in registers meanwhile. Nothing is carried from block to
   block: on the ARM946 reloading is cheaper than the spills it would cause. */

/* the rare case of lut3d_chroma_row, an edge or a line near the block:
   which way to average, recomputed from memory (a separate function, so
   the common path keeps no values alive for it). k: the block's K words.
   Averaging along the column (or row) needs that column (row) to be one
   colour, the block included: |2 mc - tc - bc| <= t2. That catches a line
   ending at an edge, and a line crossing an edge whose colour happens to
   be the mean of both sides (the line test sees nothing there). */
static __attribute__((used, noinline))
unsigned lut3d_chroma_edge(const unsigned *t, const unsigned *m, const unsigned *b, const unsigned *k)
{
    unsigned c4 = t[-1] + t[1] + b[-1] + b[1];
    unsigned gc = (t[1] + b[1]) - (t[-1] + b[-1]) + 2 * (m[1] - m[-1]);
    unsigned gr = (b[-1] + b[1]) - (t[-1] + t[1]) + 2 * (b[0] - t[0]);
    unsigned lv = 2 * (t[0] + b[0]) - c4, lh = 2 * (m[-1] + m[1]) - c4;
    unsigned along_col = (~((gc + k[0]) & (lv + k[0])) | (gc + k[3]) | (lv + k[3])) & LUT3D_B15;
    unsigned along_row = (~((gr + k[0]) & (lh + k[0])) | (gr + k[3]) | (lh + k[3])) & LUT3D_B15;
    unsigned uc;
    if (along_col && along_row)
        return m[0] << 4;                                       /* no averaging */
    uc = 2 * m[0] - (along_row ? m[-1] + m[1] : t[0] + b[0]);   /* is that line one colour? */
    if ((~(uc + k[4]) | (uc + k[5])) & LUT3D_B15)
        return m[0] << 4;
    if (along_row) return (m[-1] + 2 * m[0] + m[1]) << 2;       /* along the row */
    return (t[0] + 2 * m[0] + b[0]) << 2;                      /* along the column */
}

static void lut3d_chroma_row(const unsigned *t, const unsigned *m, const unsigned *b, unsigned *c,
                             const unsigned *K, const unsigned short *lut, int nb)
{
    const unsigned *end = t + nb;
    for (; t < end; t++, m++, b++, c += 2) {
        unsigned tl = t[-1], tr = t[1], bl = b[-1], br = b[1], ml = m[-1], mr = m[1];
        unsigned vt = t[0] + b[0], hm = ml + mr, c4 = tl + tr + bl + br;
        unsigned gc = (tr + br) - (tl + bl) + 2 * (mr - ml);       /* right vs left column */
        unsigned gr = (bl + br) - (tl + tr) + 2 * (b[0] - t[0]);   /* bottom vs top row */
        unsigned lv = 2 * vt - c4, lh = 2 * hm - c4;                /* a line through the block */
        unsigned qj = c[1], xg = qj & LUT3D_XMASK, s;
        const unsigned *k = K + ((qj >> 4) & (15 << 3));            /* cell xg >> 7, LUT3D_K_WORDS */
        unsigned k0 = k[0], k1 = k[3];
        int xr, xb;

        if (((~((gc + k0) & (gr + k0) & (lv + k0) & (lh + k0)) | (gc + k1) | (gr + k1) | (lv + k1) | (lh + k1))
             & LUT3D_B15) == 0)
            s = c4 + 2 * (vt + hm) + 4 * m[0];                      /* 16 x (difference + BIAS) */
        else
            s = lut3d_chroma_edge(t, m, b, k);                      /* an edge or a line: rare */
        xr = (int)xg + (int)(((s >> 16) + 8) >> 4) - LUT3D_BIAS;
        xb = (int)xg + (int)(((s & 0xFFFF) + 8) >> 4) - LUT3D_BIAS;
        xr = xr < 0 ? 0 : xr > LUT3D_XMASK ? LUT3D_XMASK : xr;
        xb = xb < 0 ? 0 : xb > LUT3D_XMASK ? LUT3D_XMASK : xb;
        {
            int dr, dg, db;
            lut3d_delta_xy(lut, xr, xg, xb, qj >> 11, &dr, &dg, &db);
            c[0] = ((unsigned)dr << 16) | ((unsigned)db & 0xFFFF);
            c[1] = (unsigned)dg;
        }
    }
}

/* ARMv5TE version of lut3d_chroma_row, bit-exact (armcheck).
   Registers in the loop: r0 = t, r1 = m, r2 = b at block j-1 (ldm of 3
   words), r3 = c; the tests as in C (A = and of x + k0, B = or of x + k1,
   a block is plain when bits 15 and 31 of A & ~B are set). The K words of
   the xG cell also hold the cube address of that cell. A cube node is two
   words (R | G << 16, B | 0), so a tetrahedron is 8 word loads at
   immediate offsets from p0 and 12 smulxy; each of the 6 has its own copy
   of the loop end. Two copies of the whole loop: without and with the
   highlight fade (fade != 0). Rare paths: an edge (lut3d_chroma_edge), a
   coordinate out of 0..2047 (clamp), a fade level (.Lcr_fade). */
#ifdef LUT3D_ASM
#if LUT3D_SR != 4 || LUT3D_N != 17
#error "lut3d_chroma_row_arm assumes 4 values per node and 17 nodes per axis"
#endif
void lut3d_chroma_row_arm(const unsigned *t, const unsigned *m, const unsigned *b, unsigned *c,
                          const unsigned *K, int nb, int fade);
__asm__(
"   .pushsection .text\n"
"   .align  2\n"
"   .global lut3d_chroma_row_arm\n"
"   .type   lut3d_chroma_row_arm, %function\n"
/* the tetrahedron with weights 128 - f1, f1 - f2, f2 - f3, f3 at the nodes
   p0 (r12), p0 + oa, p0 + ob and c111 (byte offsets); then the deltas
   (R r7, G r8, B r6) to c, and on to the next block */
"   .macro  LUT3D_CR_TET f1, f2, f3, oa, ob, fade\n"
"   ldr     r5, [r12]\n"
"   ldr     lr, [r12, #4]\n"
"   sub     r4, \\f1, \\f2\n"
"   rsb     \\f1, \\f1, #128\n"
"   smulbb  r7, \\f1, r5\n"
"   smulbt  r8, \\f1, r5\n"
"   smulbb  r6, \\f1, lr\n"
"   ldr     r5, [r12, #\\oa]\n"
"   ldr     lr, [r12, #\\oa+4]\n"
"   sub     \\f2, \\f2, \\f3\n"
"   smlabb  r7, r4, r5, r7\n"
"   smlabt  r8, r4, r5, r8\n"
"   smlabb  r6, r4, lr, r6\n"
"   ldr     r5, [r12, #\\ob]\n"
"   ldr     lr, [r12, #\\ob+4]\n"
"   smlabb  r7, \\f2, r5, r7\n"
"   smlabt  r8, \\f2, r5, r8\n"
"   smlabb  r6, \\f2, lr, r6\n"
"   ldr     r5, [r12, #2456]\n"
"   ldr     lr, [r12, #2460]\n"
"   smlabb  r7, \\f3, r5, r7\n"
"   smlabt  r8, \\f3, r5, r8\n"
"   smlabb  r6, \\f3, lr, r6\n"
"   .if \\fade\n"
"   ldr     r5, [r3, #4]\n"             /* Q word */
"   mov     r7, r7, asr #9\n"           /* dR */
"   mov     r8, r8, asr #9\n"           /* dG */
"   mov     r6, r6, asr #9\n"           /* dB */
"   movs    r5, r5, lsr #11\n"          /* fade level */
"   blne    .Lcr_fade\n"
"   ldr     r9, [sp]\n"                 /* last t */
"   mov     r6, r6, lsl #16\n"
"   mov     r6, r6, lsr #16\n"
"   .else\n"
"   ldr     r9, [sp]\n"
"   mov     r7, r7, asr #9\n"
"   mov     r8, r8, asr #9\n"
"   mov     r6, r6, lsl #7\n"
"   mov     r6, r6, lsr #16\n"          /* dB & 0xFFFF */
"   .endif\n"
"   orr     r6, r6, r7, lsl #16\n"
"   stmia   r3!, {r6, r8}\n"            /* c[0] = dR << 16 | dB, c[1] = dG */
"   cmp     r0, r9\n"
"   bne     .Lcr_loop\\fade\n"
"   b       .Lcr_done\n"
"   .endm\n"
"   .macro  LUT3D_CR_LOOP fade\n"
".Lcr_loop\\fade:\n"
"   ldmia   r0, {r4, r5, r6}\n"         /* tl tc tr */
"   ldmia   r2, {r7, r8, r9}\n"         /* bl bc br */
"   add     r0, r0, #4\n"
"   add     r2, r2, #4\n"
"   add     r10, r4, r7\n"              /* sl */
"   add     r11, r6, r9\n"              /* sr */
"   add     r12, r10, r11\n"            /* c4 */
"   sub     r11, r11, r10\n"            /* sr - sl */
"   add     r10, r7, r9\n"              /* sb */
"   add     r4, r4, r6\n"               /* st */
"   sub     r10, r10, r4\n"             /* sb - st */
"   add     r4, r5, r8\n"               /* vt */
"   sub     r5, r8, r5\n"               /* bc - tc */
"   add     r10, r10, r5, lsl #1\n"     /* gr */
"   ldmia   r1, {r5, r6, r7}\n"         /* ml mc mr */
"   add     r1, r1, #4\n"
"   add     r8, r5, r7\n"               /* hm */
"   sub     r9, r7, r5\n"
"   add     r11, r11, r9, lsl #1\n"     /* gc */
"   rsb     r9, r12, r4, lsl #1\n"      /* lv */
"   rsb     r5, r12, r8, lsl #1\n"      /* lh */
"   add     r7, r4, r8\n"
"   add     r7, r12, r7, lsl #1\n"
"   add     r7, r7, r6, lsl #2\n"       /* s (plain block) */
"   ldr     r12, [r3, #4]\n"            /* Q word */
"   ldr     r8, [sp, #4]\n"             /* K */
"   and     r6, r12, #0x780\n"
"   add     r8, r8, r6, lsr #2\n"       /* the K words of the xG cell */
"   ldmia   r8, {r4, r6, r8}\n"         /* k0, k1 - k0, cube address */
"   add     lr, r11, r4\n"
"   add     r11, lr, r6\n"
"   add     r10, r10, r4\n"
"   and     lr, lr, r10\n"
"   add     r10, r10, r6\n"
"   orr     r11, r11, r10\n"
"   add     r9, r9, r4\n"
"   and     lr, lr, r9\n"
"   add     r9, r9, r6\n"
"   orr     r11, r11, r9\n"
"   add     r5, r5, r4\n"
"   and     lr, lr, r5\n"               /* A */
"   add     r5, r5, r6\n"
"   orr     r11, r11, r5\n"             /* B */
"   bic     lr, lr, r11\n"
"   ands    lr, lr, lr, lsl #16\n"      /* N = both fields plain */
"   bpl     .Lcr_edge\\fade\n"
".Lcr_s\\fade:\n"                       /* r7 = s, r8 = cube address of the xG cell, r12 = Q */
"   add     r7, r7, #8\n"               /* rounding of the B field */
"   add     r6, r7, #0x80000\n"         /* and of the R field */
"   .if \\fade\n"
"   bic     r12, r12, #0xF800\n"        /* xg (without fade, Q = xg) */
"   .endif\n"
"   sub     r5, r12, #2048\n"
"   add     r6, r5, r6, lsr #20\n"      /* xr */
"   mov     r7, r7, lsl #16\n"
"   add     r7, r5, r7, lsr #20\n"      /* xb */
"   orr     r5, r6, r7\n"
"   cmp     r5, #2048\n"
"   bhs     .Lcr_clamp\\fade\n"
".Lcr_xy\\fade:\n"
"   and     r9, r6, #127\n"             /* fr */
"   and     r10, r12, #127\n"           /* fg */
"   and     r11, r7, #127\n"            /* fb */
"   mov     r12, r7, lsr #7\n"
"   add     r12, r12, r12, lsl #4\n"
"   add     r12, r12, r12, lsl #4\n"    /* 289 cell b */
"   add     r12, r12, r6, lsr #7\n"     /* + cell r */
"   add     r12, r8, r12, lsl #3\n"     /* p0 */
"   cmp     r9, r10\n"
"   blt     1f\n"
"   cmp     r10, r11\n"
"   bge     2f\n"
"   cmp     r9, r11\n"
"   bge     3f\n"
"   LUT3D_CR_TET r11, r9, r10, 2312, 2320, \\fade\n"  /* b > r >= g */
"1: cmp     r11, r10\n"
"   bge     4f\n"
"   cmp     r11, r9\n"
"   bge     5f\n"
"   LUT3D_CR_TET r10, r9, r11, 136, 144, \\fade\n"    /* g > r > b */
"2: LUT3D_CR_TET r9, r10, r11, 8, 144, \\fade\n"      /* r >= g >= b */
"3: LUT3D_CR_TET r9, r11, r10, 8, 2320, \\fade\n"     /* r >= b > g */
"4: LUT3D_CR_TET r11, r10, r9, 2312, 2448, \\fade\n"  /* b >= g > r */
"5: LUT3D_CR_TET r10, r11, r9, 136, 2448, \\fade\n"   /* g > b >= r */
".Lcr_edge\\fade:\n"                    /* s = lut3d_chroma_edge(t, m, b, k) */
"   push    {r0-r3}\n"
"   ldr     r3, [sp, #20]\n"
"   and     lr, r12, #0x780\n"
"   add     r3, r3, lr, lsr #2\n"
"   bl      lut3d_chroma_edge\n"
"   mov     r7, r0\n"
"   pop     {r0-r3}\n"
"   ldr     r12, [r3, #4]\n"
"   b       .Lcr_s\\fade\n"
".Lcr_clamp\\fade:\n"                   /* xr, xb to 0..2047 */
"   bic     r6, r6, r6, asr #31\n"
"   cmp     r6, #2048\n"
"   movge   r6, #2048\n"
"   subge   r6, r6, #1\n"
"   bic     r7, r7, r7, asr #31\n"
"   cmp     r7, #2048\n"
"   movge   r7, #2048\n"
"   subge   r7, r7, #1\n"
"   b       .Lcr_xy\\fade\n"
"   .endm\n"
"lut3d_chroma_row_arm:\n"
"   push    {r4-r11, lr}\n"
"   sub     sp, sp, #8\n"               /* [sp] last t, [sp+4] K */
"   ldr     r4, [sp, #48]\n"            /* nb */
"   ldr     r5, [sp, #44]\n"            /* K */
"   ldr     r6, [sp, #52]\n"            /* fade */
"   cmp     r4, #0\n"
"   ble     .Lcr_done\n"
"   str     r5, [sp, #4]\n"
"   add     r4, r0, r4, lsl #2\n"
"   sub     r4, r4, #4\n"
"   str     r4, [sp]\n"
"   sub     r0, r0, #4\n"
"   sub     r1, r1, #4\n"
"   sub     r2, r2, #4\n"
"   cmp     r6, #0\n"
"   bne     .Lcr_loop1\n"
"   LUT3D_CR_LOOP 0\n"
"   LUT3D_CR_LOOP 1\n"
".Lcr_done:\n"
"   add     sp, sp, #8\n"
"   pop     {r4-r11, pc}\n"
".Lcr_fade:\n"                          /* r7, r8, r6 = d >= 0 ? (d sc + 128) >> 8 : -((-d sc + 128) >> 8), sc = fade_tab[r5] */
"   adr     r10, .Lcr_fadetab\n"
"   add     r10, r10, r5, lsl #1\n"
"   ldrh    r10, [r10]\n"
"   cmp     r7, #0\n"
"   rsblt   r7, r7, #0\n"
"   mul     r4, r7, r10\n"
"   add     r4, r4, #128\n"
"   mov     r7, r4, lsr #8\n"
"   rsblt   r7, r7, #0\n"
"   cmp     r8, #0\n"
"   rsblt   r8, r8, #0\n"
"   mul     r4, r8, r10\n"
"   add     r4, r4, #128\n"
"   mov     r8, r4, lsr #8\n"
"   rsblt   r8, r8, #0\n"
"   cmp     r6, #0\n"
"   rsblt   r6, r6, #0\n"
"   mul     r4, r6, r10\n"
"   add     r4, r4, #128\n"
"   mov     r6, r4, lsr #8\n"
"   rsblt   r6, r6, #0\n"
"   bx      lr\n"
"   .align  1\n"
".Lcr_fadetab:\n"                       /* = lut3d_fade_tab */
"   .short  256, 248, 239, 231, 223, 215, 206, 198, 190, 182, 173, 165, 157, 149, 140, 132\n"
"   .short  124, 116, 107, 99, 91, 83, 74, 66, 58, 50, 41, 33, 25, 17, 8, 0\n"
"   .align  2\n"
"   .size   lut3d_chroma_row_arm, .-lut3d_chroma_row_arm\n"
"   .purgem LUT3D_CR_LOOP\n"
"   .purgem LUT3D_CR_TET\n"
"   .popsection\n"
);
#endif

/* pass 2b: add the LUT delta of the block (two words from
   lut3d_chroma_row at DW) to the photosites a b c d */
#define LUT3D_APPLY(PAT, a, b, c, d, DW) do { \
    unsigned d0_ = (DW)[0]; \
    int dr_ = (int)d0_ >> 16, db_ = (int)(d0_ << 16) >> 16, dg_ = (int)(DW)[1]; \
    LUT3D_##PAT##_R(a, b, c, d)  = lut3d_add(LUT3D_##PAT##_R(a, b, c, d),  dr_); \
    LUT3D_##PAT##_G1(a, b, c, d) = lut3d_add(LUT3D_##PAT##_G1(a, b, c, d), dg_); \
    LUT3D_##PAT##_G2(a, b, c, d) = lut3d_add(LUT3D_##PAT##_G2(a, b, c, d), dg_); \
    LUT3D_##PAT##_B(a, b, c, d)  = lut3d_add(LUT3D_##PAT##_B(a, b, c, d),  db_); \
} while (0)

/* --- 12-bit packing: 4 pixels in 6 bytes (matches core/raw.c get_raw_pixel) --- */

static inline void lut3d_unpack4(const unsigned char *a, int p[4])
{
    p[0] = (a[1] << 4) | (a[0] >> 4);
    p[1] = ((a[0] & 0x0F) << 8) | a[3];
    p[2] = (a[2] << 4) | (a[5] >> 4);
    p[3] = ((a[5] & 0x0F) << 8) | a[4];
}

static inline void lut3d_pack4(unsigned char *a, const int p[4])
{
    a[0] = ((p[0] << 4) & 0xF0) | ((p[1] >> 8) & 0x0F);
    a[1] = (p[0] >> 4) & 0xFF;
    a[2] = (p[2] >> 4) & 0xFF;
    a[3] = p[1] & 0xFF;
    a[4] = p[3] & 0xFF;
    a[5] = ((p[2] << 4) & 0xF0) | ((p[3] >> 8) & 0x0F);
}

/* Same packing seen as three little endian 32-bit words = 8 pixels. */
#define LUT3D_P0(w0)        (((w0) >> 4) & 0xFFF)
#define LUT3D_P1(w0)        ((((w0) & 0xF) << 8) | ((w0) >> 24))
#define LUT3D_P2(w0, w1)    ((((w0) >> 12) & 0xFF0) | (((w1) >> 12) & 0xF))
#define LUT3D_P3(w1)        ((w1) & 0xFFF)
#define LUT3D_P4(w1)        ((w1) >> 20)
#define LUT3D_P5(w1, w2)    ((((w1) >> 8) & 0xF00) | (((w2) >> 8) & 0xFF))
#define LUT3D_P6(w2)        ((((w2) & 0xFF) << 4) | ((w2) >> 28))
#define LUT3D_P7(w2)        (((w2) >> 16) & 0xFFF)

#define LUT3D_W0(p0, p1, p2)     (((unsigned)(p0) << 4) | ((unsigned)(p1) >> 8) | \
                                  (((unsigned)(p2) >> 4) << 16) | ((unsigned)(p1) << 24))
#define LUT3D_W1(p2, p3, p4, p5) ((unsigned)(p3) | (((unsigned)(p2) & 0xF) << 12) | \
                                  (((unsigned)(p5) >> 8) << 16) | ((unsigned)(p4) << 20))
#define LUT3D_W2(p5, p6, p7)     (((unsigned)(p6) >> 4) | (((unsigned)(p5) & 0xFF) << 8) | \
                                  ((unsigned)(p7) << 16) | (((unsigned)(p6) & 0xF) << 28))

typedef void (*lut3d_gather_fn)(const unsigned *u, const unsigned *v, int groups, unsigned *e);
typedef void (*lut3d_apply_fn)(unsigned *u, unsigned *v, int groups, const unsigned *dw);

/* Fast path, pass 1a: gather the block colours of one row pair (u: even
   row, v: odd row), `groups` x 8 pixels (4 blocks), word aligned, starting
   at the first block of the row. The RAW is only read. */
#define LUT3D_DEFINE_GATHER(NAME, PAT) \
static void NAME(const unsigned *u, const unsigned *v, int groups, unsigned *e) \
{ \
    for (; groups > 0; groups--, u += 3, v += 3, e += 8) { \
        unsigned u0 = u[0], v0 = v[0], u1 = u[1], v1 = v[1], u2 = u[2], v2 = v[2]; \
        LUT3D_GATHER(PAT, LUT3D_P0(u0), LUT3D_P1(u0), LUT3D_P0(v0), LUT3D_P1(v0), e); \
        LUT3D_GATHER(PAT, LUT3D_P2(u0, u1), LUT3D_P3(u1), LUT3D_P2(v0, v1), LUT3D_P3(v1), e + 2); \
        LUT3D_GATHER(PAT, LUT3D_P4(u1), LUT3D_P5(u1, u2), LUT3D_P4(v1), LUT3D_P5(v1, v2), e + 4); \
        LUT3D_GATHER(PAT, LUT3D_P6(u2), LUT3D_P7(u2), LUT3D_P6(v2), LUT3D_P7(v2), e + 6); \
    } \
}

/* Fast path, pass 2b: add the deltas dw (two words per block, from
   lut3d_chroma_row) to one row pair. Words are written as soon as they are
   complete. */
#define LUT3D_DEFINE_APPLY(NAME, PAT) \
static void NAME(unsigned *u, unsigned *v, int groups, const unsigned *dw) \
{ \
    for (; groups > 0; groups--, u += 3, v += 3, dw += 8) { \
        unsigned u0 = u[0], v0 = v[0], u1 = u[1], v1 = v[1], u2, v2; \
        int a0 = LUT3D_P0(u0), a1 = LUT3D_P1(u0), c0 = LUT3D_P0(v0), c1 = LUT3D_P1(v0); \
        int a2 = LUT3D_P2(u0, u1), a3 = LUT3D_P3(u1), c2 = LUT3D_P2(v0, v1), c3 = LUT3D_P3(v1); \
        int a4, a5, a6, a7, c4, c5, c6, c7; \
        LUT3D_APPLY(PAT, a0, a1, c0, c1, dw); \
        LUT3D_APPLY(PAT, a2, a3, c2, c3, dw + 2); \
        u[0] = LUT3D_W0(a0, a1, a2); v[0] = LUT3D_W0(c0, c1, c2); \
        u2 = u[2]; v2 = v[2]; \
        a4 = LUT3D_P4(u1); a5 = LUT3D_P5(u1, u2); c4 = LUT3D_P4(v1); c5 = LUT3D_P5(v1, v2); \
        LUT3D_APPLY(PAT, a4, a5, c4, c5, dw + 4); \
        u[1] = LUT3D_W1(a2, a3, a4, a5); v[1] = LUT3D_W1(c2, c3, c4, c5); \
        a6 = LUT3D_P6(u2); a7 = LUT3D_P7(u2); c6 = LUT3D_P6(v2); c7 = LUT3D_P7(v2); \
        LUT3D_APPLY(PAT, a6, a7, c6, c7, dw + 6); \
        u[2] = LUT3D_W2(a5, a6, a7); v[2] = LUT3D_W2(c5, c6, c7); \
    } \
}

LUT3D_DEFINE_GATHER(lut3d_gather_rggb, RGGB)
LUT3D_DEFINE_GATHER(lut3d_gather_grbg, GRBG)
LUT3D_DEFINE_GATHER(lut3d_gather_gbrg, GBRG)
LUT3D_DEFINE_GATHER(lut3d_gather_bggr, BGGR)
LUT3D_DEFINE_APPLY(lut3d_apply_rggb, RGGB)
LUT3D_DEFINE_APPLY(lut3d_apply_grbg, GRBG)
LUT3D_DEFINE_APPLY(lut3d_apply_gbrg, GBRG)
LUT3D_DEFINE_APPLY(lut3d_apply_bggr, BGGR)

/* ARMv5TE version of lut3d_apply_gbrg (the IXUS 105 order), bit-exact.
   A row of a group: 3 words -> 8 photosites in r7-r12, lr, r4 -> deltas
   added (no branches) -> 3 words. */
#ifdef LUT3D_ASM
void lut3d_apply_gbrg_arm(unsigned *u, unsigned *v, int groups, const unsigned *dw);
__asm__(
"   .pushsection .text\n"
"   .align  2\n"
"   .global lut3d_apply_gbrg_arm\n"
"   .type   lut3d_apply_gbrg_arm, %function\n"
/* photosite p += delta d, unless p is 0; the result clamped to 1..4095
   (lut3d_add). No branches: for p = 0 the cmpne is skipped and Z=1 keeps
   movlt from firing. r2 = 4095. Meanwhile d is loaded with `ld` from
   dw + doff for the photosite two on (no load stalls). */
"   .macro  LUT3D_AP_ADD p, d, ld, doff\n"
"   cmp     \\p, #0\n"
"   addne   \\p, \\p, \\d\n"
"   .ifnb   \\ld\n"
"   \\ld    \\d, [r3, #\\doff]\n"
"   .endif\n"
"   cmpne   \\p, #1\n"
"   movlt   \\p, #1\n"
"   cmp     \\p, r2\n"
"   movgt   \\p, r2\n"
"   .endm\n"
/* one row: words at \row (advanced by 12); even photosites get the delta
   at e0 + 8k, odd ones at o0 + 8k (k = block) */
"   .macro  LUT3D_AP_ROW row, lde, e0, ldo, o0\n"
"   ldmia   \\row, {r4, r5, r6}\n"
"   mov     r7, r4, lsl #16\n"
"   mov     r7, r7, lsr #20\n"              /* P0 */
"   mov     r8, r4, lsl #28\n"
"   mov     r8, r8, lsr #20\n"
"   orr     r8, r8, r4, lsr #24\n"          /* P1 */
"   mov     r9, r4, lsr #12\n"
"   and     r9, r9, #0xFF0\n"
"   mov     r10, r5, lsl #16\n"
"   orr     r9, r9, r10, lsr #28\n"         /* P2 */
"   mov     r10, r5, lsl #20\n"
"   mov     r10, r10, lsr #20\n"            /* P3 */
"   mov     r11, r5, lsr #20\n"             /* P4 */
"   mov     r12, r5, lsr #8\n"
"   \\lde   r5, [r3, #\\e0]\n"               /* delta of P0 */
"   and     r12, r12, #0xF00\n"
"   mov     r4, r6, lsl #16\n"
"   orr     r12, r12, r4, lsr #24\n"        /* P5 */
"   and     lr, r6, #0xFF\n"
"   mov     lr, lr, lsl #4\n"
"   orr     lr, lr, r6, lsr #28\n"          /* P6 */
"   mov     r4, r6, lsl #4\n"
"   \\ldo   r6, [r3, #\\o0]\n"               /* delta of P1 */
"   mov     r4, r4, lsr #20\n"              /* P7 */
"   LUT3D_AP_ADD r7, r5, \\lde, \\e0+8\n"
"   LUT3D_AP_ADD r8, r6, \\ldo, \\o0+8\n"
"   LUT3D_AP_ADD r9, r5, \\lde, \\e0+16\n"
"   LUT3D_AP_ADD r10, r6, \\ldo, \\o0+16\n"
"   LUT3D_AP_ADD r11, r5, \\lde, \\e0+24\n"
"   LUT3D_AP_ADD r12, r6, \\ldo, \\o0+24\n"
"   LUT3D_AP_ADD lr, r5\n"
"   LUT3D_AP_ADD r4, r6\n"
"   mov     r5, r7, lsl #4\n"
"   orr     r5, r5, r8, lsr #8\n"
"   mov     r6, r9, lsr #4\n"
"   orr     r5, r5, r6, lsl #16\n"
"   orr     r5, r5, r8, lsl #24\n"          /* W0 */
"   orr     r6, r10, r11, lsl #20\n"
"   and     r7, r9, #0xF\n"
"   orr     r6, r6, r7, lsl #12\n"
"   mov     r7, r12, lsr #8\n"
"   orr     r6, r6, r7, lsl #16\n"          /* W1 */
"   mov     r7, lr, lsr #4\n"
"   and     r8, r12, #0xFF\n"
"   orr     r7, r7, r8, lsl #8\n"
"   orr     r7, r7, r4, lsl #16\n"
"   orr     r7, r7, lr, lsl #28\n"          /* W2 */
"   stmia   \\row!, {r5, r6, r7}\n"
"   .endm\n"
"lut3d_apply_gbrg_arm:\n"
"   push    {r4-r11, lr}\n"
"   sub     sp, sp, #4\n"
"   cmp     r2, #0\n"
"   ble     .Lap_done\n"
"   add     r2, r3, r2, lsl #5\n"           /* end of the deltas */
"   str     r2, [sp]\n"
"   mov     r2, #0xF00\n"
"   orr     r2, r2, #0xFF\n"                /* 4095 */
".Lap_loop:\n"
"   LUT3D_AP_ROW r0, ldr, 4, ldrsh, 0\n"    /* G B row: G1 += dG, B += dB */
"   LUT3D_AP_ROW r1, ldrsh, 2, ldr, 4\n"    /* R G row: R += dR, G2 += dG */
"   ldr     r5, [sp]\n"
"   add     r3, r3, #32\n"
"   cmp     r3, r5\n"
"   bne     .Lap_loop\n"
".Lap_done:\n"
"   add     sp, sp, #4\n"
"   pop     {r4-r11, pc}\n"
"   .size   lut3d_apply_gbrg_arm, .-lut3d_apply_gbrg_arm\n"
"   .purgem LUT3D_AP_ROW\n"
"   .purgem LUT3D_AP_ADD\n"
"   .popsection\n"
);
#endif

/* Pass 1 in one loop for the GBRG word path of the ARM build: gather,
   guard and coordinates straight from the RAW words, no E words in
   between. lut3d_ge_rare does a block whose quick test fails (and block 0,
   whose left neighbour is the mirrored block 1) from the RAW again. */
#ifdef LUT3D_ASM
typedef struct {
    const unsigned *u, *v;              /* row pair, first group of the segment */
    unsigned *p;                        /* P word of block 0 */
    int nb;
    const unsigned short *lut;
    const unsigned *gt;                 /* guard thresholds (lut3d_process) */
} lut3d_ge_t;

/* E words (LUT3D_GATHER) of block j of a GBRG word segment */
static void lut3d_block_gbrg(const unsigned *u, const unsigned *v, int j, unsigned *e)
{
    const unsigned *a = u + 3 * (j >> 2), *c = v + 3 * (j >> 2);
    int g1, b, r, g2;
    switch (j & 3) {
    case 0:  g1 = LUT3D_P0(a[0]);       b = LUT3D_P1(a[0]);       r = LUT3D_P0(c[0]);       g2 = LUT3D_P1(c[0]);       break;
    case 1:  g1 = LUT3D_P2(a[0], a[1]); b = LUT3D_P3(a[1]);       r = LUT3D_P2(c[0], c[1]); g2 = LUT3D_P3(c[1]);       break;
    case 2:  g1 = LUT3D_P4(a[1]);       b = LUT3D_P5(a[1], a[2]); r = LUT3D_P4(c[1]);       g2 = LUT3D_P5(c[1], c[2]); break;
    default: g1 = LUT3D_P6(a[2]);       b = LUT3D_P7(a[2]);       r = LUT3D_P6(c[2]);       g2 = LUT3D_P7(c[2]);       break;
    }
    LUT3D_GATHER(GBRG, g1, b, r, g2, e);
}

/* the block whose P word is at p: lut3d_est_one with its neighbours read
   from the RAW (mirrored at the row ends); P to *p, Q to *q */
static __attribute__((used, noinline)) void lut3d_ge_rare(const lut3d_ge_t *g, unsigned *p, unsigned *q)
{
    unsigned e[6];
    int j = (int)(p - g->p), nb = g->nb;
    lut3d_block_gbrg(g->u, g->v, j > 0 ? j - 1 : (nb > 1 ? 1 : 0), e);
    lut3d_block_gbrg(g->u, g->v, j, e + 2);
    lut3d_block_gbrg(g->u, g->v, j + 1 < nb ? j + 1 : (nb > 1 ? nb - 2 : 0), e + 4);
    *q = lut3d_est_rare(g->lut, e + 2, p);
}

/* ARMv5TE, bit-exact with gather + lut3d_est_blocks (armcheck). 4 blocks
   (3 words per row) per loop. Per block: the photosites G1 B / R G2 (r10,
   r11, r12, lr); then a quick guard test against the left block: |c - l|
   <= t for each channel, t = max(T0 + c/4, the noise threshold of the
   shot) from the tables at r5 (c in steps of 16, rounded down). If it
   holds, lut3d_robust changes nothing (c cannot stick out of both
   neighbours by more than t), so the plain result is exact; any zero
   photosite (R, B: also 1..15, threshold 0), or a zero channel of the left
   block, goes to the rare path.
   G first, then R and B at once in a packed word with 0x8000 per field;
   then the shapers (R and B entries carry + LUT3D_BIAS, so
   P = (xR << 16 | xB) - (xG << 16 | xG)) and the Q word (the fade level of
   max(G1, G2, R, B) only in the fade copy of the loop). The colour of a
   block (C = R << 16 | B, and the G mean) stays in registers as the next
   block's left colour (L, LG); the register pairs swap every block. */
#if LUT3D_OUTLIER_T0 != 24 || LUT3D_OUTLIER_SHIFT != 2
#error "lut3d_ge_gbrg_arm assumes LUT3D_OUTLIER_T0 24 and LUT3D_OUTLIER_SHIFT 2"
#endif
void lut3d_ge_gbrg_arm(const lut3d_ge_t *g, unsigned *q, int fade);
__asm__(
"   .pushsection .text\n"
"   .align  2\n"
"   .global lut3d_ge_gbrg_arm\n"
"   .type   lut3d_ge_gbrg_arm, %function\n"
/* photosites of block k of the group (r0 = u, r1 = v words), words via C, G */
"   .macro  LUT3D_GE_PX k, C, G\n"
"   .if \\k == 0\n"
"   ldr     \\C, [r0]\n"
"   ldr     \\G, [r1]\n"
"   mov     r10, \\C, lsl #16\n"
"   mov     r10, r10, lsr #20\n"
"   mov     r11, \\C, lsl #28\n"
"   mov     r11, r11, lsr #20\n"
"   orr     r11, r11, \\C, lsr #24\n"
"   mov     r12, \\G, lsl #16\n"
"   mov     r12, r12, lsr #20\n"
"   mov     lr, \\G, lsl #28\n"
"   mov     lr, lr, lsr #20\n"
"   orr     lr, lr, \\G, lsr #24\n"
"   .elseif \\k == 1\n"
"   ldr     \\C, [r0]\n"
"   ldr     \\G, [r0, #4]\n"
"   mov     r10, \\C, lsr #12\n"
"   and     r10, r10, #0xFF0\n"
"   mov     r11, \\G, lsl #16\n"
"   orr     r10, r10, r11, lsr #28\n"
"   mov     r11, \\G, lsl #20\n"
"   mov     r11, r11, lsr #20\n"
"   ldr     \\C, [r1]\n"
"   ldr     \\G, [r1, #4]\n"
"   mov     r12, \\C, lsr #12\n"
"   and     r12, r12, #0xFF0\n"
"   mov     lr, \\G, lsl #16\n"
"   orr     r12, r12, lr, lsr #28\n"
"   mov     lr, \\G, lsl #20\n"
"   mov     lr, lr, lsr #20\n"
"   .elseif \\k == 2\n"
"   ldr     \\C, [r0, #4]\n"
"   ldr     \\G, [r0, #8]\n"
"   mov     r10, \\C, lsr #20\n"
"   and     r11, \\C, #0xF0000\n"
"   and     \\C, \\G, #0xFF00\n"
"   orr     r11, r11, \\C\n"
"   mov     r11, r11, lsr #8\n"
"   ldr     \\C, [r1, #4]\n"
"   ldr     \\G, [r1, #8]\n"
"   mov     r12, \\C, lsr #20\n"
"   and     lr, \\C, #0xF0000\n"
"   and     \\C, \\G, #0xFF00\n"
"   orr     lr, lr, \\C\n"
"   mov     lr, lr, lsr #8\n"
"   .else\n"
"   ldr     \\C, [r0, #8]\n"
"   ldr     \\G, [r1, #8]\n"
"   and     r10, \\C, #0xFF\n"
"   mov     r10, r10, lsl #4\n"
"   orr     r10, r10, \\C, lsr #28\n"
"   mov     r11, \\C, lsl #4\n"
"   mov     r11, r11, lsr #20\n"
"   and     r12, \\G, #0xFF\n"
"   mov     r12, r12, lsl #4\n"
"   orr     r12, r12, \\G, lsr #28\n"
"   mov     lr, \\G, lsl #4\n"
"   mov     lr, lr, lsr #20\n"
"   .endif\n"
"   .endm\n"
/* one block: L, LG = left colour in, C, G = this block's colour out */
"   .macro  LUT3D_GE_BLK k, L, C, LG, G, fade\n"
"   LUT3D_GE_PX \\k, \\C, \\G\n"
"   cmp     r10, #0\n"
"   cmpne   lr, #0\n"
"   beq     .Lge_rz\\k\\fade\n"          /* a zeroed G (R, B: threshold 0) */
"   add     \\G, r10, lr\n"
"   mov     \\G, \\G, lsr #1\n"          /* G mean */
"   .if \\fade\n"
"   cmp     r10, lr\n"
"   movlt   r10, lr\n"
"   cmp     r10, r12\n"
"   movlt   r10, r12\n"
"   cmp     r10, r11\n"
"   movlt   r10, r11\n"                 /* highest photosite */
"   .endif\n"
"   mov     \\C, \\G, lsr #4\n"
"   add     \\C, \\C, #256\n"
"   ldr     \\C, [r5, \\C, lsl #2]\n"     /* threshold t of G */
"   sub     \\LG, \\G, \\LG\n"
"   add     \\LG, \\LG, \\C\n"
"   cmp     \\LG, \\C, lsl #1\n"
"   bhi     .Lge_rare\\k\\fade\n"        /* |g - lg| > t */
"   mov     \\LG, r12, lsr #4\n"
"   ldr     \\LG, [r5, \\LG, lsl #2]\n"   /* 0x8000 + t of R */
"   mov     lr, r11, lsr #4\n"
"   ldr     lr, [r5, lr, lsl #2]\n"       /* 0x8000 + t of B */
"   orr     \\C, r11, r12, lsl #16\n"
"   sub     \\L, \\C, \\L\n"              /* c - l per field */
"   add     \\LG, lr, \\LG, lsl #16\n"    /* w */
"   add     \\L, \\LG, \\L\n"             /* w + (c - l) */
"   rsb     \\LG, \\L, \\LG, lsl #1\n"    /* w - (c - l) */
"   and     \\L, \\L, \\LG\n"
"   ands    \\L, \\L, \\L, lsl #16\n"     /* N = all four >= 0x8000 */
"   bpl     .Lge_rare\\k\\fade\n"
"   .if \\fade\n"
"   bic     r10, r10, #1\n"
"   add     r10, r10, #4096\n"
"   ldrh    r10, [r4, r10]\n"           /* G shaper entry of the highest photosite: fade level */
"   .endif\n"
"   bic     \\L, r12, #1\n"
"   ldrh    r12, [r4, \\L]\n"            /* xR + BIAS */
"   bic     \\L, r11, #1\n"
"   add     \\L, \\L, #8192\n"
"   ldrh    r11, [r4, \\L]\n"            /* xB + BIAS */
"   bic     \\L, \\G, #1\n"
"   add     \\L, \\L, #4096\n"
"   ldrh    \\LG, [r4, \\L]\n"           /* G entry */
"   orr     r12, r11, r12, lsl #16\n"
"   .if \\fade\n"
"   and     r10, r10, #0xF800\n"
"   bic     \\LG, \\LG, #0xF800\n"       /* xG */
"   orr     r10, r10, \\LG\n"            /* Q */
"   sub     r12, r12, \\LG\n"
"   sub     r12, r12, \\LG, lsl #16\n"   /* P */
"   str     r12, [r2], #4\n"
"   str     r10, [r3], #8\n"
"   .else\n"
"   sub     r12, r12, \\LG\n"            /* no fade bits: entry = xG = Q */
"   sub     r12, r12, \\LG, lsl #16\n"
"   str     r12, [r2], #4\n"
"   str     \\LG, [r3], #8\n"
"   .endif\n"
".Lge_next\\k\\fade:\n"
"   .endm\n"
/* rare path of block k: the colour for the next block, then lut3d_ge_rare.
   From the G zero test (.Lge_rz) G becomes the lut3d_gavg of G1, G2; from
   the guard tests it is already set. A zero channel makes C a value that
   fails the next block's test (its guard would not compare with a zero). */
"   .macro  LUT3D_GE_RARE k, C, G, fade\n"
".Lge_rz\\k\\fade:\n"
"   cmp     r10, #0\n"
"   cmpne   lr, #0\n"
"   addne   \\G, r10, lr\n"
"   movne   \\G, \\G, lsr #1\n"
"   orreq   \\G, r10, lr\n"
".Lge_rare\\k\\fade:\n"
"   orr     \\C, r11, r12, lsl #16\n"
"   cmp     r11, #0\n"
"   cmpne   r12, #0\n"
"   cmpne   \\G, #0\n"
"   moveq   \\C, #0x80000000\n"
"   orreq   \\C, \\C, #0x8000\n"
"   push    {r0-r3}\n"
"   ldr     r0, [sp, #20]\n"            /* g */
"   mov     r1, r2\n"
"   mov     r2, r3\n"
"   bl      lut3d_ge_rare\n"
"   pop     {r0-r3}\n"
"   add     r2, r2, #4\n"
"   add     r3, r3, #8\n"
"   b       .Lge_next\\k\\fade\n"
"   .endm\n"
"   .macro  LUT3D_GE_LOOP fade\n"
".Lge_loop\\fade:\n"
"   LUT3D_GE_BLK 0, r6, r8, r7, r9, \\fade\n"
"   LUT3D_GE_BLK 1, r8, r6, r9, r7, \\fade\n"
"   LUT3D_GE_BLK 2, r6, r8, r7, r9, \\fade\n"
"   LUT3D_GE_BLK 3, r8, r6, r9, r7, \\fade\n"
"   ldr     r10, [sp]\n"                /* end of u */
"   add     r0, r0, #12\n"
"   add     r1, r1, #12\n"
"   cmp     r0, r10\n"
"   bne     .Lge_loop\\fade\n"
"   b       .Lge_done\n"
"   LUT3D_GE_RARE 0, r8, r9, \\fade\n"
"   LUT3D_GE_RARE 1, r6, r7, \\fade\n"
"   LUT3D_GE_RARE 2, r8, r9, \\fade\n"
"   LUT3D_GE_RARE 3, r6, r7, \\fade\n"
"   .endm\n"
"lut3d_ge_gbrg_arm:\n"
"   push    {r4-r11, lr}\n"
"   sub     sp, sp, #8\n"               /* [sp] end of u, [sp+4] g */
"   str     r0, [sp, #4]\n"
"   mov     r3, r1\n"                   /* Q */
"   mov     r12, r2\n"                  /* fade */
"   ldr     r4, [r0, #16]\n"            /* lut */
"   ldr     r5, [r0, #20]\n"            /* guard thresholds */
"   ldr     r6, [r0, #12]\n"            /* nb */
"   ldr     r2, [r0, #8]\n"             /* P */
"   ldr     r1, [r0, #4]\n"             /* v */
"   ldr     r0, [r0]\n"                 /* u */
"   cmp     r6, #0\n"
"   ble     .Lge_done\n"
"   mov     r6, r6, lsr #2\n"
"   add     r6, r6, r6, lsl #1\n"
"   add     r6, r0, r6, lsl #2\n"
"   str     r6, [sp]\n"
"   mov     r6, #0x80000000\n"
"   orr     r6, r6, #0x8000\n"          /* left of block 0: fails the test */
"   mov     r7, #0\n"
"   cmp     r12, #0\n"
"   bne     .Lge_loop1\n"
"   LUT3D_GE_LOOP 0\n"
"   LUT3D_GE_LOOP 1\n"
".Lge_done:\n"
"   add     sp, sp, #8\n"
"   pop     {r4-r11, pc}\n"
"   .size   lut3d_ge_gbrg_arm, .-lut3d_ge_gbrg_arm\n"
"   .purgem LUT3D_GE_LOOP\n"
"   .purgem LUT3D_GE_RARE\n"
"   .purgem LUT3D_GE_BLK\n"
"   .purgem LUT3D_GE_PX\n"
"   .popsection\n"
);
#endif

/* --- generic byte-wise path (any alignment / CFA), same results --- */

static void lut3d_get_block(const unsigned char *r0, const unsigned char *r1, int x, int px[4])
{
    int a[4], c[4], o = x & 3;          /* x even: o = 0 or 2 */
    lut3d_unpack4(r0 + (x >> 2) * 6, a);
    lut3d_unpack4(r1 + (x >> 2) * 6, c);
    px[0] = a[o]; px[1] = a[o + 1]; px[2] = c[o]; px[3] = c[o + 1];
}

/* Scene light from the RAW, for version 3 files: the mean colour of the
   brightest 30% (by G) of a sample of blocks (every LUT3D_LIGHT_STEP / 2th
   block in x and y), leaving out blocks with a clipped, defect (zero) or
   black photosite. Given as the WB that makes it grey (R/G, B/G * 1000), so
   it compares with anchors and WB values. Returns 1, or 0 (light unknown)
   if fewer than 64 blocks qualify. rawio.light_wb (tools/lut3d/canon) does
   exactly the same in Python: keep them together. */
#define LUT3D_LIGHT_STEP    16
static int lut3d_light_wb(const lut3d_job_t *j, int black, int white, int *r_x1000, int *b_x1000)
{
    unsigned hist[64], sr = 0, sg = 0, sb = 0;
    int pass, x, y, k, px[4], v[3], n = 0, thr = 0, acc, rng = white - black, inv;
    int hi = black + (((white - black) * 15) >> 4);

    *r_x1000 = *b_x1000 = 0;
    if (rng < 64)
        return 0;
    inv = (64 << 16) / rng;                     /* bin = g * 64 / rng, no division per block */
    for (k = 0; k < 64; k++)
        hist[k] = 0;
    for (pass = 0; pass < 2; pass++) {
        for (y = j->y1; y + 1 < j->y2; y += LUT3D_LIGHT_STEP) {
            const unsigned char *r0 = j->raw + y * j->rowlen, *r1 = r0 + j->rowlen;
            for (x = j->x1; x + 1 < j->x2; x += LUT3D_LIGHT_STEP) {
                int g = 0, bad = 0, bin;
                lut3d_get_block(r0, r1, x, px);
                for (k = 0; k < 4; k++) {
                    if (px[k] == 0 || px[k] >= hi)
                        bad = 1;
                    if (j->cfa[k] == 1) g += px[k];
                    else v[j->cfa[k]] = px[k] - black;
                }
                g = (g >> 1) - black;
                if (bad || g < 16 || v[0] <= 0 || v[2] <= 0)
                    continue;
                bin = (g * inv) >> 16;
                if (bin > 63) bin = 63;
                if (pass == 0) {
                    hist[bin]++;
                    n++;
                } else if (bin >= thr) {
                    sr += v[0]; sg += g; sb += v[2];
                }
            }
        }
        if (pass == 0) {
            if (n < 64)
                return 0;
            for (thr = 63, acc = hist[63]; thr > 0 && acc * 10 < n * 3; )
                acc += hist[--thr];
        }
    }
    while (sg >= (1u << 22) || sr >= (1u << 22) || sb >= (1u << 22)) {     /* * 1000 fits in 32 bits */
        sr >>= 1; sg >>= 1; sb >>= 1;
    }
    if (!sr || !sb)
        return 0;
    *r_x1000 = (int)((sg * 1000 + sr / 2) / sr);
    *b_x1000 = (int)((sg * 1000 + sb / 2) / sb);
    return 1;
}

static void lut3d_put_block(unsigned char *r0, unsigned char *r1, int x, const int px[4])
{
    int a[4], c[4], o = x & 3;
    lut3d_unpack4(r0 + (x >> 2) * 6, a);
    lut3d_unpack4(r1 + (x >> 2) * 6, c);
    a[o] = px[0]; a[o + 1] = px[1]; c[o] = px[2]; c[o + 1] = px[3];
    lut3d_pack4(r0 + (x >> 2) * 6, a);
    lut3d_pack4(r1 + (x >> 2) * 6, c);
}

/* pass 1a, generic: one row pair, `nb` blocks starting at x1 */
static void lut3d_gather_slow(const unsigned char *r0, const unsigned char *r1, int x1, int nb,
                              const int idx[4], unsigned *e)
{
    int k, px[4];
    for (k = 0; k < nb; k++, e += 2) {
        lut3d_get_block(r0, r1, x1 + 2 * k, px);
        LUT3D_GATHER(SLOW, px[idx[0]], px[idx[1]], px[idx[2]], px[idx[3]], e);
    }
}

/* pass 2b, generic: one row pair */
static void lut3d_apply_row_slow(unsigned char *r0, unsigned char *r1, int x1, int nb, const int idx[4],
                                 const unsigned *dw)
{
    int k, px[4], dr, dg, db;

    for (k = 0; k < nb; k++, dw += 2) {
        int x = x1 + 2 * k;
        dr = (int)dw[0] >> 16;
        db = (int)(dw[0] << 16) >> 16;
        dg = (int)dw[1];
        lut3d_get_block(r0, r1, x, px);
        px[idx[0]] = lut3d_add(px[idx[0]], dr);
        px[idx[1]] = lut3d_add(px[idx[1]], dg);
        px[idx[2]] = lut3d_add(px[idx[2]], dg);
        px[idx[3]] = lut3d_add(px[idx[3]], db);
        lut3d_put_block(r0, r1, x, px);
    }
}

/* processed area: 4-pixel (6 byte) groups, whole row pairs */
static void lut3d_area(const lut3d_job_t *j, int *x1, int *nb, int *y1, int *nrows)
{
    int x2 = j->x2 & ~3;
    *x1 = (j->x1 + 3) & ~3;
    *nb = x2 > *x1 ? (x2 - *x1) / 2 : 0;
    *y1 = (j->y1 + 1) & ~1;
    *nrows = j->y2 - 1 > *y1 ? (j->y2 - *y1) / 2 : 0;
}

/* Bytes of work buffer (job->work) lut3d_process needs: the K words
   (16 cells x LUT3D_K_WORDS), the guard thresholds of the ARM loop
   (LUT3D_GT_WORDS), P words of three block rows (with a mirrored word at
   each end), and for two block rows two words per block (plus a mirrored
   block at each end): the gathered colours, then the Q words, then the
   deltas. */
#define LUT3D_GT_WORDS  512
#define LUT3D_W_HEAD    (16 * LUT3D_K_WORDS + LUT3D_GT_WORDS)
static int lut3d_work_size(const lut3d_job_t *j)
{
    int x1, nb, y1, nrows;
    lut3d_area(j, &x1, &nb, &y1, &nrows);
    return (LUT3D_W_HEAD + 3 * (nb + 2) + 4 * (nb + 2)) * (int)sizeof(unsigned);
}

/* Apply the LUT to the whole area. Returns the number of 2x2 blocks processed,
   -1 if the CFA pattern is unusable, -2 without a work buffer. */
static int lut3d_process(const lut3d_job_t *j)
{
    const unsigned short *lut = j->lut;
    int x1, nb, y1, nrows, r, k, fast, fade = 0;
    int idx[4] = {-1, -1, -1, -1};      /* R, G1, G2, B */
    lut3d_gather_fn gather = 0;
    lut3d_apply_fn apply = 0;
    unsigned *w = j->work, *K, *pp, *pc, *pn, *tmp, *cw[2];

    for (k = 0; k < 4; k++) {
        if (j->cfa[k] == 0) idx[0] = k;
        else if (j->cfa[k] == 2) idx[3] = k;
        else if (idx[1] < 0) idx[1] = k;
        else idx[2] = k;
    }
    if (idx[0] < 0 || idx[1] < 0 || idx[2] < 0 || idx[3] < 0)
        return -1;
    if (!w)
        return -2;
    lut3d_area(j, &x1, &nb, &y1, &nrows);
    if (nb <= 0 || nrows <= 0)
        return 0;

    if      (idx[0] == 0 && idx[3] == 3) { gather = lut3d_gather_rggb; apply = lut3d_apply_rggb; }
    else if (idx[0] == 1 && idx[3] == 2) { gather = lut3d_gather_grbg; apply = lut3d_apply_grbg; }
#ifdef LUT3D_ASM
    else if (idx[0] == 2 && idx[3] == 1) { gather = lut3d_gather_gbrg; apply = lut3d_apply_gbrg_arm; }
#else
    else if (idx[0] == 2 && idx[3] == 1) { gather = lut3d_gather_gbrg; apply = lut3d_apply_gbrg; }
#endif
    else if (idx[0] == 3 && idx[3] == 0) { gather = lut3d_gather_bggr; apply = lut3d_apply_bggr; }

    /* fast word path: whole row segment in 8-pixel (12 byte) word-aligned
       groups; anything else (other cameras) uses the generic path */
    fast = gather && !j->force_slow
        && !(((__SIZE_TYPE__)j->raw | (unsigned)j->rowlen) & 3)
        && !(x1 & 7) && !(nb & 3);

    /* K: test constants per grid cell of xG (see LUT3D_B15), from the
       thresholds of lut3d_set_noise; lines use t * 181 / 256 */
    K = w;
    for (k = 0; k < 16; k++) {
        unsigned tr = lut[LUT3D_RT_CHROMA + k], tb = lut[LUT3D_RT_CHROMA + 16 + k];
        unsigned tr2 = (tr * 181) >> 8, tb2 = (tb * 181) >> 8;
        unsigned *kk = K + LUT3D_K_WORDS * k;
        kk[0] = ((32768 + tr) << 16) | (32768 + tb);
        kk[3] = ((32767 - tr) << 16) | (32767 - tb);
        kk[1] = kk[3] - kk[0];
#ifdef LUT3D_ASM
        kk[2] = (unsigned)(__SIZE_TYPE__)(lut + 3 * LUT3D_RT_SHAPER_LEN + k * LUT3D_SG);
#else
        kk[2] = 0;
#endif
        kk[4] = ((32768 + tr2) << 16) | (32768 + tb2);
        kk[5] = ((32767 - tr2) << 16) | (32767 - tb2);
        kk[6] = kk[7] = 0;
    }
    /* any highlight fade in the G shaper? (none with LUT3D_FLAG_NO_FADE) */
    for (k = 0; k < LUT3D_RT_SHAPER_LEN; k++)
        fade |= lut[LUT3D_RT_SHAPER_LEN + k] >> 11;
#ifdef LUT3D_ASM
    /* guard thresholds of lut3d_ge_gbrg_arm for c = 16 k .. 16 k + 15: the
       smallest t of lut3d_check there, 0x8000 + t for R and B, t for G.
       R and B entry 0 is 0: the test fails, so a zero R or B (or one below
       16) takes the rare path. */
    for (k = 0; k < 256; k++) {
        unsigned t = LUT3D_OUTLIER_T0 + ((16 * k) >> LUT3D_OUTLIER_SHIFT), tn = lut[LUT3D_RT_NOISE + (k >> 4)];
        unsigned tg = (tn * 181) >> 8;
        w[16 * LUT3D_K_WORDS + k] = k ? 0x8000 + (tn > t ? tn : t) : 0;
        w[16 * LUT3D_K_WORDS + 256 + k] = tg > t ? tg : t;
    }
#endif
    /* P rows of block rows r-1, r, r+1 (a ring of 3; index -1 and nb are
       the mirror words); per block row two words per block (a ring of 2,
       blocks -1 and nb for the mirrored colours): gathered colours, then
       the Q words, then the deltas */
    pp = w + LUT3D_W_HEAD + 1; pc = pp + (nb + 2); pn = pc + (nb + 2);
    cw[0] = w + LUT3D_W_HEAD + 3 * (nb + 2) + 2;
    cw[1] = cw[0] + 2 * (nb + 2);

    for (r = -1; r < nrows; r++) {
        /* pass 1 of the next row pair, which is still unchanged */
        if (r + 1 < nrows) {
            const unsigned char *r0 = j->raw + (y1 + 2 * (r + 1)) * j->rowlen;
            unsigned *e = cw[(r + 1) & 1];
            int lm = nb > 1 ? 2 : 0, rm = nb > 1 ? 2 * (nb - 2) : 0;   /* mirrored blocks 1 and nb-2 */
#ifdef LUT3D_ASM
            if (fast && gather == lut3d_gather_gbrg) {
                lut3d_ge_t g;
                g.u = (const unsigned *)(r0 + (x1 / 4) * 6);
                g.v = (const unsigned *)(r0 + j->rowlen + (x1 / 4) * 6);
                g.p = pn; g.nb = nb; g.lut = lut; g.gt = w + 16 * LUT3D_K_WORDS;
                LUT3D_PT(0, lut3d_ge_gbrg_arm(&g, e + 1, fade));
            } else
#endif
            {
                if (fast)
                    LUT3D_PT(0, gather((const unsigned *)(r0 + (x1 / 4) * 6), (const unsigned *)(r0 + j->rowlen + (x1 / 4) * 6),
                                       nb / 4, e));
                else
                    LUT3D_PT(0, lut3d_gather_slow(r0, r0 + j->rowlen, x1, nb, idx, e));
                e[-2] = e[lm]; e[-1] = e[lm + 1];
                e[2 * nb] = e[rm]; e[2 * nb + 1] = e[rm + 1];
                LUT3D_PT(1, lut3d_est_blocks(e, nb, lut, pn));
            }
            pn[-1] = pn[nb > 1 ? 1 : 0];                        /* mirror */
            pn[nb] = pn[nb > 1 ? nb - 2 : 0];
        }
        /* pass 2 of this row pair, rows above and below mirrored at the ends */
        if (r >= 0) {
            unsigned char *r0 = j->raw + (y1 + 2 * r) * j->rowlen;
            const unsigned *t = r > 0 ? pp : r + 1 < nrows ? pn : pc;
            const unsigned *b = r + 1 < nrows ? pn : r > 0 ? pp : pc;
#ifdef LUT3D_ASM
            LUT3D_PT(2, lut3d_chroma_row_arm(t, pc, b, cw[r & 1], K, nb, fade));
#else
            LUT3D_PT(2, lut3d_chroma_row(t, pc, b, cw[r & 1], K, lut, nb));
            (void)fade;
#endif
            if (fast)
                LUT3D_PT(3, apply((unsigned *)(r0 + (x1 / 4) * 6), (unsigned *)(r0 + j->rowlen + (x1 / 4) * 6), nb / 4,
                                  cw[r & 1]));
            else
                LUT3D_PT(3, lut3d_apply_row_slow(r0, r0 + j->rowlen, x1, nb, idx, cw[r & 1]));
        }
        tmp = pp; pp = pc; pc = pn; pn = tmp;
    }
    return nb * nrows;
}

#endif
