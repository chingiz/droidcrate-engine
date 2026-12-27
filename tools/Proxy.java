package droidcrate;

import android.net.ProxyInfo;
import android.net.Uri;
import android.os.IBinder;
import java.util.Arrays;

/**
 * Sets the proxy for all networks. Android before 9 takes no proxy from the settings of a network with fixed addresses,
 * which is what ours is (see fill_ipconfig() in src/boot.c). No arguments: no proxy.
 */
public class Proxy {
    public static void main(String[] args) throws Exception {
        ProxyInfo proxy = null;
        if (args.length > 1 && args[0].equals("pac")) proxy = ProxyInfo.buildPacProxy(Uri.parse(args[1]));
        else if (args.length > 0) {
            int colon = args[0].lastIndexOf(':');
            if (colon < 1) { System.err.println("usage: Proxy [HOST:PORT [NOT-FOR,NOT-FOR...] | pac URL]"); System.exit(1); }
            proxy = ProxyInfo.buildDirectProxy(args[0].substring(0, colon), Integer.parseInt(args[0].substring(colon + 1)),
                    Arrays.asList(args.length > 1 ? args[1].split(",") : new String[0]));
        }
        IBinder binder = (IBinder) Class.forName("android.os.ServiceManager").getMethod("getService", String.class).invoke(null, "connectivity");
        Object system = Class.forName("android.net.IConnectivityManager$Stub").getMethod("asInterface", IBinder.class).invoke(null, binder);
        system.getClass().getMethod("setGlobalProxy", ProxyInfo.class).invoke(system, proxy);
    }
}
