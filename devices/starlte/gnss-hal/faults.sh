#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Builds copies of the library with one mistake each into build/faults, for the negative control in compare.sh. Run it after build.sh.
set -eu
cd "$(dirname "$0")"
rm -rf build/faults build/faultsrc
mkdir -p build/faults
fault() {  # name file sed-expression
  rm -rf build/faultsrc
  cp -r hal build/faultsrc
  sed -i "$3" "build/faultsrc/$2"
  if cmp -s "hal/$2" "build/faultsrc/$2"; then echo "fault $1 changes nothing"; exit 1; fi
  HAL=build/faultsrc OUT=build/faults/$1.so ./build.sh fault
}
fault low-power Gnss.cpp 's/preferredTimeMs, lowPowerMode) == 0/preferredTimeMs, false) == 0/'
fault age GnssUtils.cpp 's/kAgeNs = 100000000/kAgeNs = 0/'
fault accuracy GnssUtils.cpp 's/(location->speedAccuracyMetersPerSecond)/(location->bearingAccuracyDegrees)/'
fault carrier Gnss.cpp 's/svInfo.carrier_frequency_hz/0/'
fault code-type GnssMeasurement.cpp 's/"M", "N"/"N", "M"/'
fault network-handle AGnss.cpp 's/networkHandle) == 0/0) == 0/'
fault nav-type GnssNavigationMessage.cpp 's/kQzssL1ca = 0x0401/kQzssL1ca = 0x0402/'
fault supl-es GnssConfiguration.cpp 's/    if (mIs_2_0) return false;  .. deprecated in 2.0: the.*//'
fault text-end Gnss.cpp 's/setToExternal(nmea, length)/setToExternal(nmea, length > 0 ? length - 1 : 0)/'
fault batch-flags GnssBatching.cpp 's/optionsHw.period_ns = options/optionsHw.flags = 0, optionsHw.period_ns = options/'
rm -rf build/faultsrc
ls build/faults
