// SPDX-License-Identifier: Apache-2.0
/* CamCheck ID: torch, autofocus, manual focus, zoom and flash through Android's camera service, with numbers to compare two camera libraries.
 * Runs as the shell user: CLASSPATH=/data/local/tmp/camcheck.jar app_process / CamCheck 0 */
import android.annotation.SuppressLint;
import android.content.*;
import android.graphics.*;
import android.hardware.camera2.*;
import android.hardware.camera2.params.*;
import android.media.*;
import android.os.*;
import android.util.*;
import java.util.*;
import java.util.concurrent.*;

@SuppressLint({"PrivateApi", "SoonBlockedPrivateApi", "MissingPermission", "BlockedPrivateApi"})
public class CamCheck {
    static class Shell extends ContextWrapper {
        Shell(Context c) { super(c); }
        public String getPackageName() { return "com.android.shell"; }
        public String getOpPackageName() { return "com.android.shell"; }
        public AttributionSource getAttributionSource() { return new AttributionSource.Builder(2000).setPackageName("com.android.shell").build(); }
        public int getDeviceId() { return 0; }
        public Context getApplicationContext() { return this; }
    }
    static void die(String s) { System.out.println("FAILED: " + s); System.out.flush(); Runtime.getRuntime().halt(1); }
    static volatile double luma, sharp; static volatile TotalCaptureResult last;
    static CameraCaptureSession ses; static CaptureRequest.Builder b; static Handler ch;
    static void apply(int ms) throws Exception { ses.setRepeatingRequest(b.build(), new CameraCaptureSession.CaptureCallback() { public void onCaptureCompleted(CameraCaptureSession s, CaptureRequest q, TotalCaptureResult r) { last = r; } }, ch); Thread.sleep(ms); }
    static String now() { return String.format("luma %.1f, sharpness %.2f, AF state %s, lens %s dioptre, flash state %s", luma, sharp, last.get(CaptureResult.CONTROL_AF_STATE), last.get(CaptureResult.LENS_FOCUS_DISTANCE), last.get(CaptureResult.FLASH_STATE)); }
    public static void main(String[] a) throws Exception {
        String id = a[0]; Looper.prepareMainLooper();
        Class<?> at = Class.forName("android.app.ActivityThread"); var k = at.getDeclaredConstructor(); k.setAccessible(true); Object t = k.newInstance();
        var f = at.getDeclaredField("sCurrentActivityThread"); f.setAccessible(true); f.set(null, t);
        f = at.getDeclaredField("mSystemThread"); f.setAccessible(true); f.setBoolean(t, true);
        Context ctx = new Shell((Context) at.getDeclaredMethod("getSystemContext").invoke(t));
        var mk = CameraManager.class.getDeclaredConstructor(Context.class); mk.setAccessible(true); CameraManager m = mk.newInstance(ctx);
        HandlerThread ct = new HandlerThread("cam"), it = new HandlerThread("img"); ct.start(); it.start(); ch = new Handler(ct.getLooper());
        CameraCharacteristics cc = m.getCameraCharacteristics(id); Rect act = cc.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE);
        if (cc.get(CameraCharacteristics.FLASH_INFO_AVAILABLE)) {
            var seen = new ConcurrentLinkedQueue<Boolean>(); m.registerTorchCallback(new CameraManager.TorchCallback() { public void onTorchModeChanged(String c, boolean on) { if (c.equals(id)) seen.add(on); } }, ch);
            Thread.sleep(300); m.setTorchMode(id, true); Thread.sleep(500); m.setTorchMode(id, false); Thread.sleep(300); System.out.println("torch, camera closed: reported " + seen + " (want false, true, false)");
        }
        ImageReader r = ImageReader.newInstance(1920, 1080, ImageFormat.YUV_420_888, 4), j = ImageReader.newInstance(act.width() > 4000 ? 4032 : 1920, act.width() > 4000 ? 3024 : 1080, ImageFormat.JPEG, 2);
        r.setOnImageAvailableListener(x -> { try (Image i = x.acquireLatestImage()) { if (i == null) return; var p = i.getPlanes()[0]; var y = p.getBuffer(); int rs = p.getRowStride(); long s = 0, g = 0, n = 0;
            for (int v = 270; v < 810; v += 3) for (int u = 480; u < 1440; u += 3) { int o = v * rs + u, c = y.get(o) & 255; s += c; g += Math.abs(c - (y.get(o + 2) & 255)); n++; } luma = (double) s / n; sharp = 100.0 * g / Math.max(1, s); } }, new Handler(it.getLooper()));
        var jpg = new LinkedBlockingQueue<int[]>(); j.setOnImageAvailableListener(x -> { try (Image i = x.acquireNextImage()) { var y = i.getPlanes()[0].getBuffer(); byte[] q = new byte[y.remaining()]; y.get(q); Bitmap bm = BitmapFactory.decodeByteArray(q, 0, q.length); jpg.add(new int[]{q.length, bm == null ? 0 : bm.getWidth(), bm == null ? 0 : bm.getHeight()}); } }, new Handler(it.getLooper()));
        CompletableFuture<CameraDevice> dev = new CompletableFuture<>();
        m.openCamera(id, new CameraDevice.StateCallback() { public void onOpened(CameraDevice d) { dev.complete(d); } public void onDisconnected(CameraDevice d) { die("disconnected"); } public void onError(CameraDevice d, int e) { die("camera error " + e); } }, ch);
        CameraDevice d = dev.get(5, TimeUnit.SECONDS); CompletableFuture<CameraCaptureSession> sf = new CompletableFuture<>();
        d.createCaptureSession(new SessionConfiguration(SessionConfiguration.SESSION_REGULAR, List.of(new OutputConfiguration(r.getSurface()), new OutputConfiguration(j.getSurface())), ch::post, new CameraCaptureSession.StateCallback() { public void onConfigured(CameraCaptureSession s) { sf.complete(s); } public void onConfigureFailed(CameraCaptureSession s) { die("session refused"); } }));
        ses = sf.get(5, TimeUnit.SECONDS); b = d.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW); b.addTarget(r.getSurface()); apply(1500); System.out.println("continuous focus: " + now());
        if (cc.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE) > 0) {
            b.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_AUTO); b.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_START); ses.capture(b.build(), null, ch); b.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_IDLE); apply(1800); System.out.println("focus on request (4 = in focus, 5 = gave up): " + now());
            b.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_OFF); for (float q : new float[]{0, 5, 10}) { b.set(CaptureRequest.LENS_FOCUS_DISTANCE, q); apply(800); System.out.println("lens set to " + q + ": " + now()); }
            b.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE);
        }
        Rect z = new Rect(act.width() * 3 / 8, act.height() * 3 / 8, act.width() * 5 / 8, act.height() * 5 / 8); b.set(CaptureRequest.SCALER_CROP_REGION, z); apply(900); System.out.println("4x zoom: asked " + z.width() + "x" + z.height() + ", got " + last.get(CaptureResult.SCALER_CROP_REGION) + ", " + now());
        b.set(CaptureRequest.SCALER_CROP_REGION, new Rect(0, 0, act.width(), act.height()));
        if (cc.get(CameraCharacteristics.FLASH_INFO_AVAILABLE)) {
            b.set(CaptureRequest.CONTROL_AE_MODE, 0); b.set(CaptureRequest.SENSOR_EXPOSURE_TIME, 4000000L); b.set(CaptureRequest.SENSOR_SENSITIVITY, 100); apply(700); System.out.println("fixed exposure, light off: " + now());
            b.set(CaptureRequest.FLASH_MODE, CaptureRequest.FLASH_MODE_TORCH); apply(900); System.out.println("fixed exposure, light on: " + now()); b.set(CaptureRequest.FLASH_MODE, 0); b.set(CaptureRequest.CONTROL_AE_MODE, 1); apply(900);
        }
        for (int fl : cc.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) ? new int[]{1, 3} : new int[]{1}) {
            CaptureRequest.Builder s = d.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE); s.addTarget(j.getSurface()); s.set(CaptureRequest.CONTROL_AE_MODE, fl); long t0 = SystemClock.elapsedRealtime(); var done = new CompletableFuture<TotalCaptureResult>();
            ses.capture(s.build(), new CameraCaptureSession.CaptureCallback() { public void onCaptureCompleted(CameraCaptureSession x, CaptureRequest q, TotalCaptureResult y) { done.complete(y); } public void onCaptureFailed(CameraCaptureSession x, CaptureRequest q, CaptureFailure y) { die("photo failed"); } }, ch);
            int[] p = jpg.poll(6, TimeUnit.SECONDS); System.out.println((fl == 3 ? "photo with flash: " : "photo: ") + (p == null ? "nothing arrived" : p[1] + "x" + p[2] + ", " + p[0] / 1024 + " kB, " + (SystemClock.elapsedRealtime() - t0) + " ms, flash state " + done.get(3, TimeUnit.SECONDS).get(CaptureResult.FLASH_STATE))); Thread.sleep(400);
        }
        ses.close(); d.close(); System.out.flush(); Runtime.getRuntime().halt(0);
    }
}
