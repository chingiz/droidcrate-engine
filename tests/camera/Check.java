package dce.camera;

import android.app.Activity;
import android.graphics.*;
import android.graphics.SurfaceTexture;
import android.hardware.camera2.*;
import android.media.*;
import android.os.*;
import android.util.Log;
import android.view.Surface;
import java.io.File;
import java.io.FileOutputStream;
import java.nio.ByteBuffer;
import java.util.*;
import java.util.concurrent.*;

/**
 * Shared storage, sound, the internet, both cameras with three streams at once, a JPEG, and a video that is recorded and read
 * again. Where there are no cameras, the video shows a drawing.
 */
public class Check extends Activity {
    static void say(String name, boolean ok, String more) { Log.i("dcecheck", (ok ? "ok    " : "FAIL  ") + name + (ok ? "" : "  " + more)); }
    static HandlerThread thread;
    static Handler handler;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        thread = new HandlerThread("camera"); thread.start(); handler = new Handler(thread.getLooper());
        Thread bluetooth = new Thread(() -> {
            if (getIntent().hasExtra("bluetooth")) try { Bluetooth.check(this, getIntent().hasExtra("longer")); } catch (Throwable t) { say("bluetooth", false, Log.getStackTraceString(t)); }
        });
        bluetooth.start();
        new Thread(() -> {
            if (getIntent().hasExtra("only")) try { bluetooth.join(); Log.i("dcecheck", "done"); return; } catch (InterruptedException t) { }
            if (getIntent().hasExtra("videos")) try { videos(getIntent().getIntExtra("videos", 12)); Log.i("dcecheck", "done"); return; } catch (Throwable t) { say("videos", false, Log.getStackTraceString(t)); return; }
            for (int i = getIntent().getIntExtra("old", 0); i > 0; i--) {   // --ei old N: N times only this, for a rare failure
                try { Old.check(i & 1, handler); } catch (Throwable t) { say("camera " + (i & 1) + ", the old way", false, Log.getStackTraceString(t)); }
                if (i == 1) { Log.i("dcecheck", "done"); return; }
            }
            try { storage(); } catch (Throwable t) { say("storage", false, Log.getStackTraceString(t)); }
            try { sound(); } catch (Throwable t) { say("sound", false, Log.getStackTraceString(t)); }
            try { internet(); } catch (Throwable t) { say("internet", false, Log.getStackTraceString(t)); }
            if (cameras()) for (String id : new String[] {"0", "1"}) try { camera(id); } catch (Throwable t) { say("camera " + id, false, Log.getStackTraceString(t)); }
            if (cameras()) for (int id : new int[] {0, 1}) try { Old.check(id, handler); } catch (Throwable t) { say("camera " + id + ", the old way", false, Log.getStackTraceString(t)); }
            try { video(); } catch (Throwable t) { say("video", false, Log.getStackTraceString(t)); }
            if (android.os.Build.VERSION.SDK_INT >= 29) try { int n = Shapes.wrong(); say("many shapes at once", n < 1500, n + " wrong pixels"); } catch (Throwable t) { say("many shapes at once", false, Log.getStackTraceString(t)); }
            try { colors(); } catch (Throwable t) { say("colors", false, Log.getStackTraceString(t)); }
            try { size(); } catch (Throwable t) { say("the size of the disk", false, Log.getStackTraceString(t)); }
            try { webgl(); } catch (Throwable t) { say("webgl", false, Log.getStackTraceString(t)); }
            try { bluetooth.join(); } catch (InterruptedException t) { }
            Log.i("dcecheck", "done");
        }).start();
    }

    void storage() throws Exception {
        say("shared storage is mounted", Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState()), Environment.getExternalStorageState());
        File own = getExternalFilesDir(null);
        say("an app has its folder there", own != null && own.isDirectory(), "" + own);
        File f = new File(own, "a.txt");
        try (FileOutputStream o = new FileOutputStream(f)) {
            o.write(5);
            String at = android.system.Os.readlink("/proc/self/fd/" + ParcelFileDescriptor.dup(o.getFD()).detachFd());
            say("an open file has the name that apps know", at.equals(f.getPath().replace("/sdcard", "/storage/emulated/0")), at);
        }
        say("and can be read again", f.length() == 1, "" + f.length());
        android.content.ContentValues v = new android.content.ContentValues();
        v.put("_display_name", "dce-test.png"); v.put("mime_type", "image/png");
        android.net.Uri u = getContentResolver().insert(android.provider.MediaStore.Images.Media.EXTERNAL_CONTENT_URI, v);
        try (java.io.OutputStream o = getContentResolver().openOutputStream(u)) { Bitmap.createBitmap(4, 4, Bitmap.Config.ARGB_8888).compress(Bitmap.CompressFormat.PNG, 100, o); }
        say("a picture can be added to the gallery", getContentResolver().delete(u, null, null) == 1, "" + u);
    }

    static long round(long size) { long n = 1, unit = 1; while (n * unit < size) if ((n <<= 1) > 512) { n = 1; unit *= 1000; } return n * unit; }
    /** Settings adds the size of Android's own files, and rounds. */
    void size() throws Exception {
        if (Build.VERSION.SDK_INT < 26) return;
        long said = getSystemService(android.app.usage.StorageStatsManager.class).getTotalBytes(android.os.storage.StorageManager.UUID_DEFAULT), disk = new File("/data").getTotalSpace();
        say("the size of the disk", said >= disk && (said <= round(disk) || said <= round(disk + (8L << 30))), said + " for " + disk);
    }

    /** A page that draws by WebGL (tests/webgl.html) */
    void webgl() throws Exception {
        CompletableFuture<String> f = new CompletableFuture<>();
        runOnUiThread(() -> {
            android.webkit.WebView w = new android.webkit.WebView(this);
            w.getSettings().setJavaScriptEnabled(true);
            w.setWebChromeClient(new android.webkit.WebChromeClient() {
                @Override public boolean onConsoleMessage(android.webkit.ConsoleMessage m) { f.complete(m.message()); return true; }
            });
            setContentView(w); w.loadUrl("file:///android_asset/webgl.html");
        });
        String got = f.get(20, TimeUnit.SECONDS);
        say("a page draws by WebGL", got.matches(".*WebGL draws: middle 12[78] 12[78] 102, corner 2[56] 2[56] 51, error 0.*"), got);
    }

    /** Sound comes and goes at its own speed: players show their pictures by that clock. */
    void sound() throws Exception {
        int rate = 44100, size = AudioTrack.getMinBufferSize(rate, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT);
        AudioTrack t = new AudioTrack(AudioManager.STREAM_MUSIC, rate, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT, size, AudioTrack.MODE_STREAM);
        t.play();
        long start = System.nanoTime(); byte[] some = new byte[4 * rate / 10];
        for (int i = 0; i < 15; i++) t.write(some, 0, some.length);
        long ms = (System.nanoTime() - start) / 1000000; int heard = t.getPlaybackHeadPosition();
        t.release();
        say("sound plays, as fast as it should", ms > 1000 && ms < 1700 && heard > rate / 2 && heard < rate * 3 / 2, ms + " ms, " + heard + " heard");
        AudioRecord r = new AudioRecord(MediaRecorder.AudioSource.MIC, 16000, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT, 32000);
        r.startRecording(); start = System.nanoTime(); some = new byte[32000];
        int n = 0; while (n >= 0 && n < some.length) { int k = r.read(some, n, some.length - n); n = k <= 0 ? -1 : n + k; }
        ms = (System.nanoTime() - start) / 1000000; r.release();
        say("and is recorded", n == some.length && ms > 700 && ms < 1500, n + " in " + ms + " ms");
    }

    void internet() throws Exception {
        java.net.HttpURLConnection c = (java.net.HttpURLConnection) new java.net.URL("https://www.google.com/generate_204").openConnection();
        c.setConnectTimeout(5000); c.setReadTimeout(5000);
        say("a page of the internet", c.getResponseCode() == 204, "" + c.getResponseCode());
    }

    boolean cameras() { try { return getSystemService(CameraManager.class).getCameraIdList().length > 0; } catch (Exception e) { return false; } }
    CameraDevice open(String id) throws Exception {
        CompletableFuture<CameraDevice> f = new CompletableFuture<>();
        getSystemService(CameraManager.class).openCamera(id, new CameraDevice.StateCallback() {
            @Override public void onOpened(CameraDevice d) { f.complete(d); }
            @Override public void onDisconnected(CameraDevice d) { f.completeExceptionally(new Exception("disconnected")); }
            @Override public void onError(CameraDevice d, int e) { f.completeExceptionally(new Exception("error " + e)); }
        }, handler);
        return f.get(5, TimeUnit.SECONDS);
    }
    static CameraCaptureSession session(CameraDevice d, List<Surface> to) throws Exception {
        CompletableFuture<CameraCaptureSession> f = new CompletableFuture<>();
        d.createCaptureSession(to, new CameraCaptureSession.StateCallback() {
            @Override public void onConfigured(CameraCaptureSession s) { f.complete(s); }
            @Override public void onConfigureFailed(CameraCaptureSession s) { f.completeExceptionally(new Exception("not configured")); }
        }, handler);
        return f.get(5, TimeUnit.SECONDS);
    }

    static int apart(int a, int b) { return Math.abs(Color.red(a) - Color.red(b)) + Math.abs(Color.green(a) - Color.green(b)) + Math.abs(Color.blue(a) - Color.blue(b)); }
    void camera(String id) throws Exception {
        String name = id.equals("0") ? "back: " : "front: ";
        CameraDevice d = open(id);
        SurfaceTexture texture = new SurfaceTexture(false); texture.setDefaultBufferSize(1280, 960);
        ImageReader yuv = ImageReader.newInstance(640, 480, ImageFormat.YUV_420_888, 3), jpeg = ImageReader.newInstance(1920, 1440, ImageFormat.JPEG, 2);
        Surface preview = new Surface(texture);
        List<Long> times = Collections.synchronizedList(new ArrayList<>());
        Set<Integer> seen = Collections.synchronizedSet(new HashSet<>());
        long[] age = {0};
        yuv.setOnImageAvailableListener(r -> {
            try (Image i = r.acquireLatestImage()) {
                if (i == null) return;
                times.add(i.getTimestamp()); age[0] = System.nanoTime() - i.getTimestamp();
                ByteBuffer y = i.getPlanes()[0].getBuffer(); byte[] all = new byte[y.remaining()]; y.get(all);
                seen.add(Arrays.hashCode(all));
            }
        }, handler);
        CameraCaptureSession s = session(d, Arrays.asList(preview, yuv.getSurface(), jpeg.getSurface()));
        CaptureRequest.Builder q = d.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW);
        q.addTarget(preview); q.addTarget(yuv.getSurface());
        s.setRepeatingRequest(q.build(), null, handler);
        Thread.sleep(2000);
        say(name + "about 30 pictures a second", times.size() > 45 && times.size() < 70, times.size() + " in 2 s");
        say(name + "they move", seen.size() > times.size() / 2, seen.size() + " different ones");
        say(name + "their times are of the usual clock", age[0] > 0 && age[0] < 500_000_000L, age[0] + " ns old");
        CompletableFuture<byte[]> photo = new CompletableFuture<>();
        jpeg.setOnImageAvailableListener(r -> { try (Image i = r.acquireNextImage()) { ByteBuffer p = i.getPlanes()[0].getBuffer(); byte[] all = new byte[p.remaining()]; p.get(all); photo.complete(all); } }, handler);
        CaptureRequest.Builder p = d.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE);
        int angle = id.equals("0") ? 90 : 270;
        p.addTarget(jpeg.getSurface()); p.set(CaptureRequest.JPEG_ORIENTATION, angle); p.set(CaptureRequest.JPEG_THUMBNAIL_SIZE, new android.util.Size(160, 120));
        s.capture(p.build(), null, handler);
        byte[] bytes = photo.get(5, TimeUnit.SECONDS);
        Bitmap m = BitmapFactory.decodeByteArray(bytes, 0, bytes.length);
        ExifInterface exif = new ExifInterface(new java.io.ByteArrayInputStream(bytes));
        int turned = exif.getAttributeInt("Orientation", 0);
        say(name + "a photo", m != null && m.getWidth() == 1920 && m.getHeight() == 1440 && turned == (angle == 90 ? 6 : 8), m + ", orientation " + turned);
        byte[] small = exif.getThumbnail(); Bitmap t = small == null ? null : BitmapFactory.decodeByteArray(small, 0, small.length);
        // The same picture: its middle, and somewhere else
        int far = 255 * 3; if (m != null && t != null && t.getWidth() == 160 && t.getHeight() == 120) far = Math.max(apart(m.getPixel(960, 100), t.getPixel(80, 8)), apart(m.getPixel(100, 1300), t.getPixel(8, 108)));
        say(name + "a small one inside", far < 40, t + ", " + far + " apart");
        try (FileOutputStream o = new FileOutputStream(new File(getExternalFilesDir(null), "photo" + id + ".jpg"))) { o.write(bytes); }
        d.close();
        // Only now: Android takes away what nobody mentions any more, also while the camera still uses it
        yuv.close(); jpeg.close(); preview.release(); texture.release();
    }

    void video() throws Exception {
        File f = new File(getExternalFilesDir(null), "video.mp4");
        boolean cameras = cameras();
        if (cameras) {
            CamcorderProfile known = CamcorderProfile.get(0, CamcorderProfile.QUALITY_HIGH);
            say("recording profiles", known != null && known.videoFrameHeight == 1080, "" + known);
        }
        MediaRecorder r = new MediaRecorder();
        r.setAudioSource(MediaRecorder.AudioSource.MIC); r.setVideoSource(MediaRecorder.VideoSource.SURFACE);
        r.setOutputFormat(MediaRecorder.OutputFormat.MPEG_4);
        r.setVideoEncoder(MediaRecorder.VideoEncoder.H264); r.setAudioEncoder(MediaRecorder.AudioEncoder.AAC);
        r.setVideoSize(1280, 720); r.setVideoFrameRate(30); r.setVideoEncodingBitRate(4_000_000);
        r.setOutputFile(f.getPath()); r.prepare();
        CameraDevice d = cameras ? open("0") : null;
        if (cameras) {
            CameraCaptureSession s = session(d, Arrays.asList(r.getSurface()));
            CaptureRequest.Builder q = d.createCaptureRequest(CameraDevice.TEMPLATE_RECORD);
            q.addTarget(r.getSurface());
            s.setRepeatingRequest(q.build(), null, handler);
            r.start(); Thread.sleep(2500);
        } else {
            r.start();
            Surface to = r.getSurface();
            Paint white = new Paint(); white.setColor(Color.WHITE);
            for (long end = System.nanoTime() + 2_500_000_000L, i = 0; System.nanoTime() < end; i++) {
                Canvas c = to.lockHardwareCanvas();
                c.drawRGB(40, 40, 40); c.drawRect(300 + i, 200, 900 + i, 500, white);
                to.unlockCanvasAndPost(c);
                Thread.sleep(20);
            }
        }
        r.stop(); r.release(); if (d != null) d.close();
        MediaMetadataRetriever m = new MediaMetadataRetriever(); m.setDataSource(f.getPath());
        long ms = Long.parseLong(m.extractMetadata(MediaMetadataRetriever.METADATA_KEY_DURATION));
        boolean heard = "yes".equals(m.extractMetadata(MediaMetadataRetriever.METADATA_KEY_HAS_AUDIO));
        say("a video with sound, as long as it took", ms > 1500 && ms < 4000 && heard, ms + " ms");
        Bitmap still = m.getFrameAtTime(1_000_000);
        int light = 0;  // the word, on dark grey
        if (still != null) for (int x = 0; x < still.getWidth(); x += 4) for (int y = 0; y < still.getHeight(); y += 4) if (Color.green(still.getPixel(x, y)) > 200) light++;
        int corner = still == null ? 0 : still.getPixel(3, 3);
        say("a picture of it can be shown", still != null && (getIntent().getBooleanExtra("live", false) || light > 200 && Color.red(corner) < 60 && Math.abs(Color.red(corner) - Color.blue(corner)) < 12),
            still + ", " + light + " light, corner " + Integer.toHexString(corner));
    }

    /** Many short videos of different sizes and what they show: a white field that moves over dark grey. */
    void videos(int rounds) throws Exception {
        int[][] sizes = {{176, 144}, {320, 240}, {640, 480}, {720, 1280}, {1280, 720}, {1920, 1080}};
        for (int n = 0; n < rounds; n++) {
            int w = sizes[n % sizes.length][0], h = sizes[n % sizes.length][1];
            File f = new File(getExternalFilesDir(null), "video-" + n + ".mp4");
            MediaRecorder r = new MediaRecorder();
            r.setAudioSource(MediaRecorder.AudioSource.MIC); r.setVideoSource(MediaRecorder.VideoSource.SURFACE);
            r.setOutputFormat(MediaRecorder.OutputFormat.MPEG_4);
            r.setVideoEncoder(MediaRecorder.VideoEncoder.H264); r.setAudioEncoder(MediaRecorder.AudioEncoder.AAC);
            r.setVideoSize(w, h); r.setVideoFrameRate(30); r.setVideoEncodingBitRate(4 * w * h + 200_000);
            r.setOutputFile(f.getPath()); r.prepare(); r.start();
            Surface to = r.getSurface();
            Paint white = new Paint(); white.setColor(Color.WHITE);
            for (long end = System.nanoTime() + 1_300_000_000L, i = 0; System.nanoTime() < end; i++) {
                Canvas c = to.lockHardwareCanvas();
                c.drawRGB(40, 40, 40); c.drawRect(w / 8 + i, h / 4, w / 2 + i, h * 3 / 4, white);
                to.unlockCanvasAndPost(c);
                Thread.sleep(20);
            }
            r.stop(); r.release();
            MediaMetadataRetriever m = new MediaMetadataRetriever(); m.setDataSource(f.getPath());
            Bitmap still = m.getFrameAtTime(800_000, MediaMetadataRetriever.OPTION_CLOSEST);
            int light = 0, dark = 0, all = 0;
            if (still != null) for (int x = 0; x < still.getWidth(); x += 2) for (int y = 0; y < still.getHeight(); y += 2) {
                int g = Color.green(still.getPixel(x, y)); all++;
                if (g > 220) light++; else if (g > 20 && g < 60) dark++;
            }
            say("video " + n + ", " + w + " x " + h, still != null && still.getWidth() == w && Math.abs(light * 100.0 / all - 18.75) < 1.5 && (light + dark) * 100.0 / all > 96,
                still == null ? "no picture" : String.format("%.1f %% light, %.1f %% dark", light * 100.0 / all, dark * 100.0 / all));
            m.release();
        }
    }

    /** What apps draw with OpenGL has the right colors, whichever way a picture is stored. */
    void colors() throws Exception {
        Colors c = new Colors(handler);
        try {
            int left = Color.rgb(220, 110, 30), right = Color.rgb(40, 90, 200);
            // Android 10 has this ImageWriter, too, but forgets the format
            if (Build.VERSION.SDK_INT >= 30) for (int kind : new int[] {ImageFormat.YUV_420_888, ImageFormat.YV12}) {
                int[] p = c.halves(kind, left, right);
                int a = p == null ? 0 : p[60 * Colors.W + 40], b = p == null ? 0 : p[180 * Colors.W + 280];
                say("OpenGL draws " + (kind == ImageFormat.YV12 ? "YV12" : "YUV 420") + " in its colors", Colors.near(a, left) && Colors.near(b, right), Integer.toHexString(a) + " " + Integer.toHexString(b));
            }
            boolean live = getIntent().getBooleanExtra("live", false);
            c.texture.setDefaultBufferSize(1280, 960);
            Surface to = new Surface(c.texture);
            int[] p = null;
            if (cameras()) {
                CameraDevice d = open("0");
                CameraCaptureSession s = session(d, Arrays.asList(to));
                CaptureRequest.Builder q = d.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW); q.addTarget(to);
                s.setRepeatingRequest(q.build(), null, handler);
                for (int i = 0; i < 5; i++) p = c.draw();
                say("and the camera", word(p, live), about(p));
                d.close(); Thread.sleep(300);
            }
            MediaPlayer m = new MediaPlayer(); m.setDataSource(new File(getExternalFilesDir(null), "video.mp4").getPath());
            m.setSurface(to); m.prepare(); m.start();
            // Every picture is taken, as apps do: Android 10's decoder gives up if nobody takes one for 0.2 s
            int seen = 0;
            for (long end = System.nanoTime() + 1_200_000_000L; System.nanoTime() < end && (p = c.draw()) != null; ) seen++;
            say("OpenGL shows a video", word(p, live) && seen > 15, seen + " pictures, " + about(p));
            m.release(); to.release();
        } finally { c.close(); }
    }
    /** The word on dark grey */
    static boolean word(int[] p, boolean live) {
        if (p == null || live) return p != null;
        int light = 0; for (int x : p) if (Color.green(x) > 200) light++;
        return light > 300 && Color.red(p[3]) < 60 && Math.abs(Color.red(p[3]) - Color.blue(p[3])) < 12 && Math.abs(Color.red(p[3]) - Color.green(p[3])) < 12;
    }
    static String about(int[] p) {
        if (p == null) return "no picture";
        int light = 0; for (int x : p) if (Color.green(x) > 200) light++;
        return light + " light, corner " + Integer.toHexString(p[3]);
    }
}
