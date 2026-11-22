/*
 * lut3d.c - CHDK module: apply a 3D LUT (.L3D, made from a .cube with
 * tools/lut3d/cube2l3d.py) to the RAW buffer before the camera makes the JPEG.
 *
 * Called from raw_process() after CHDK has saved its DNG/CRW, so those keep
 * the plain RAW (a camera's own CR2, on other models, would get the look).
 * Live view is not affected. Algorithm and file format: lut3d_core.h.
 */
#include "camera_info.h"
#include "conf.h"
#include "raw.h"
#include "cachebit.h"
#include "cache.h"
#include "console.h"
#include "clock.h"
#include "properties.h"
#include "shooting.h"
#include "semaphore.h"

#include "lut3d.h"
#include "lut3d_core.h"
#include "module_def.h"


static unsigned short *lut_data = NULL;     // file payload: shaper + delta cube
static unsigned short *lut_rt = NULL;       // runtime tables (lut3d_build_runtime)
static int lut_file_black, lut_ref_r, lut_ref_b, lut_flags;    // from the file header
static int lut_rt_black = -1, lut_rt_white, lut_rt_sr, lut_rt_sb;   // what lut_rt is built for
static char lut_loaded_name[CONF_STR_LEN];
// version 3 files: cubes per scene light and WB setting, read from the file
// when a shot asks for others; lut_data holds the shaper and the blended cube
static int lut_tables, lut_def, lut_cube_i = -1, lut_cube_t;
static int lut_seek_ok;                     // fseek reaches the right bytes in this file (checked at load)
static char lut_pending[CONF_STR_LEN];      // file chosen while a shot ran: taken at the next shot
static unsigned char lut_anchors[LUT3D_ANCHOR_BYTES * LUT3D_MAX_TABLES];
static int lut_light_r, lut_light_b;                // scene light of the last shot (version 3)

// lut_apply runs for seconds in the capture task, menu changes run in the GUI
// task. A binary semaphore makes them exclusive: the menu only tries briefly
// and, if a shot holds it, marks a reload done at the start of the next
// lut_apply; a shot waits for a menu change to finish. While a shot runs the
// module must not be unloaded (lut_busy).
#define LUT_GUI_WAIT 10                     // ms the menu waits for the tables
#define LUT_SHOT_WAIT 3000                  // ms a shot waits for a menu change
static int lut_sem = -1;
static volatile int lut_busy;
static volatile int lut_reload;

static int lut_lock(int timeout)
{
    return lut_sem >= 0 && TakeSemaphore(lut_sem, timeout) == 0;
}

static void lut_unlock(void)
{
    GiveSemaphore(lut_sem);
}

static void lut_free(void)
{
    if (lut_data) free(lut_data);
    if (lut_rt) free(lut_rt);
    lut_data = NULL;
    lut_rt = NULL;
    lut_rt_black = -1;
    lut_cube_i = -1;
    lut_loaded_name[0] = 0;
}

static void lut_msg(const char *s)
{
    console_add_line(s);
}

