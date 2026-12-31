package dce.camera;

import android.annotation.SuppressLint;
import android.bluetooth.*;
import android.bluetooth.le.*;
import android.content.*;
import java.util.*;
import java.util.concurrent.*;

/** What apps do with Bluetooth, with the chip that the engine plays (src/bluetooth.c): all of it works, and nobody is there. */
@SuppressLint("MissingPermission")
class Bluetooth {
    static void check(Context context, boolean longer) throws Exception {
        BluetoothAdapter a = context.getSystemService(BluetoothManager.class).getAdapter();
        for (int i = 0; i < 50 && !(a != null && a.isEnabled()); i++) Thread.sleep(100);
        Check.say("bluetooth is on", a != null && a.isEnabled(), "" + a);
        if (a == null || !a.isEnabled()) return;
        BlockingQueue<String> heard = new LinkedBlockingQueue<>(), bonds = new LinkedBlockingQueue<>();
        IntentFilter f = new IntentFilter(BluetoothAdapter.ACTION_DISCOVERY_STARTED);
        for (String s : new String[] {BluetoothAdapter.ACTION_DISCOVERY_FINISHED, BluetoothDevice.ACTION_FOUND, BluetoothDevice.ACTION_BOND_STATE_CHANGED}) f.addAction(s);
        context.registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                String s = i.getAction(); s = s.substring(s.lastIndexOf('.') + 1);
                if (s.startsWith("BOND")) bonds.add("" + i.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, 0)); else heard.add(s);
            }
        }, f, null, Check.handler);
        long start = System.nanoTime();
        String more = a.startDiscovery() + " " + heard.poll(4, TimeUnit.SECONDS) + " " + a.isDiscovering();
        if (!longer) { Thread.sleep(1000); more += " " + a.cancelDiscovery(); } else more += " true";
        more += " " + heard.poll(longer ? 20 : 4, TimeUnit.SECONDS);
        long ms = (System.nanoTime() - start) / 1000000;
        Check.say("a search for devices", more.equals("true DISCOVERY_STARTED true true DISCOVERY_FINISHED") && (longer ? ms > 9000 : ms < 6000), more + ", " + ms + " ms");

        CompletableFuture<Integer> error = new CompletableFuture<>();
        int[] found = {0};
        ScanCallback scan = new ScanCallback() {
            @Override public void onScanResult(int type, ScanResult r) { found[0]++; }
            @Override public void onScanFailed(int e) { error.complete(e); }
        };
        a.getBluetoothLeScanner().startScan(scan); Thread.sleep(1500); a.getBluetoothLeScanner().stopScan(scan);
        Check.say("a search for low energy devices", !error.isDone() && found[0] == 0, found[0] + " found, " + error);

        BluetoothDevice nobody = a.getRemoteDevice("02:11:22:33:44:55");
        start = System.nanoTime(); more = "connected";
        try (BluetoothSocket s = nobody.createRfcommSocketToServiceRecord(UUID.fromString("00001101-0000-1000-8000-00805F9B34FB"))) { s.connect(); } catch (java.io.IOException e) { more = ""; }
        ms = (System.nanoTime() - start) / 1000000;
        Check.say("a connection to nobody ends", more.isEmpty() && ms > 1000 && ms < 15000, more + ms + " ms");

        BluetoothGatt g = nobody.connectGatt(context, false, new BluetoothGattCallback() {}, BluetoothDevice.TRANSPORT_LE);
        Thread.sleep(1000); g.disconnect(); g.close();
        more = nobody.createBond() + " " + bonds.poll(4, TimeUnit.SECONDS) + " " + bonds.poll(15, TimeUnit.SECONDS);
        Check.say("pairing with nobody ends", more.equals("true 11 10"), more);
        try (BluetoothServerSocket s = a.listenUsingRfcommWithServiceRecord("test", UUID.randomUUID())) { Check.say("a service for others", s != null, ""); }
        Check.say("bluetooth is still on", a.isEnabled(), "");
    }
}
