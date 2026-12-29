package dce.camera;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.HardwareRenderer;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.RenderNode;
import android.hardware.HardwareBuffer;
import android.media.Image;
import android.media.ImageReader;
import java.nio.ByteOrder;
import java.nio.IntBuffer;
import java.util.Random;

/** Many shapes at once, as Android's screens draw them with OpenGL, against the same picture drawn without it. */
class Shapes {
    static final int W = 720, H = 1000;

    static void draw(Canvas c) {
        Random r = new Random(1);
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        c.drawColor(0xfff0f0f0);
        for (int i = 0; i < 90; i++) {
            float x = r.nextInt(W), y = r.nextInt(H), w = 40 + r.nextInt(400), h = 40 + r.nextInt(400);
            p.setColor(r.nextInt() | 0x30000000);
            if (i % 3 == 0) c.drawCircle(x, y, w / 3, p);
            else if (i % 3 == 1) c.drawRoundRect(x, y, x + w, y + h, 30, 30, p);
            else {
                Path t = new Path();
                t.moveTo(x, y);
                t.cubicTo(x + w, y, x, y + h, x + w, y + h);
                t.lineTo(x, y + h);
                c.drawPath(t, p);
            }
        }
    }

    /** How many pixels are clearly different */
    static int wrong() throws Exception {
        ImageReader to = ImageReader.newInstance(W, H, PixelFormat.RGBA_8888, 2, HardwareBuffer.USAGE_CPU_READ_OFTEN | HardwareBuffer.USAGE_GPU_COLOR_OUTPUT);
        HardwareRenderer with = new HardwareRenderer();
        RenderNode node = new RenderNode("shapes");
        node.setPosition(0, 0, W, H);
        draw(node.beginRecording());
        node.endRecording();
        with.setSurface(to.getSurface());
        with.setContentRoot(node);
        with.start();
        with.createRenderRequest().setWaitForPresent(true).syncAndDraw();
        Image image = null;
        for (int i = 0; i < 500 && (image = to.acquireNextImage()) == null; i++) Thread.sleep(10);
        if (image == null) throw new Exception("no picture");
        Bitmap without = Bitmap.createBitmap(W, H, Bitmap.Config.ARGB_8888);
        draw(new Canvas(without));
        Image.Plane plane = image.getPlanes()[0];
        IntBuffer pixels = plane.getBuffer().order(ByteOrder.nativeOrder()).asIntBuffer();
        int n = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            int a = pixels.get(y * plane.getRowStride() / 4 + x), b = without.getPixel(x, y);  // red is a's lowest byte, and b's third
            if (Math.abs((a & 255) - (b >> 16 & 255)) > 60 || Math.abs((a >> 8 & 255) - (b >> 8 & 255)) > 60 || Math.abs((a >> 16 & 255) - (b & 255)) > 60) n++;
        }
        image.close();
        with.destroy();
        to.close();
        return n;
    }
}
