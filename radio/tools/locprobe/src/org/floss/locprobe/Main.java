// LocProbe: request GPS fixes through LocationManager for N seconds and log
// statistics only (never coordinates). SPDX-License-Identifier: GPL-2.0-only
package org.floss.locprobe;

import android.app.Activity;
import android.location.GnssStatus;
import android.location.Location;
import android.location.LocationListener;
import android.location.LocationManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;

public class Main extends Activity implements LocationListener {
    static final String T = "LocProbe";
    LocationManager lm; long t0; int fixes; float best = 1e9f; long first = -1; int maxUsed, maxVis;
    GnssStatus.Callback gs = new GnssStatus.Callback() {
        @Override public void onSatelliteStatusChanged(GnssStatus s) {
            int used = 0; for (int i = 0; i < s.getSatelliteCount(); i++) if (s.usedInFix(i)) used++;
            maxUsed = Math.max(maxUsed, used); maxVis = Math.max(maxVis, s.getSatelliteCount());
        }
    };
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        int secs = getIntent().getIntExtra("secs", 60);
        lm = getSystemService(LocationManager.class);
        t0 = SystemClock.elapsedRealtime();
        Log.i(T, "start: gps enabled " + lm.isProviderEnabled(LocationManager.GPS_PROVIDER));
        lm.registerGnssStatusCallback(gs, new Handler(Looper.getMainLooper()));
        lm.requestLocationUpdates(LocationManager.GPS_PROVIDER, 1000, 0, this, Looper.getMainLooper());
        new Handler(Looper.getMainLooper()).postDelayed(() -> {
            lm.removeUpdates(this); lm.unregisterGnssStatusCallback(gs);
            Log.i(T, "summary " + secs + "s: fixes " + fixes + " first at " + first + " ms, best accuracy " + best + " m, max sats visible " + maxVis + ", max used " + maxUsed);
            finish();
        }, secs * 1000L);
    }
    @Override public void onLocationChanged(Location l) {
        fixes++; if (first < 0) first = SystemClock.elapsedRealtime() - t0;
        if (l.hasAccuracy() && l.getAccuracy() < best) best = l.getAccuracy();
        if (fixes <= 2 || fixes % 15 == 0) Log.i(T, "fix " + fixes + " provider " + l.getProvider() + " acc " + l.getAccuracy() + " alt " + l.hasAltitude() + " age ms " + (SystemClock.elapsedRealtimeNanos() - l.getElapsedRealtimeNanos()) / 1000000);
    }
    @Override public void onProviderEnabled(String p) {}
    @Override public void onProviderDisabled(String p) {}
    @Override public void onStatusChanged(String p, int s, Bundle e) {}
}
