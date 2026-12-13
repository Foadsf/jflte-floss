// CallMode: hold AudioService in a mode (2 = IN_CALL) for N seconds, then
// return to NORMAL. Run as root: CLASSPATH=callmode.dex app_process / CallMode 2 20
// SPDX-License-Identifier: GPL-2.0-only
import android.os.Binder;
import android.os.IBinder;
import java.lang.reflect.Method;

public class CallMode {
    public static void main(String[] a) throws Exception {
        int mode = Integer.parseInt(a[0]), secs = Integer.parseInt(a[1]);
        boolean spk = false, rec = false;
        for (int i = 2; i < a.length; i++) { if (a[i].equals("speaker")) spk = true; if (a[i].equals("record")) rec = true; }
        Class<?> sm = Class.forName("android.os.ServiceManager");
        IBinder b = (IBinder) sm.getMethod("getService", String.class).invoke(null, "audio");
        Class<?> stub = Class.forName("android.media.IAudioService$Stub");
        Object svc = stub.getMethod("asInterface", IBinder.class).invoke(null, b);
        Method set = svc.getClass().getMethod("setMode", int.class, IBinder.class, String.class);
        Method get = svc.getClass().getMethod("getMode");
        Binder token = new Binder();
        set.invoke(svc, mode, token, "com.android.shell");
        System.out.println("mode now " + get.invoke(svc));
        if (spk) for (Method m : svc.getClass().getMethods()) {
            if (!m.getName().equals("setSpeakerphoneOn")) continue;
            Class<?>[] p = m.getParameterTypes();
            if (p.length == 1) m.invoke(svc, true); else m.invoke(svc, token, true);
            System.out.println("speakerphone on");
        }
        if (rec) {
            Thread.sleep(2000);
            // VOICE_CALL (4) capture: counts frames only, keeps no audio
            int min = android.media.AudioRecord.getMinBufferSize(8000, 16, 2);
            android.media.AudioRecord r = new android.media.AudioRecord(4, 8000, 16, 2, Math.max(min, 3200) * 2);
            System.out.println("record state " + r.getState());
            if (r.getState() == 1) {
                short[] buf = new short[800]; long frames = 0, t0 = System.currentTimeMillis();
                r.startRecording();
                System.out.println("recording state " + r.getRecordingState());
                while (System.currentTimeMillis() - t0 < (secs - 4) * 1000L) { int n = r.read(buf, 0, buf.length); if (n < 0) { System.out.println("read error " + n); break; } frames += n; }
                r.stop(); r.release();
                System.out.println("record frames " + frames);
            }
            Thread.sleep(2000);
        } else Thread.sleep(secs * 1000L);
        set.invoke(svc, 0, token, "com.android.shell");
        System.out.println("mode back " + get.invoke(svc));
    }
}