// Load conf.lut3d_file unless it is loaded already. Returns 1 on success.
static int lut_load(void)
{
    unsigned char hdr[LUT3D_HEADER_SIZE];
    FILE *fd;
    int ok;

    if (!conf.lut3d_file[0]) {
        lut_free();
        lut_msg("LUT: no file selected");
        return 0;
    }
    if (lut_data && strcmp(lut_loaded_name, conf.lut3d_file) == 0)
        return 1;

    lut_free();

    fd = fopen(conf.lut3d_file, "rb");
    if (!fd) {
        lut_msg("LUT: cannot open file");
        return 0;
    }
    ok = 0;
    if (fread(hdr, 1, LUT3D_HEADER_SIZE, fd) == LUT3D_HEADER_SIZE)
        ok = lut3d_parse_header(hdr);
    if (ok <= 0) {
        fclose(fd);
        lut_msg(ok < 0 ? "LUT: old .L3D, convert again" : "LUT: bad .L3D file");
        return 0;
    }
    lut_tables = lut3d_header_tables(hdr);
    lut_def = lut3d_header_default(hdr);
    if (lut_tables > 1 && (fread(lut_anchors, 1, LUT3D_ANCHOR_BYTES * lut_tables, fd) != LUT3D_ANCHOR_BYTES * lut_tables
                           || !lut3d_anchors_ok(lut_anchors, lut_tables))) {
        fclose(fd);
        lut_msg("LUT: bad .L3D file");
        return 0;
    }
    lut_data = malloc(LUT3D_DATA_SIZE);
    lut_rt = malloc(LUT3D_RT_SIZE);
    if (!lut_data || !lut_rt) {
        fclose(fd);
        lut_free();
        lut_msg("LUT: out of memory");
        return 0;
    }
    // version 2: shaper and cube; version 3: the shaper, cubes come later
    if (lut_tables > 1)
        ok = fread(lut_data, 1, 2 * LUT3D_SHAPER_LEN, fd) == 2 * LUT3D_SHAPER_LEN;
    else
        ok = fread(lut_data, 1, LUT3D_DATA_SIZE, fd) == LUT3D_DATA_SIZE;
    // version 3 reads its cubes with fseek (SEEK_SET, as dng.c and raw_merge.c), if it lands on the
    // right bytes on this firmware: checked against the end of the shaper just read; else lut_select_cube
    // reads its way up to a cube
    lut_seek_ok = 0;
    if (ok && lut_tables > 1) {
        unsigned char tail[64];
        long at = lut3d_shaper_offset(lut_tables) + 2L * LUT3D_SHAPER_LEN - (long)sizeof(tail);
        lut_seek_ok = fseek(fd, at, SEEK_SET) == 0 && fread(tail, 1, sizeof(tail), fd) == sizeof(tail)
                      && memcmp(tail, (unsigned char *)lut_data + 2 * LUT3D_SHAPER_LEN - sizeof(tail), sizeof(tail)) == 0;
    }
    fclose(fd);
    if (!ok || !lut3d_payload_ok(lut_data)) {
        lut_free();
        lut_msg(ok ? "LUT: bad .L3D file" : "LUT: file truncated");
        return 0;
    }

    lut_file_black = lut3d_header_black(hdr);
    lut_ref_r = lut3d_header_wb_r(hdr);
    lut_ref_b = lut3d_header_wb_b(hdr);
    lut_flags = lut3d_header_flags(hdr);
    lut_rt_black = -1;                              // runtime tables not built yet
    lut_cube_i = -1;                                // version 3: no cube read yet

    strncpy(lut_loaded_name, conf.lut3d_file, CONF_STR_LEN - 1);
    lut_loaded_name[CONF_STR_LEN - 1] = 0;
    return 1;
}

// The shot's WB setting as a file set (LUT3D_SET_*), from PROPCASE_WB_MODE per
// property set (include/propset*.h), read here so the core needs no new
// camera_info field. Property sets 1-6: 0 Auto, 1 Daylight, 2 Cloudy,
// 3 Tungsten, 4 Fluorescent; later sets add Shade at 2 and shift the rest.
static int lut_wb_set(void)
{
    static const short prop[] = {0, 5, 268, 270, 272, 272, 271, 279, 276, 279, 281, 283, 284, 282};
    static const unsigned char old_sets[] = {LUT3D_SET_AUTO, LUT3D_SET_DAYLIGHT, LUT3D_SET_CLOUDY,
                                             LUT3D_SET_TUNGSTEN, LUT3D_SET_FLUOR};
    static const unsigned char new_sets[] = {LUT3D_SET_AUTO, LUT3D_SET_DAYLIGHT, LUT3D_SET_DAYLIGHT,
                                             LUT3D_SET_CLOUDY, LUT3D_SET_TUNGSTEN, LUT3D_SET_FLUOR};
    short mode = -1;
    int ps = camera_info.props.propset;
    if (ps <= 0 || ps >= (int)(sizeof(prop) / sizeof(prop[0])))
        return LUT3D_SET_DAYLIGHT;
    get_property_case(prop[ps], &mode, sizeof(mode));
    if (ps <= 6)
        return mode >= 0 && mode < (int)sizeof(old_sets) ? old_sets[mode] : LUT3D_SET_DAYLIGHT;
    return mode >= 0 && mode < (int)sizeof(new_sets) ? new_sets[mode] : LUT3D_SET_DAYLIGHT;
}

