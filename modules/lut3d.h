#ifndef LUT3D_H
#define LUT3D_H

#include "flt.h"

#define LUT3D_DIR "A/CHDK/LUTS"

// Update when the module interface changes
#define LUT3D_VERSION          {2,0}

typedef struct
{
    base_interface_t    base;

    // load conf.lut3d_file if enabled, free the memory if not
    void (*lut_init_mode)(void);
    // apply the LUT to the RAW buffer (from raw_process)
    void (*lut_apply)(void);
    // select a file (absolute "A/..." or relative to LUT3D_DIR) and reload it
    void (*lut_set_file)(const char *fn);
} liblut3d_sym;

extern liblut3d_sym* liblut3d;

#endif
