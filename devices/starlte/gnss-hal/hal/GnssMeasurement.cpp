/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Copyright (C) 2016 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * Based on AOSP hardware/interfaces/gnss/1.0/default, changed for the Galaxy S9 (see NOTES.md).
 */
#define LOG_TAG "Gnss@2.0"

#include "GnssMeasurement.h"

#include <algorithm>

namespace android {
namespace hardware {
namespace gnss {
namespace s9impl {

using V1_0::GnssConstellationType;
using V1_0::IGnssMeasurementCallback;

std::recursive_mutex GnssMeasurement::sMutex;
sp<V1_0::IGnssMeasurementCallback> GnssMeasurement::sCallback;
sp<V1_1::IGnssMeasurementCallback> GnssMeasurement::sCallback_1_1;
sp<V2_0::IGnssMeasurementCallback> GnssMeasurement::sCallback_2_0;

GpsMeasurementCallbacks GnssMeasurement::sCallbacks = {.size = sizeof(GpsMeasurementCallbacks),
                                                       .measurement_callback = gpsMeasurementCb,
                                                       .gnss_measurement_callback = gnssMeasurementCb};
GpsMeasurementCallbacks GnssMeasurement::sCallbacks_1_1 = {.size = sizeof(GpsMeasurementCallbacks),
                                                           .measurement_callback = nullptr,
                                                           .gnss_measurement_callback = gnssMeasurementCb_1_1};
GpsMeasurementCallbacks GnssMeasurement::sCallbacks_2_0 = {.size = sizeof(GpsMeasurementCallbacks),
                                                           .measurement_callback = nullptr,
                                                           .gnss_measurement_callback = gnssMeasurementCb_2_0};

static IGnssMeasurementCallback::GnssMeasurement convert(const s9::Measurement& measurement) {
    const auto& entry = measurement.base;
    return {.flags = entry.flags,
            .svid = entry.svid,
            .constellation = static_cast<GnssConstellationType>(entry.constellation),
            .timeOffsetNs = entry.time_offset_ns,
            .state = entry.state,
            .receivedSvTimeInNs = entry.received_sv_time_in_ns,
            .receivedSvTimeUncertaintyInNs = entry.received_sv_time_uncertainty_in_ns,
            .cN0DbHz = entry.c_n0_dbhz,
            .pseudorangeRateMps = entry.pseudorange_rate_mps,
            .pseudorangeRateUncertaintyMps = entry.pseudorange_rate_uncertainty_mps,
            .accumulatedDeltaRangeState = entry.accumulated_delta_range_state,
            .accumulatedDeltaRangeM = entry.accumulated_delta_range_m,
            .accumulatedDeltaRangeUncertaintyM = entry.accumulated_delta_range_uncertainty_m,
            .carrierFrequencyHz = entry.carrier_frequency_hz,
            .carrierCycles = entry.carrier_cycles,
            .carrierPhase = entry.carrier_phase,
            .carrierPhaseUncertainty = entry.carrier_phase_uncertainty,
            .multipathIndicator = static_cast<IGnssMeasurementCallback::GnssMultipathIndicator>(entry.multipath_indicator),
            .snrDb = entry.snr_db,
            .agcLevelDb = measurement.agc_level_db};
}

static V1_1::IGnssMeasurementCallback::GnssMeasurement convert_1_1(const s9::Measurement& measurement) {
    return {.v1_0 = convert(measurement), .accumulatedDeltaRangeState = measurement.base.accumulated_delta_range_state};
}

static V2_0::IGnssMeasurementCallback::GnssMeasurement convert_2_0(const s9::Measurement& measurement) {
    static const char* const kCodeTypes[] = {"UNKNOWN", "A", "B", "C", "I", "L", "M", "N", "P", "Q", "S", "W", "X", "Y", "Z"};
    size_t codeType = measurement.code_type < std::size(kCodeTypes) ? measurement.code_type : 0;
    return {.v1_1 = convert_1_1(measurement),
            .codeType = kCodeTypes[codeType],
            .state = measurement.base.state,
            .constellation = static_cast<V2_0::GnssConstellationType>(measurement.base.constellation)};
}

static IGnssMeasurementCallback::GnssClock convert(const GnssClock& clock) {
    return {.gnssClockFlags = clock.flags,
            .leapSecond = clock.leap_second,
            .timeNs = clock.time_ns,
            .timeUncertaintyNs = clock.time_uncertainty_ns,
            .fullBiasNs = clock.full_bias_ns,
            .biasNs = clock.bias_ns,
            .biasUncertaintyNs = clock.bias_uncertainty_ns,
            .driftNsps = clock.drift_nsps,
            .driftUncertaintyNsps = clock.drift_uncertainty_nsps,
            .hwClockDiscontinuityCount = clock.hw_clock_discontinuity_count};
}

// Also logs why there is nothing to do.
static bool isUsable(const void* callback, const void* data, const char* function) {
    if (callback == nullptr) {
        ALOGE("%s: GnssMeasurement callback is not set or closed", function);
        return false;
    }
    if (data == nullptr) {
        ALOGE("%s: Invalid GnssData from GNSS HAL", function);
        return false;
    }
    return true;
}

static size_t measurementCount(size_t count) {
    return std::min(count, static_cast<size_t>(V1_0::GnssMax::SVS_COUNT));
}

void GnssMeasurement::gnssMeasurementCb(GnssData* legacyData) {
    std::lock_guard<std::recursive_mutex> lock(sMutex);
    if (!isUsable(sCallback.get(), legacyData, __func__)) return;
    auto* data = reinterpret_cast<const s9::MeasurementData*>(legacyData);

    IGnssMeasurementCallback::GnssData gnssData = {};
    gnssData.measurementCount = measurementCount(data->measurement_count);
    for (size_t i = 0; i < gnssData.measurementCount; i++) {
        gnssData.measurements[i] = convert(data->measurements[i]);
    }
    gnssData.clock = convert(data->clock);
    check(sp<V1_0::IGnssMeasurementCallback>(sCallback)->GnssMeasurementCb(gnssData), __func__);
}

void GnssMeasurement::gnssMeasurementCb_1_1(GnssData* legacyData) {
    std::lock_guard<std::recursive_mutex> lock(sMutex);
    if (!isUsable(sCallback_1_1.get(), legacyData, __func__)) return;
    auto* data = reinterpret_cast<const s9::MeasurementData*>(legacyData);

    V1_1::IGnssMeasurementCallback::GnssData gnssData = {};
    gnssData.measurements.resize(measurementCount(data->measurement_count));
    for (size_t i = 0; i < gnssData.measurements.size(); i++) {
        gnssData.measurements[i] = convert_1_1(data->measurements[i]);
    }
    gnssData.clock = convert(data->clock);
    check(sp<V1_1::IGnssMeasurementCallback>(sCallback_1_1)->gnssMeasurementCb(gnssData), __func__);
}

void GnssMeasurement::gnssMeasurementCb_2_0(GnssData* legacyData) {
    std::lock_guard<std::recursive_mutex> lock(sMutex);
    if (!isUsable(sCallback_2_0.get(), legacyData, __func__)) return;
    auto* data = reinterpret_cast<const s9::MeasurementData*>(legacyData);

    V2_0::IGnssMeasurementCallback::GnssData gnssData = {};
    gnssData.measurements.resize(measurementCount(data->measurement_count));
    for (size_t i = 0; i < gnssData.measurements.size(); i++) {
        gnssData.measurements[i] = convert_2_0(data->measurements[i]);
    }
    gnssData.clock = convert(data->clock);
    gnssData.elapsedRealtime = elapsedRealtime();
    check(sp<V2_0::IGnssMeasurementCallback>(sCallback_2_0)->gnssMeasurementCb_2_0(gnssData), __func__);
}

/*
 * The code in the following method has been moved here from GnssLocationProvider.
 * It converts GpsData to GnssData. This code is no longer required in
 * GnssLocationProvider since GpsData is deprecated and no longer part of the
 * GNSS interface.
 */
void GnssMeasurement::gpsMeasurementCb(GpsData* gpsData) {
    std::lock_guard<std::recursive_mutex> lock(sMutex);
    if (!isUsable(sCallback.get(), gpsData, __func__)) return;

    IGnssMeasurementCallback::GnssData gnssData = {};
    gnssData.measurementCount = std::min(measurementCount(gpsData->measurement_count), std::size(gpsData->measurements));
    for (size_t i = 0; i < gnssData.measurementCount; i++) {
        const auto& entry = gpsData->measurements[i];
        auto ifSet = [&entry](uint32_t flag, auto value) { return (entry.flags & flag) != 0 ? value : 0; };
        gnssData.measurements[i] = {
                .flags = entry.flags,
                .svid = static_cast<int16_t>(entry.prn),
                .constellation = entry.prn >= 1 && entry.prn <= 32 ? GnssConstellationType::GPS : GnssConstellationType::UNKNOWN,
                .timeOffsetNs = entry.time_offset_ns,
                .state = entry.state,
                .receivedSvTimeInNs = entry.received_gps_tow_ns,
                .receivedSvTimeUncertaintyInNs = entry.received_gps_tow_uncertainty_ns,
                .cN0DbHz = entry.c_n0_dbhz,
                .pseudorangeRateMps = entry.pseudorange_rate_mps,
                .pseudorangeRateUncertaintyMps = entry.pseudorange_rate_uncertainty_mps,
                .accumulatedDeltaRangeState = entry.accumulated_delta_range_state,
                .accumulatedDeltaRangeM = entry.accumulated_delta_range_m,
                .accumulatedDeltaRangeUncertaintyM = entry.accumulated_delta_range_uncertainty_m,
                .carrierFrequencyHz = ifSet(GNSS_MEASUREMENT_HAS_CARRIER_FREQUENCY, entry.carrier_frequency_hz),
                .carrierPhase = ifSet(GNSS_MEASUREMENT_HAS_CARRIER_PHASE, entry.carrier_phase),
                .carrierPhaseUncertainty = ifSet(GNSS_MEASUREMENT_HAS_CARRIER_PHASE_UNCERTAINTY, entry.carrier_phase_uncertainty),
                .multipathIndicator = static_cast<IGnssMeasurementCallback::GnssMultipathIndicator>(entry.multipath_indicator),
                .snrDb = ifSet(GNSS_MEASUREMENT_HAS_SNR, entry.snr_db)};
    }

    /*
     * GnssClock only supports the more effective HW_CLOCK type, so type
     * handling and documentation complexity has been removed.  To convert the
     * old GPS_CLOCK types (active only in a limited number of older devices),
     * the GPS time information is handled as an always discontinuous HW clock,
     * with the GPS time information put into the full_bias_ns instead - so that
     * time_ns - full_bias_ns = local estimate of GPS time. Additionally, the
     * sign of full_bias_ns and bias_ns has flipped between GpsClock &
     * GnssClock, so that is also handled below.
     */
    const auto& clock = gpsData->clock;
    const bool isGpsTime = clock.type == GPS_CLOCK_TYPE_GPS_TIME;
    if (clock.type == GPS_CLOCK_TYPE_UNKNOWN) ALOGE("Unknown clock type provided.");
    static uint32_t sDiscontinuityCount = 0;
    gnssData.clock = {.gnssClockFlags = clock.flags,
                      .leapSecond = clock.leap_second,
                      .timeNs = isGpsTime ? 0 : clock.time_ns,
                      .timeUncertaintyNs = clock.time_uncertainty_ns,
                      .fullBiasNs = -(isGpsTime ? clock.time_ns : clock.full_bias_ns),
                      .biasNs = -clock.bias_ns,
                      .biasUncertaintyNs = clock.bias_uncertainty_ns,
                      .driftNsps = clock.drift_nsps,
                      .driftUncertaintyNsps = clock.drift_uncertainty_nsps,
                      .hwClockDiscontinuityCount = isGpsTime ? sDiscontinuityCount++ : 0};
    check(sp<V1_0::IGnssMeasurementCallback>(sCallback)->GnssMeasurementCb(gnssData), __func__);
}

template <class T, class Init>
GnssMeasurement::GnssMeasurementStatus GnssMeasurement::start(sp<T>& target, const sp<T>& callback, const char* function,
                                                             Init init) {
    {
        std::lock_guard<std::recursive_mutex> lock(sMutex);
        if (callback == nullptr) {
            ALOGE("%s: Null callback ignored", function);
            return GnssMeasurementStatus::ERROR_GENERIC;
        }
        if (sCallback != nullptr || sCallback_1_1 != nullptr || sCallback_2_0 != nullptr) {
            ALOGE("%s: GnssMeasure is in progress; ignore repeated request", function);
            return GnssMeasurementStatus::ERROR_ALREADY_INIT;
        }
        target = callback;
    }
    return static_cast<GnssMeasurementStatus>(init());
}

// Methods from ::android::hardware::gnss::V1_0::IGnssMeasurement follow.
Return<GnssMeasurement::GnssMeasurementStatus> GnssMeasurement::setCallback(const sp<V1_0::IGnssMeasurementCallback>& callback) {
    return start(sCallback, callback, __func__, [this] { return mIface->init(&sCallbacks); });
}

Return<void> GnssMeasurement::close() {
    std::lock_guard<std::recursive_mutex> lock(sMutex);
    if (sCallback == nullptr && sCallback_1_1 == nullptr && sCallback_2_0 == nullptr) return Void();
    mIface->close();
    sCallback.clear();
    sCallback_1_1.clear();
    sCallback_2_0.clear();
    return Void();
}

// Methods from ::android::hardware::gnss::V1_1::IGnssMeasurement follow.
Return<GnssMeasurement::GnssMeasurementStatus> GnssMeasurement::setCallback_1_1(const sp<V1_1::IGnssMeasurementCallback>& callback,
                                                                                bool enableFullTracking) {
    return start(sCallback_1_1, callback, __func__, [=, this] {
        return reinterpret_cast<const s9::MeasurementInterface*>(mIface)->init_1_1(&sCallbacks_1_1, enableFullTracking);
    });
}

// Methods from ::android::hardware::gnss::V2_0::IGnssMeasurement follow.
Return<GnssMeasurement::GnssMeasurementStatus> GnssMeasurement::setCallback_2_0(const sp<V2_0::IGnssMeasurementCallback>& callback,
                                                                                bool enableFullTracking) {
    return start(sCallback_2_0, callback, __func__, [=, this] {
        return reinterpret_cast<const s9::MeasurementInterface*>(mIface)->init_1_1(&sCallbacks_2_0, enableFullTracking);
    });
}

}  // namespace s9impl
}  // namespace gnss
}  // namespace hardware
}  // namespace android
