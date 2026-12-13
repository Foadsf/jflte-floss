#ifndef FLOSS_COMP_H
#define FLOSS_COMP_H

/*
 * floss_comp.h - Pure FLOSS compensation math replacing libsam.so (magnetometer)
 * and libsensirion_j1.so (SHTC1 temperature/humidity).
 *
 * No proprietary code, no dlopen, no external binary blobs. All math is
 * clean-room and deterministic.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "bionic_min.h"

/* ---- Magnetometer: hard-iron online min/max + EWMA bias (replaces libsam) ----
 *
 * Tracks per-axis min/max of the raw magnetic field. The hard-iron bias is
 * estimated as the midpoint of the observed span, updated with an EWMA so it
 * tracks slow drift without locking to a single calibration session.
 * Accuracy (0..3) is derived from the observed per-axis span: a narrow span
 * means the device hasn't been moved enough to observe the full ellipsoid
 * (unreliable); a wide, stable span means high confidence.
 */

#define MAG_CAL_STATUS_UNRELIABLE   0
#define MAG_CAL_STATUS_ACCURACY_LOW 1
#define MAG_CAL_STATUS_ACCURACY_MEDIUM 2
#define MAG_CAL_STATUS_ACCURACY_HIGH 3

/* Span thresholds (raw magnetometer units) for the accuracy state machine. */
#define MAG_SPAN_MIN_SAMPLES   8
#define MAG_SPAN_THRESH_LOW    100   /* below -> unreliable */
#define MAG_SPAN_THRESH_MED    300   /* below -> low */
#define MAG_SPAN_THRESH_HIGH   600   /* below -> medium, else high */

/* EWMA coefficient (0..256, applied to bias update: bias = bias + (target-bias)*k/256). */
#define MAG_BIAS_EWMA_K  64

typedef struct {
    int32_t min[3];       /* per-axis running min */
    int32_t max[3];       /* per-axis running max */
    int32_t bias[3];      /* EWMA hard-iron offset estimate */
    int32_t span[3];      /* max - min per axis */
    uint32_t samples;     /* samples seen since reset */
    uint8_t ready;        /* enough samples to report */
    uint8_t accuracy;     /* 0..3 */
} magcal_t;

void magcal_init(magcal_t *c);
void magcal_update(magcal_t *c, int32_t x, int32_t y, int32_t z,
                   int32_t bias_out[3], uint8_t *accuracy);

/* ---- SHTC1 temperature / relative-humidity (replaces libsensirion_j1) ----
 *
 * Conversion from raw sensor ticks (public Sensirion SHTC1 scaling):
 *   T[degC]   = -45.0 + 175.0 * raw_t / 65536
 *   RH[%RH]   = -6.0  + 125.0 * raw_rh / 65536
 *
 * Self-heating compensation: the sensor package warms up in proportion to the
 * measurement duty cycle. We estimate a temperature rise from the time since
 * the last measurement and subtract a small EWMA-tracked offset. This is a
 * clean-room approximation of the (proprietary) compensation engine.
 */

#define SHTC1_RAW_SCALE  65536.0f

typedef struct {
    float temp_offset_c;   /* EWMA self-heating temperature offset (degC) */
    float rh_offset_pct;   /* EWMA self-heating RH offset (%RH) */
    uint32_t meas_count;
    int64_t last_meas_ns;  /* timestamp of previous measurement */
} shtc1_t;

void shtc1_convert(uint32_t raw_t, uint32_t raw_rh,
                   float *temp_c, float *rh_pct);
void shtc1_self_heat(shtc1_t *s, int64_t interval_ns,
                     float *temp_c, float *rh_pct);

#endif /* FLOSS_COMP_H */