// Version 3 files: put the cube for this scene light and WB setting into
// lut_data (read from the file, two cubes blended), unless it is there
// already. Returns 1 on success.
#define LUT_CHUNK 1024                              // values per read of a blended cube
static int lut_select_cube(const lut3d_job_t *job)
{
    int i, t, n, m, ok;
    long skip;
    short *cube, *chunk;
    FILE *fd;

    if (lut_tables <= 1)
        return 1;
    lut3d_light_wb(job, camera_sensor.black_level, camera_sensor.white_level, &lut_light_r, &lut_light_b);
    i = lut3d_blend_pos(lut_anchors, lut_tables, lut_wb_set(), lut_def, lut_light_r, lut_light_b, &t);
    if (i == lut_cube_i && t == lut_cube_t)
        return 1;
    cube = (short *)(lut_data + LUT3D_SHAPER_LEN);
    chunk = malloc(2 * LUT_CHUNK);
    fd = chunk ? fopen(lut_loaded_name, "rb") : NULL;
    ok = fd != NULL;
    // go to cube i: fseek where it was checked to work (lut_load), else read up to it
    skip = lut3d_cube_offset(lut_tables, i);
    if (ok && lut_seek_ok && fseek(fd, skip, SEEK_SET) == 0)
        skip = 0;
    for (; ok && skip > 0; skip -= m) {
        m = skip < 2 * LUT_CHUNK ? (int)skip : 2 * LUT_CHUNK;
        ok = fread(chunk, 1, m, fd) == m;
    }
    ok = ok && fread(cube, 1, LUT3D_CUBE_BYTES, fd) == LUT3D_CUBE_BYTES;
    for (n = 0; ok && t && n < LUT3D_CUBE_LEN; n += LUT_CHUNK) {     // cube i + 1 follows: blend it in
        m = LUT3D_CUBE_LEN - n < LUT_CHUNK ? LUT3D_CUBE_LEN - n : LUT_CHUNK;
        ok = fread(chunk, 1, 2 * m, fd) == 2 * m;
        if (ok)
            lut3d_blend_cube(cube + n, chunk, m, t);
    }
    if (fd)
        fclose(fd);
    if (chunk)
        free(chunk);
    lut_rt_black = -1;                              // rebuild the runtime tables
    if (!ok) {
        lut_cube_i = -1;
        lut_msg("LUT: file truncated");
        return 0;
    }
    lut_cube_i = i;
    lut_cube_t = t;
    return 1;
}

// Load the file if enabled, free the memory if not (caller holds the lock).
static void lut_clamp_enable(void)
{
    if (conf.lut3d_enable < 0)
        conf.lut3d_enable = 0;
    else if (conf.lut3d_enable > 1)                 // only Off/On: anything above counts as on
        conf.lut3d_enable = 1;
}

static void lut_apply_mode(void)
{
    lut_clamp_enable();
    if (conf.lut3d_enable)
        lut_load();
    else
        lut_free();
}

void lut_init_mode(void)
{
    lut_clamp_enable();
    if (!lut_lock(LUT_GUI_WAIT)) {                  // a shot is running: reload at the next one
        lut_reload = 1;
        return;
    }
    lut_apply_mode();
    lut_unlock();
}

// Select a file (absolute "A/..." or relative to LUT3D_DIR). Always reloads,
// so a file replaced under the same name is read again. conf.lut3d_file is
// only changed under the lock: while a shot runs (its lut_load reads the name)
// the new name waits in lut_pending for the next shot.
void lut_set_file(const char *s)
{
    char path[CONF_STR_LEN];
    int l;
    if (!s) return;
    if (strncmp(s, "A/", 2) == 0) {
        strncpy(path, s, CONF_STR_LEN - 1);
    } else {
        l = strlen(LUT3D_DIR);
        strcpy(path, LUT3D_DIR);
        path[l] = '/';
        strncpy(&path[l + 1], s, CONF_STR_LEN - l - 2);
    }
    path[CONF_STR_LEN - 1] = 0;
    if (!lut_lock(LUT_GUI_WAIT)) {
        strcpy(lut_pending, path);
        lut_reload = 1;
        return;
    }
    strcpy(conf.lut3d_file, path);
    lut_pending[0] = 0;
    lut_free();
    lut_apply_mode();
    lut_unlock();
}

#ifdef LUT3D_PROFILE
// Profile build: per pass times (lut3d_core.h), plus floors measured on the
// RAW buffer: read every word, read and write it back unchanged, and a CPU
// loop of 10M x (16 add + subs + bne) = 180M instructions. Appended to
// A/LUTPROF.TXT, one line per shot (ms).
int lut3d_prof_clock(void)
{
    return get_tick_count();
}

