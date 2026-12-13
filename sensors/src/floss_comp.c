/* SPDX-License-Identifier: Apache-2.0 */
#include "floss_comp.h"

/* ---- Magnetometer hard-iron calibration (pure FLOSS, replaces libsam) ---- */

void magcal_init(magcal_t *c)
{
    int i;
    for (i = 0; i < 3; i++) {
        c->min[i] =  32767;
        c->max[i] = -32768;
        c->bias[i] = 0;
        c->span[i] = 0;
    }
    c->samples = 0;
    c->ready = 0;
    c->accuracy = MAG_CAL_STATUS_UNRELIABLE;
}

void magcal_update(magcal_t *c, int32_t x, int32_t y, int32_t z,
                   int32_t bias_out[3], uint8_t *accuracy)
{
    int32_t raw[3] = { x, y, z };
    int32_t target[3];
    int i;

    /* Update running min/max. */
    for (i = 0; i < 3; i++) {
        if (raw[i] < c->min[i]) c->min[i] = raw[i];
        if (raw[i] > c->max[i]) c->max[i] = raw[i];
        c->span[i] = c->max[i] - c->min[i];
    }
    c->samples++;

    /* Hard-iron bias target = midpoint of the observed span (ellipsoid center). */
    for (i = 0; i < 3; i++) {
        target[i] = (c->min[i] + c->max[i]) / 2;
    }

    /* EWMA track of the bias so it follows slow drift. */
    for (i = 0; i < 3; i++) {
        int32_t diff = target[i] - c->bias[i];
        c->bias[i] += (diff * MAG_BIAS_EWMA_K) / 256;
        bias_out[i] = c->bias[i];
    }

    /* Accuracy state machine from per-axis span.
     * All three axes must clear a threshold for that confidence level. */
    if (c->samples < MAG_SPAN_MIN_SAMPLES) {
        c->ready = 0;
        c->accuracy = MAG_CAL_STATUS_UNRELIABLE;
    } else if (c->span[0] < MAG_SPAN_THRESH_LOW ||
               c->span[1] < MAG_SPAN_THRESH_LOW ||
               c->span[2] < MAG_SPAN_THRESH_LOW) {
        c->ready = 1;
        c->accuracy = MAG_CAL_STATUS_UNRELIABLE;
    } else if (c->span[0] < MAG_SPAN_THRESH_MED ||
               c->span[1] < MAG_SPAN_THRESH_MED ||
               c->span[2] < MAG_SPAN_THRESH_MED) {
        c->ready = 1;
        c->accuracy = MAG_CAL_STATUS_ACCURACY_LOW;
    } else if (c->span[0] < MAG_SPAN_THRESH_HIGH ||
               c->span[1] < MAG_SPAN_THRESH_HIGH ||
               c->span[2] < MAG_SPAN_THRESH_HIGH) {
        c->ready = 1;
        c->accuracy = MAG_CAL_STATUS_ACCURACY_MEDIUM;
    } else {
        c->ready = 1;
        c->accuracy = MAG_CAL_STATUS_ACCURACY_HIGH;
    }
    *accuracy = c->accuracy;
}

/* ---- SHTC1 temperature / relative-humidity (pure FLOSS, replaces libsensirion_j1) ---- */

void shtc1_convert(uint32_t raw_t, uint32_t raw_rh,
                   float *temp_c, float *rh_pct)
{
    float t = -45.0f + 175.0f * ((float)raw_t / SHTC1_RAW_SCALE);
    float h =  -6.0f + 125.0f * ((float)raw_rh / SHTC1_RAW_SCALE);

    /* Clamp to physical range. */
    if (t < -45.0f) t = -45.0f;
    if (t >  125.0f) t = 125.0f;
    if (h <  -6.0f) h = -6.0f;
    if (h >  100.0f) h = 100.0f;

    *temp_c = t;
    *rh_pct = h;
}

/* Self-heating compensation.
 * A sensor that is polled continuously dissipates power and reads warm.
 * We estimate the rise as inversely proportional to the measurement interval
 * (shorter interval -> more self-heating) and track it with an EWMA so the
 * offset adapts to the actual usage pattern. */
void shtc1_self_heat(shtc1_t *s, int64_t interval_ns,
                     float *temp_c, float *rh_pct)
{
    float interval_s = (interval_ns > 0) ? ((float)interval_ns / 1000000000.0f) : 1.0f;
    /* Estimated self-heating rise (degC / %RH): larger for frequent polling.
     * Coefficients are clean-room approximations; the magnitude is small and
     * decays quickly when the sensor is idle. */
    float rise_t = 0.4f / interval_s;   /* degC at 1 Hz polling ~0.4 degC */
    float rise_h = 0.8f / interval_s;   /* %RH */

    if (rise_t > 2.0f) rise_t = 2.0f;
    if (rise_h > 4.0f) rise_h = 4.0f;

    /* EWMA toward the estimated rise. */
    {
        float k = 0.25f;
        s->temp_offset_c = s->temp_offset_c + (rise_t - s->temp_offset_c) * k;
        s->rh_offset_pct = s->rh_offset_pct + (rise_h - s->rh_offset_pct) * k;
    }

    *temp_c -= s->temp_offset_c;
    *rh_pct -= s->rh_offset_pct;

    if (*temp_c < -45.0f) *temp_c = -45.0f;
    if (*temp_c >  125.0f) *temp_c = 125.0f;
    if (*rh_pct <  -6.0f) *rh_pct = -6.0f;
    if (*rh_pct >  100.0f) *rh_pct = 100.0f;

    s->meas_count++;
}
