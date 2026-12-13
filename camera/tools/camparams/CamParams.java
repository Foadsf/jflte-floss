// CamParams: print each camera's CameraInfo and HAL1 parameter string via the
// public android.hardware.Camera API. Run: CLASSPATH=camparams.dex app_process / CamParams [id]
// SPDX-License-Identifier: GPL-2.0-only
import android.hardware.Camera;

public class CamParams {
    public static void main(String[] args) throws Exception {
        android.os.Looper.prepare();
        int n = Camera.getNumberOfCameras();
        System.out.println("cameras " + n);
        for (int id = 0; id < n; id++) {
            if (args.length > 0 && Integer.parseInt(args[0]) != id) continue;
            Camera.CameraInfo ci = new Camera.CameraInfo();
            Camera.getCameraInfo(id, ci);
            System.out.println("camera " + id + " facing " + ci.facing + " orientation " + ci.orientation);
            /* Camera.open() needs an app package name (ActivityThread); outside
             * an app, connect through native_setup with the shell's name */
            java.lang.reflect.Constructor<Camera> k = Camera.class.getDeclaredConstructor();
            k.setAccessible(true);
            Camera c = k.newInstance();
            java.lang.reflect.Method ns = Camera.class.getDeclaredMethod("native_setup", Object.class, int.class,
                                                                         int.class, String.class);
            ns.setAccessible(true);
            int rc = (Integer) ns.invoke(c, new java.lang.ref.WeakReference<Camera>(c), id, -2, args.length > 1 ? args[1] : "com.android.shell");
            System.out.println("  native_setup " + rc);
            if (rc != 0) continue;
            try {
                for (String kv : c.getParameters().flatten().split(";")) System.out.println("  " + kv);
            } finally {
                c.release();
            }
        }
    }
}
