package droidcrate;

import android.os.IBinder;
import android.os.SystemClock;
import java.lang.reflect.Method;

/**
 * Says where the phone is, on versions of Android that have no command for it (before 12: `cmd location`).
 * It does what an app for false locations does, but as Android's shell user, so it asks the system directly:
 * the classes for apps want an app around them. These calls are the same from Android 7 to 10,
 * and Android 11 wants one thing more: which part of the app asks. That may be null.
 */
public class Location {
    public static void main(String[] args) throws Exception {
        if (args.length != 2) { System.err.println("usage: droidcrate-location LATITUDE LONGITUDE"); System.exit(1); }
        double latitude = Double.parseDouble(args[0]), longitude = Double.parseDouble(args[1]);
        if (Math.abs(latitude) > 90 || Math.abs(longitude) > 180) { System.err.println("not a place on Earth"); System.exit(1); }
        android.location.Location here = new android.location.Location("gps");
        here.setLatitude(latitude);
        here.setLongitude(longitude);
        here.setAccuracy(5);
        here.setTime(System.currentTimeMillis());
        here.setElapsedRealtimeNanos(SystemClock.elapsedRealtimeNanos());
        IBinder binder = (IBinder) Class.forName("android.os.ServiceManager").getMethod("getService", String.class).invoke(null, "location");
        Object system = Class.forName("android.location.ILocationManager$Stub").getMethod("asInterface", IBinder.class).invoke(null, binder);
        boolean yes = true, no = false;
        try {
            call(system, "setTestProviderLocation", "gps", here, "com.android.shell");
            return;    // Don't add it again: all apps that ask for the place would have to start over
        } catch (IllegalArgumentException notThere) { }
        // needs a network, satellites, a cell; costs money; knows altitude, speed, direction; power, accuracy
        Object about = Class.forName("com.android.internal.location.ProviderProperties").getConstructors()[0]
                .newInstance(no, yes, no, no, yes, yes, yes, 1, 1);
        call(system, "addTestProvider", "gps", about, "com.android.shell");
        call(system, "setTestProviderEnabled", "gps", yes, "com.android.shell");
        call(system, "setTestProviderLocation", "gps", here, "com.android.shell");
    }

    private static void call(Object system, String name, Object... with) throws Exception {
        for (Method m : system.getClass().getMethods()) {
            if (!m.getName().equals(name)) continue;
            with = java.util.Arrays.copyOf(with, m.getParameterTypes().length);
            try {
                m.invoke(system, with);
            } catch (java.lang.reflect.InvocationTargetException e) {
                throw (Exception) e.getCause();
            }
            return;
        }
        throw new NoSuchMethodException(name);
    }
}
