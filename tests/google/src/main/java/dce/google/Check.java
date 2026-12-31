package dce.google;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.graphics.Bitmap;
import android.location.Address;
import android.location.Geocoder;
import android.location.Location;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import com.google.android.gms.auth.api.signin.GoogleSignIn;
import com.google.android.gms.auth.api.signin.GoogleSignInOptions;
import com.google.android.gms.common.ConnectionResult;
import com.google.android.gms.common.GoogleApiAvailability;
import com.google.android.gms.common.GoogleSignatureVerifier;
import com.google.android.gms.location.LocationCallback;
import com.google.android.gms.location.LocationRequest;
import com.google.android.gms.location.LocationResult;
import com.google.android.gms.location.LocationServices;
import com.google.android.gms.location.Priority;
import com.google.android.gms.maps.CameraUpdateFactory;
import com.google.android.gms.maps.GoogleMap;
import com.google.android.gms.maps.GoogleMapOptions;
import com.google.android.gms.maps.MapView;
import com.google.android.gms.maps.model.CameraPosition;
import com.google.android.gms.maps.model.LatLng;
import com.google.android.gms.maps.model.MarkerOptions;
import com.google.android.gms.security.ProviderInstaller;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/** Uses Google Play services through Google's libraries and logs what works, one line each. The script sets the place. */
public class Check extends Activity {
    static final LatLng PLACE = new LatLng(52.2297, 21.0122);
    final Handler later = new Handler(Looper.getMainLooper());
    final Set<String> open = new HashSet<>(Arrays.asList("location", "map", "map moves", "security provider", "address"));
    MapView map;

