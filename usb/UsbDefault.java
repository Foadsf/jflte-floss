// UsbDefault: set the "Default USB configuration" (Developer options) the way
// Settings does: IUsbManager.setScreenUnlockedFunctions(functions).
// app_process / UsbDefault mtp|none|get
// SPDX-License-Identifier: Apache-2.0
public class UsbDefault {
    public static void main(String[] a) throws Exception {
        Object sm = Class.forName("android.os.ServiceManager").getMethod("getService", String.class).invoke(null, "usb");
        Object usb = Class.forName("android.hardware.usb.IUsbManager$Stub").getMethod("asInterface", android.os.IBinder.class).invoke(null, sm);
        Class<?> c = usb.getClass();
        if (!a[0].equals("get")) {
            long f = a[0].equals("mtp") ? 4L /* UsbManager.FUNCTION_MTP */ : 0L;
            c.getMethod("setScreenUnlockedFunctions", long.class).invoke(usb, f);
        }
        System.out.println("screen-unlocked functions: " + c.getMethod("getScreenUnlockedFunctions").invoke(usb)
                + ", current: " + c.getMethod("getCurrentFunctions").invoke(usb));
    }
}