static void lut_prof_report(unsigned *raw, int words, int total)
{
    volatile unsigned *v = (volatile unsigned *)raw;
    unsigned sum = 0;
    int i, n = 10000000, t, t_rd, t_rw, t_cpu;
    char buf[160];
    FILE *fd;

    t = get_tick_count();
    for (i = 0; i < words; i++)
        sum += v[i];
    t_rd = get_tick_count() - t;
    t = get_tick_count();
    for (i = 0; i < words; i++)
        v[i] = v[i];
    t_rw = get_tick_count() - t;
    t = get_tick_count();
    asm volatile(
        "1: add %1, %1, #1\n add %1, %1, #1\n add %1, %1, #1\n add %1, %1, #1\n"
        "   add %1, %1, #1\n add %1, %1, #1\n add %1, %1, #1\n add %1, %1, #1\n"
        "   add %1, %1, #1\n add %1, %1, #1\n add %1, %1, #1\n add %1, %1, #1\n"
        "   add %1, %1, #1\n add %1, %1, #1\n add %1, %1, #1\n add %1, %1, #1\n"
        "   subs %0, %0, #1\n bne 1b\n" : "+r"(n), "+r"(sum));
    t_cpu = get_tick_count() - t;

    sprintf(buf, "total %d gather %d guard %d chroma %d apply %d | rd %d rw %d cpu180M %d | %u\n",
            total, lut3d_prof[0], lut3d_prof[1], lut3d_prof[2], lut3d_prof[3], t_rd, t_rw, t_cpu, sum & 1);
    fd = fopen("A/LUTPROF.TXT", "a");
    if (fd) {
        fwrite(buf, 1, strlen(buf), fd);
        fclose(fd);
    }
    sprintf(buf, "P %d g%d e%d c%d a%d", total, lut3d_prof[0], lut3d_prof[1], lut3d_prof[2], lut3d_prof[3]);
    lut_msg(buf);
    sprintf(buf, "F rd%d rw%d cpu%d", t_rd, t_rw, t_cpu);
    lut_msg(buf);
    for (i = 0; i < 4; i++)
        lut3d_prof[i] = 0;
}
#endif

static void lut_run(void)
{
    lut3d_job_t job;
    int blocks, wb[3], cam_r = 0, cam_b = 0, s_r, s_b, iso;
#ifdef LUT3D_PROFILE
    int t0;
#endif

    if (camera_sensor.bits_per_pixel != 12) {
        lut_msg("LUT: only 12-bit sensors supported");
        return;
    }
    if (!is_raw_possible())                         // no valid RAW buffer in this mode
        return;
    if (lut_reload) {                               // a menu change came during an earlier shot
        lut_reload = 0;
        if (lut_pending[0]) {
            strcpy(conf.lut3d_file, lut_pending);
            lut_pending[0] = 0;
        }
        lut_free();
    }
    if (!lut_load())
        return;
    if (!lut3d_cfa_from_pattern(camera_sensor.cfa_pattern, job.cfa)) {
        lut_msg("LUT: unsupported CFA pattern");
        return;
    }
    if ((camera_sensor.active_area.x1 & 1) || (camera_sensor.active_area.y1 & 1)) {
        lut_msg("LUT: odd active area origin");
        return;
    }

#ifdef LUT3D_PROFILE
    t0 = get_tick_count();
#endif

    // WB of this shot: G, R, B multipliers (what the DNG module stores as
    // AsShotNeutral), as R/G and B/G * 1000
    wb[0] = wb[1] = wb[2] = 0;
    get_property_case(camera_info.props.wb_adj, wb, sizeof(wb));
    if (wb[0] > 0) {
        cam_r = (wb[1] * 1000 + wb[0] / 2) / wb[0];
        cam_b = (wb[2] * 1000 + wb[0] / 2) / wb[0];
    }
    s_r = lut3d_wb_scale(cam_r, LUT3D_ONE, lut_ref_r);
    s_b = lut3d_wb_scale(cam_b, LUT3D_ONE, lut_ref_b);

    job.lut    = lut_rt;
    job.force_slow = 0;
    job.raw    = (unsigned char *)get_raw_image_addr();     // cached or not, per CHDK setting
    job.rowlen = camera_sensor.raw_rowlen;
    job.x1     = camera_sensor.active_area.x1;
    job.y1     = camera_sensor.active_area.y1;
    job.x2     = camera_sensor.active_area.x2;
    job.y2     = camera_sensor.active_area.y2;
    if (!lut_select_cube(&job))
        return;

    // rebuild the runtime tables when WB, black or white level changed
    if (lut_rt_black != camera_sensor.black_level || lut_rt_white != camera_sensor.white_level
        || lut_rt_sr != s_r || lut_rt_sb != s_b) {
        lut3d_build_runtime(lut_rt, lut_data, lut_file_black, camera_sensor.black_level,
                            camera_sensor.white_level, s_r, s_b);
        if (lut_flags & LUT3D_FLAG_NO_FADE)
            lut3d_no_fade(lut_rt);
        lut_rt_black = camera_sensor.black_level;
        lut_rt_white = camera_sensor.white_level;
        lut_rt_sr = s_r;
        lut_rt_sb = s_b;
    }
    // Guard thresholds for this ISO. Unknown ISO, or RAW develop of a file
    // shot at another ISO: a higher ISO only makes the guard more careful.
    iso = shooting_get_iso_market();
    lut3d_set_noise(lut_rt, iso > 0 ? iso : 400, camera_sensor.black_level);

    job.work   = malloc(lut3d_work_size(&job));             // ~59 KB, only while processing
    if (!job.work) {
        lut_msg("LUT: out of memory");
        return;
    }

    blocks = lut3d_process(&job);
    free(job.work);

#ifdef LUT3D_PROFILE
    lut_prof_report((unsigned *)job.raw, camera_sensor.raw_size / 4, get_tick_count() - t0);
#endif
    // the firmware reads the uncached view
    if (ADR_IS_CACHED(job.raw))
        dcache_clean_all();

    if (blocks <= 0)
        lut_msg("LUT: nothing processed");
    if (cam_r <= 0 || cam_b <= 0 || cam_r > 20000 || cam_b > 20000)
        lut_msg("LUT: camera WB unknown");           // applied without WB adaptation
    else if (s_r <= LUT3D_WB_MIN || s_r >= LUT3D_WB_MAX || s_b <= LUT3D_WB_MIN || s_b >= LUT3D_WB_MAX)
        lut_msg("LUT: WB out of range");            // scale clamped: colours drift
}

