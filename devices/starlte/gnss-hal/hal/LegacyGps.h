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
 * Galaxy S9: the C interface of gps.default.so where it goes beyond AOSP's hardware/gps.h (see NOTES.md).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <hardware/fused_location.h>
#include <hardware/gps.h>

namespace s9 {

// Location: AOSP's struct followed by three accuracies.
struct Location {
    GpsLocation base;
    double verticalAccuracyMeters;
    double speedAccuracyMetersPerSecond;
    double bearingAccuracyDegrees;
};
static_assert(offsetof(Location, verticalAccuracyMeters) == 64 && sizeof(Location) == 88);

// Batched location: the accuracies are floats and start right after sources_used. The flags have the meaning of GpsLocationFlags.
struct BatchedLocation {
    size_t size;
    uint16_t flags;
    double latitude;
    double longitude;
    double altitude;
    float speed;
    float bearing;
    float accuracy;
    int64_t timestamp;
    uint32_t sources_used;
    float verticalAccuracyMeters;
    float speedAccuracyMetersPerSecond;
    float bearingAccuracyDegrees;
};
static_assert(offsetof(BatchedLocation, sources_used) == offsetof(FlpLocation, sources_used));
static_assert(offsetof(BatchedLocation, verticalAccuracyMeters) == 68 && sizeof(BatchedLocation) == 80);

// Satellite: the carrier frequency lies in the padding of AOSP's struct.
struct SvInfo {
    size_t size;
    int16_t svid;
    uint8_t constellation;
    float c_n0_dbhz;
    float elevation;
    float azimuth;
    uint8_t flags;
    float carrier_frequency_hz;
};
static_assert(sizeof(SvInfo) == sizeof(GnssSvInfo) && offsetof(SvInfo, flags) == offsetof(GnssSvInfo, flags));

struct SvStatus {
    size_t size;
    int num_svs;
    SvInfo gnss_sv_list[GNSS_MAX_SVS];
};
static_assert(sizeof(SvStatus) == sizeof(GnssSvStatus));

// Raw measurement: AOSP's struct followed by the gain control level and the letter of the RINEX code type (1 = A ... 14 = Z, see kCodeTypes).
struct Measurement {
    GnssMeasurement base;
    double agc_level_db;
    uint8_t code_type;
};
static_assert(offsetof(Measurement, agc_level_db) == 144 && sizeof(Measurement) == 160);

struct MeasurementData {
    size_t size;
    size_t measurement_count;
    Measurement measurements[GNSS_MAX_MEASUREMENT];
    GnssClock clock;
};
static_assert(sizeof(MeasurementData) == 0x2860);

struct MeasurementInterface {
    GpsMeasurementInterface base;
    int (*init_1_1)(GpsMeasurementCallbacks* callbacks, bool enableFullTracking);
};

// What get_internal_state() writes. In AOSP it is text for the log; here it is this struct, with the text behind a pointer.
struct InternalState {
    bool positionValid;
    double latitudeDegrees;
    double longitudeDegrees;
    float altitudeMeters;
    float speedMetersPerSec;
    float bearingDegrees;
    double horizontalAccuracyMeters;
    double verticalAccuracyMeters;
    double speedAccuracyMetersPerSecond;
    double bearingAccuracyDegrees;
    float ageSeconds;
    int64_t timeEstimate;
    float timeUncertaintyNs;
    float frequencyUncertaintyNsPerSec;
    uint32_t satelliteCount;
    uint32_t unknown;  // the stock library does not read it
    struct Satellite {
        int16_t svid;
        uint8_t constellation;
        uint8_t ephemerisType;
        uint8_t ephemerisSource;
        uint8_t ephemerisHealth;
        float ephemerisAgeSeconds;
        bool serverPredictionIsAvailable;
        float serverPredictionAgeSeconds;
    } satellites[GNSS_MAX_SVS];
    const char* text;
};
static_assert(offsetof(InternalState, timeEstimate) == 0x50 && offsetof(InternalState, satellites) == 0x68);
static_assert(offsetof(InternalState, text) == 0x568 && sizeof(InternalState) == 0x570);

// A request for the phone's position that did not come from the phone ("non framework initiated").
struct NfwNotification {
    const char* proxyAppPackageName;
    uint8_t protocolStack;
    const char* otherProtocolStackName;
    uint8_t requestor;
    const char* requestorId;
    uint8_t responseType;
    bool inEmergencyMode;
    bool isCachedLocation;
};
static_assert(offsetof(NfwNotification, isCachedLocation) == 42);

struct Callbacks {
    GpsCallbacks base;
    void (*request_location_cb)(bool independentFromGnss, bool isUserEmergency);
    void (*nfw_notify_cb)(const NfwNotification& notification);
    bool (*is_in_emergency_session_cb)();
};
static_assert(sizeof(Callbacks) == 120);

// Functions of AOSP's tables that take one more parameter here.
typedef int (*SetPositionMode)(GpsPositionMode mode, GpsPositionRecurrence recurrence, uint32_t min_interval, uint32_t preferred_accuracy,
                               uint32_t preferred_time, bool low_power);
typedef int (*DataConnOpen)(const char* apn, ApnIpType apnIpType, uint64_t networkHandle);

struct RilInterface {
    AGpsRilInterface base;
    void (*update_network_state_2_0)(uint64_t networkHandle, bool isConnected, uint16_t capabilities, const char* apn);
};
static_assert(offsetof(RilInterface, update_network_state_2_0) == 56);

}  // namespace s9
