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

/** Both cameras with three streams at once, a JPEG, shared storage, and a video that is recorded and read again. */
public class Check extends Activity {
    static void say(String name, boolean ok, String more) { Log.i("dcecheck", (ok ? "ok    " : "FAIL  ") + name + (ok ? "" : "  " + more)); }
    static HandlerThread thread;
    static Handler handler;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        thread = new HandlerThread("camera"); thread.start(); handler = new Handler(thread.getLooper());
        new Thread(() -> {
            try { storage(); } catch (Throwable t) { say("storage", false, Log.getStackTraceString(t)); }
            for (String id : new String[] {"0", "1"}) try { camera(id); } catch (Throwable t) { say("camera " + id, false, Log.getStackTraceString(t)); }
            try { video(); } catch (Throwable t) { say("video", false, Log.getStackTraceString(t)); }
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
        p.addTarget(jpeg.getSurface()); p.set(CaptureRequest.JPEG_ORIENTATION, angle);
        s.capture(p.build(), null, handler);
        byte[] bytes = photo.get(5, TimeUnit.SECONDS);
        Bitmap m = BitmapFactory.decodeByteArray(bytes, 0, bytes.length);
        int turned = new ExifInterface(new java.io.ByteArrayInputStream(bytes)).getAttributeInt("Orientation", 0);
        say(name + "a photo", m != null && m.getWidth() == 1920 && m.getHeight() == 1440 && turned == (angle == 90 ? 6 : 8), m + ", orientation " + turned);
        try (FileOutputStream o = new FileOutputStream(new File(getExternalFilesDir(null), "photo" + id + ".jpg"))) { o.write(bytes); }
        d.close();
    }

    void video() throws Exception {
        File f = new File(getExternalFilesDir(null), "video.mp4");
        CamcorderProfile known = CamcorderProfile.get(0, CamcorderProfile.QUALITY_HIGH);
        say("recording profiles", known != null && known.videoFrameHeight == 1080, "" + known);
        MediaRecorder r = new MediaRecorder(this);
        r.setAudioSource(MediaRecorder.AudioSource.MIC); r.setVideoSource(MediaRecorder.VideoSource.SURFACE);
        r.setOutputFormat(MediaRecorder.OutputFormat.MPEG_4);
        r.setVideoEncoder(MediaRecorder.VideoEncoder.H264); r.setAudioEncoder(MediaRecorder.AudioEncoder.AAC);
        r.setVideoSize(1280, 720); r.setVideoFrameRate(30); r.setVideoEncodingBitRate(4_000_000);
        r.setOutputFile(f); r.prepare();
        CameraDevice d = open("0");
        CameraCaptureSession s = session(d, Arrays.asList(r.getSurface()));
        CaptureRequest.Builder q = d.createCaptureRequest(CameraDevice.TEMPLATE_RECORD);
        q.addTarget(r.getSurface());
        s.setRepeatingRequest(q.build(), null, handler);
        r.start(); Thread.sleep(2500); r.stop(); r.release(); d.close();
        MediaMetadataRetriever m = new MediaMetadataRetriever(); m.setDataSource(f.getPath());
        long ms = Long.parseLong(m.extractMetadata(MediaMetadataRetriever.METADATA_KEY_DURATION));
        say("a video with sound, as long as it took", ms > 1500 && ms < 4000 && "yes".equals(m.extractMetadata(MediaMetadataRetriever.METADATA_KEY_HAS_AUDIO)), ms + " ms");
        Bitmap still = m.getFrameAtTime(1_000_000);
        int light = 0;  // the word, on dark grey
        if (still != null) for (int x = 0; x < still.getWidth(); x += 4) for (int y = 0; y < still.getHeight(); y += 4) if (Color.green(still.getPixel(x, y)) > 200) light++;
        int corner = still == null ? 0 : still.getPixel(3, 3);
        say("a picture of it can be shown", still != null && (getIntent().getBooleanExtra("live", false) || light > 200 && Color.red(corner) < 60 && Math.abs(Color.red(corner) - Color.blue(corner)) < 12),
            still + ", " + light + " light, corner " + Integer.toHexString(corner));
    }
}
