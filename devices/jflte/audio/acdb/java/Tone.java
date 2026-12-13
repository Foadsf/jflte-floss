// Tone: play a sine through AudioTrack (music stream) for SECS seconds.
// app_process / Tone FREQ SECS AMPLITUDE(0..1) [speaker]
// SPDX-License-Identifier: Apache-2.0
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioTrack;

public class Tone {
    public static void main(String[] a) throws Exception {
        double f = Double.parseDouble(a[0]);
        int secs = Integer.parseInt(a[1]);
        double amp = Double.parseDouble(a[2]);
        int rate = 48000, n = rate * secs;
        short[] s = new short[n];
        for (int i = 0; i < n; i++) s[i] = (short) (amp * 32767 * Math.sin(2 * Math.PI * f * i / rate));
        AudioTrack t = new AudioTrack(AudioManager.STREAM_MUSIC, rate, AudioFormat.CHANNEL_OUT_MONO,
                AudioFormat.ENCODING_PCM_16BIT, n * 2, AudioTrack.MODE_STATIC);
        t.write(s, 0, n);
        t.play();
        System.out.println("playing " + f + " Hz for " + secs + " s");
        Thread.sleep(secs * 1000L + 300);
        t.stop();
        t.release();
    }
}