    void ok(String what, String detail) { Log.i("dcecheck", "ok    " + what + ": " + detail); finished(what); }
    void fail(String what, String detail) { Log.i("dcecheck", "FAIL  " + what + ": " + detail); finished(what); }
    void check(String what, boolean good, String detail) { if (good) ok(what, detail); else fail(what, detail); }
    void finished(String what) { if (open.remove(what) && open.isEmpty()) Log.i("dcecheck", "done"); }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        if (getIntent().hasExtra("signin")) {    // to look at: adb shell am start -n dce.google/.Check --ez signin true
            map = new MapView(this);
            startActivityForResult(GoogleSignIn.getClient(this, GoogleSignInOptions.DEFAULT_SIGN_IN).getSignInIntent(), 1);
            return;
        }
        int answer = GoogleApiAvailability.getInstance().isGooglePlayServicesAvailable(this);
        check("Play services", answer == ConnectionResult.SUCCESS, GoogleApiAvailability.getInstance().getErrorString(answer));
        var google = GoogleSignatureVerifier.getInstance(this);
        check("signed by Google", google.isPackageGoogleSigned("com.google.android.gms") && google.isPackageGoogleSigned("com.android.vending"), "for microG's two apps");
        check("the rule is narrow", !google.isPackageGoogleSigned(getPackageName()) && !hasGoogles(getPackageName()), "this app asks for Google's signature, too");
        Intent signIn = GoogleSignIn.getClient(this, GoogleSignInOptions.DEFAULT_SIGN_IN).getSignInIntent();
        check("sign-in", getPackageManager().resolveActivity(signIn, 0) != null, "there is somebody to ask");
        location();
        address();
        map();
        long from = SystemClock.elapsedRealtime();
        ProviderInstaller.installIfNeededAsync(this, new ProviderInstaller.ProviderInstallListener() {
            @Override public void onProviderInstalled() { ok("security provider", java.security.Security.getProviders()[0] + ", " + (SystemClock.elapsedRealtime() - from) + " ms"); }
            @Override public void onProviderInstallFailed(int error, Intent fix) { fail("security provider", "error " + error); }
        });
        later.postDelayed(() -> { for (String what : open.toArray(new String[0])) fail(what, "no answer in 40 s"); }, 40000);
    }

    boolean hasGoogles(String name) {
        try {
            return signers(name)[0].equals(signers("com.google.android.gms")[0]);
        } catch (PackageManager.NameNotFoundException e) { return false; }
    }
    Signature[] signers(String name) throws PackageManager.NameNotFoundException {    // two ways to ask, the new one since Android 9
        Signature[] old = getPackageManager().getPackageInfo(name, PackageManager.GET_SIGNATURES).signatures;
        if (Build.VERSION.SDK_INT < 28) return old;
        Signature[] now = getPackageManager().getPackageInfo(name, PackageManager.GET_SIGNING_CERTIFICATES).signingInfo.getApkContentsSigners();
        check("both ways to ask agree", Arrays.equals(old, now), name);
        return now;
    }

    void location() {
        var client = LocationServices.getFusedLocationProviderClient(this);
        long from = SystemClock.elapsedRealtime();
        client.requestLocationUpdates(new LocationRequest.Builder(Priority.PRIORITY_HIGH_ACCURACY, 500).build(), new LocationCallback() {
            @Override public void onLocationResult(LocationResult result) {
                Location l = result.getLastLocation();
                float[] away = new float[1];
                Location.distanceBetween(l.getLatitude(), l.getLongitude(), PLACE.latitude, PLACE.longitude, away);
                if (away[0] > 100) return;    // an older one
                client.removeLocationUpdates(this);
                ok("location", l.getLatitude() + ", " + l.getLongitude() + " after " + (SystemClock.elapsedRealtime() - from) + " ms");
            }
        }, Looper.getMainLooper()).addOnFailureListener(e -> fail("location", e.toString()));
    }

    void map() {
        long from = SystemClock.elapsedRealtime();
        map = new MapView(this, new GoogleMapOptions().camera(CameraPosition.fromLatLngZoom(PLACE, 14)));
        map.onCreate(null);
        setContentView(map);
        map.getMapAsync(m -> {
            m.addMarker(new MarkerOptions().position(PLACE).title("here"));
            m.setOnMapLoadedCallback(() -> m.snapshot(picture -> picture(m, picture, SystemClock.elapsedRealtime() - from)));
        });
    }

    void picture(GoogleMap m, Bitmap b, long ms) {
        if (b == null) { fail("map", "no picture"); fail("map moves", "no map"); return; }
        var colors = new HashSet<Integer>();
        for (int y = 0; y < b.getHeight(); y += 7) for (int x = 0; x < b.getWidth(); x += 7) colors.add(b.getPixel(x, y));
        check("map", colors.size() > 20, b.getWidth() + "x" + b.getHeight() + " with " + colors.size() + " colors after " + ms + " ms");
        int[] steps = {0};
        m.setOnCameraMoveListener(() -> steps[0]++);
        m.animateCamera(CameraUpdateFactory.newLatLngZoom(new LatLng(PLACE.latitude + 0.01, PLACE.longitude), 15), 3000, null);
        later.postDelayed(() -> check("map moves", steps[0] > 30, steps[0] / 3 + " steps a second"), 3500);
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        Log.i("dcecheck", "sign-in ended: " + GoogleSignIn.getSignedInAccountFromIntent(data).getException());
    }

    void address() {
        if (!Geocoder.isPresent()) { fail("address", "Android has nobody to ask"); return; }
        if (Build.VERSION.SDK_INT < 33) {
            new Thread(() -> {
                try {
                    List<Address> list = null;
                    for (int i = 0; list == null; i++)    // right after its start, Android hasn't found microG yet
                        try { list = new Geocoder(this).getFromLocation(PLACE.latitude, PLACE.longitude, 1); }
                        catch (java.io.IOException e) { if (i == 10 || !e.toString().contains("not Available")) throw e; SystemClock.sleep(500); }
                    found(list);
                } catch (java.io.IOException e) {
                    // Android 7 doesn't know the authority behind OpenStreetMap's certificate. A phone with it says the same
                    boolean asOnPhones = Build.VERSION.SDK_INT < 26 && e.toString().contains("Trust anchor");
                    later.post(() -> check("address", asOnPhones, e.toString()));
                }
            }).start();
            return;
        }
        new Geocoder(this).getFromLocation(PLACE.latitude, PLACE.longitude, 1, new Geocoder.GeocodeListener() {
            @Override public void onGeocode(List<Address> list) { found(list); }
            @Override public void onError(String error) { fail("address", error); }
        });
    }
    void found(List<Address> list) { later.post(() -> check("address", !list.isEmpty(), list.isEmpty() ? "nothing found" : list.get(0).getAddressLine(0))); }

    @Override protected void onStart() { super.onStart(); map.onStart(); }
    @Override protected void onResume() { super.onResume(); map.onResume(); }
    @Override protected void onPause() { map.onPause(); super.onPause(); }
    @Override protected void onStop() { map.onStop(); super.onStop(); }
}
