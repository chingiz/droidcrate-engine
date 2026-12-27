package dce.camera;

import android.graphics.Color;
import android.graphics.SurfaceTexture;
import android.media.Image;
import android.media.ImageWriter;
import android.opengl.*;
import android.os.Handler;
import android.view.Surface;
import java.nio.*;
import java.util.concurrent.*;

/** Draws what a camera or a video gives, with OpenGL as an app does, and looks at the result. */
class Colors {
    static final int W = 320, H = 240;
    final EGLDisplay display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
    final EGLContext context;
    final EGLSurface surface;
    final SurfaceTexture texture;
    private final Semaphore pictures = new Semaphore(0);

    Colors(Handler handler) {
        int[] n = new int[2];
        EGL14.eglInitialize(display, n, 0, n, 1);
        EGLConfig[] c = new EGLConfig[1];
        EGL14.eglChooseConfig(display, new int[]{EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT, EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT,
            EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8, EGL14.EGL_ALPHA_SIZE, 8, EGL14.EGL_NONE}, 0, c, 0, 1, n, 0);
        context = EGL14.eglCreateContext(display, c[0], EGL14.EGL_NO_CONTEXT, new int[]{EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE}, 0);
        surface = EGL14.eglCreatePbufferSurface(display, c[0], new int[]{EGL14.EGL_WIDTH, W, EGL14.EGL_HEIGHT, H, EGL14.EGL_NONE}, 0);
        EGL14.eglMakeCurrent(display, surface, surface, context);
        int[] t = new int[1];
        GLES20.glGenTextures(1, t, 0);
        GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, t[0]);
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_LINEAR);
        texture = new SurfaceTexture(t[0]);
        texture.setOnFrameAvailableListener(x -> pictures.release(), handler);
        int p = GLES20.glCreateProgram();
        shader(p, GLES20.GL_VERTEX_SHADER, "attribute vec2 at; uniform mat4 m; varying vec2 v; void main() { gl_Position = vec4(at * 2. - 1., 0., 1.); v = (m * vec4(at, 0., 1.)).xy; }");
        shader(p, GLES20.GL_FRAGMENT_SHADER, "#extension GL_OES_EGL_image_external : require\nprecision mediump float; varying vec2 v; uniform samplerExternalOES s; void main() { gl_FragColor = texture2D(s, v); }");
        GLES20.glBindAttribLocation(p, 0, "at"); GLES20.glLinkProgram(p); GLES20.glUseProgram(p);
        matrix = GLES20.glGetUniformLocation(p, "m");
        GLES20.glVertexAttribPointer(0, 2, GLES20.GL_FLOAT, false, 0, ByteBuffer.allocateDirect(32).order(ByteOrder.nativeOrder()).asFloatBuffer().put(new float[]{0, 0, 1, 0, 0, 1, 1, 1}).position(0));
        GLES20.glEnableVertexAttribArray(0);
    }
    private final int matrix;
    private static void shader(int p, int kind, String text) {
        int s = GLES20.glCreateShader(kind); GLES20.glShaderSource(s, text); GLES20.glCompileShader(s); GLES20.glAttachShader(p, s);
    }

    /** The next picture as OpenGL draws it, from the top; null if none comes. */
    int[] draw() throws Exception {
        if (!pictures.tryAcquire(3, TimeUnit.SECONDS)) return null;
        texture.updateTexImage();
        float[] m = new float[16]; texture.getTransformMatrix(m); GLES20.glUniformMatrix4fv(matrix, 1, false, m, 0);
        GLES20.glViewport(0, 0, W, H); GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP, 0, 4);
        ByteBuffer b = ByteBuffer.allocateDirect(W * H * 4).order(ByteOrder.nativeOrder());
        GLES20.glReadPixels(0, 0, W, H, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, b);
        int[] out = new int[W * H];
        for (int i = 0; i < out.length; i++) { int c = b.getInt((H - 1 - i / W) * W * 4 + i % W * 4); out[i] = Color.rgb(c & 255, c >> 8 & 255, c >> 16 & 255); }
        return out;
    }

    /** A picture of this kind, its left half in one color and its right half in another. */
    int[] halves(int format, int left, int right) throws Exception {
        texture.setDefaultBufferSize(W, H);
        Surface to = new Surface(texture);
        try (ImageWriter w = ImageWriter.newInstance(to, 2, format)) {
            Image i = w.dequeueInputImage();
            for (int k = 0; k < 3; k++) {
                Image.Plane p = i.getPlanes()[k]; ByteBuffer b = p.getBuffer(); int half = k == 0 ? 1 : 2;
                for (int y = 0; y < H / half; y++) for (int x = 0; x < W / half; x++) b.put(y * p.getRowStride() + x * p.getPixelStride(), (byte) part(x < W / half / 2 ? left : right, k));
            }
            w.queueInputImage(i);
            return draw();
        } finally { to.release(); }
    }
    /** BT.601 as videos have it. */
    private static int part(int c, int k) {
        double r = Color.red(c), g = Color.green(c), b = Color.blue(c);
        return (int) Math.round(k == 0 ? 16 + .257 * r + .504 * g + .098 * b : k == 1 ? 128 - .148 * r - .291 * g + .439 * b : 128 + .439 * r - .368 * g - .071 * b);
    }
    static boolean near(int a, int b) { return Math.abs(Color.red(a) - Color.red(b)) < 8 && Math.abs(Color.green(a) - Color.green(b)) < 8 && Math.abs(Color.blue(a) - Color.blue(b)) < 8; }

    void close() {
        texture.release(); EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
        EGL14.eglDestroySurface(display, surface); EGL14.eglDestroyContext(display, context);
    }
}