void lut_apply(void)
{
    if (!conf.lut3d_enable)
        return;
    lut_busy = 1;                                   // the module stays loaded, also while waiting
    if (lut_lock(LUT_SHOT_WAIT)) {
        if (conf.lut3d_enable)                      // the menu may have switched it off meanwhile
            lut_run();
        lut_unlock();
    } else {
        lut_msg("LUT: busy, shot without look");
    }
    lut_busy = 0;
}

// =========  MODULE INIT =================

/***************** BEGIN OF AUXILARY PART *********************
ATTENTION: DO NOT REMOVE OR CHANGE SIGNATURES IN THIS SECTION
**************************************************************/

int _module_loader( __attribute__ ((unused))unsigned int* chdk_export_list )
{
    lut_sem = CreateBinarySemaphore("Lut3d", 1);
    return lut_sem < 0;                             // non-zero: CHDK reports a loader error
}

int _module_unloader()
{
    lut_free();
    if (lut_sem >= 0)
        DeleteSemaphore(lut_sem);
    lut_sem = -1;
    return 0;
}

int _module_can_unload()
{
    return conf.lut3d_enable == 0 && !lut_busy;
}

/******************** Module Information structure ******************/

liblut3d_sym _liblut3d =
{
    {
         _module_loader, _module_unloader, _module_can_unload, 0, 0
    },

    lut_init_mode,
    lut_apply,
    lut_set_file
};

ModuleInfo _module_info =
{
    MODULEINFO_V1_MAGICNUM,
    sizeof(ModuleInfo),
    LUT3D_VERSION,              // Module version

    ANY_CHDK_BRANCH, 0, OPT_ARCHITECTURE,   // Requirements of CHDK version
    ANY_PLATFORM_ALLOWED,       // Specify platform dependency

    (int32_t)"3D LUT",
    MTYPE_EXTENSION,            // Apply a 3D colour LUT to the RAW before JPEG (12-bit sensors)

    &_liblut3d.base,

    CONF_VERSION,               // CONF version
    ANY_VERSION,                // CAM SCREEN version
    CAM_SENSOR_VERSION,         // CAM SENSOR version
    CAM_INFO_VERSION,           // CAM INFO version (uses cam_uncached_bit)

    0,
};

/*************** END OF AUXILARY PART *******************/
