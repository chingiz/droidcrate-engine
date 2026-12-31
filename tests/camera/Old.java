package dce.camera;

import android.graphics.*;
import android.hardware.Camera;
import java.util.*;
import java.util.concurrent.*;

/** The camera as apps used it before Android 5, and as many still do: android.hardware.Camera. */
@SuppressWarnings("deprecation")
class Old {
    static void check(int id, android.os.Handler handler) throws Exception {
        String name = (id == 0 ? "back" : "front") + ", the old way: ";
        CompletableFuture<Camera> opened = new CompletableFuture<>();    // its answers come on the thread that opens it
        handler.post(() -> { try { opened.complete(Camera.open(id)); } catch (Throwable t) { opened.completeExceptionally(t); } });
        Camera c = opened.get(5, TimeUnit.SECONDS);
        SurfaceTexture texture = new SurfaceTexture(false);
        try {
            Camera.Parameters p = c.getParameters();
            List<String> sizes = new ArrayList<>(); for (Camera.Size s : p.getSupportedPreviewSizes()) sizes.add(s.width + "x" + s.height);
            p.setPreviewSize(640, 480); p.setPictureSize(1280, 960); p.setRotation(id == 0 ? 90 : 270);
            c.setParameters(p); c.setPreviewTexture(texture);
            Set<Integer> seen = Collections.synchronizedSet(new HashSet<>()); int[] n = {0, 0};
            c.setPreviewCallback((bytes, x) -> { n[0]++; n[1] = bytes.length; seen.add(Arrays.hashCode(bytes)); });
            c.startPreview(); Thread.sleep(1500);
            Check.say(name + "about 30 pictures a second", n[0] > 25 && n[0] < 55 && n[1] == 640 * 480 * 3 / 2 && seen.size() > n[0] / 2, n[0] + " in 1.5 s, " + seen.size() + " different ones, sizes " + sizes);
            CompletableFuture<Boolean> sharp = new CompletableFuture<>(); c.autoFocus((ok, x) -> sharp.complete(ok)); sharp.get(3, TimeUnit.SECONDS);
            CompletableFuture<byte[]> photo = new CompletableFuture<>(); c.takePicture(null, null, (bytes, x) -> photo.complete(bytes));
            byte[] bytes = photo.get(5, TimeUnit.SECONDS); Bitmap m = BitmapFactory.decodeByteArray(bytes, 0, bytes.length);
            Check.say(name + "a photo", m != null && m.getWidth() * m.getHeight() == 1280 * 960, "" + m);
        } finally { c.setPreviewCallback(null); c.release(); texture.release(); }
    }
}
