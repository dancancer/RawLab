#pragma once

// Minimal host-JNI test stub for <libraw/libraw_types.h> so compileHostCameraJni
// can compile lutools/src/codecs/raw/white_balance.cpp and camera_input_profile.cpp
// without requiring system libraw-dev headers on CI hosts.
struct libraw_iparams_t {
    int colors;
    unsigned dng_version;
};

struct libraw_dng_color_t {
    unsigned short illuminant;
    float calibration[4][4];
    float colormatrix[4][3];
};

struct libraw_dng_levels_t {
    float analogbalance[4];
};

struct libraw_colordata_t {
    libraw_dng_color_t dng_color[2];
    libraw_dng_levels_t dng_levels;
    float cam_mul[4];
    float cam_xyz[4][3];
};

struct libraw_data_t {
    libraw_iparams_t idata;
    libraw_colordata_t color;
};
