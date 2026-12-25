import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.lang.ref.Reference;
import java.lang.ref.SoftReference;
import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Random;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicIntegerArray;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReference;
import java.util.concurrent.atomic.AtomicReferenceArray;
import java.util.zip.CRC32;

/**
 * Exercises what the heap change touches: every kind of object access in compiled code, the
 * hand-written versions of library methods, null checks by page fault, locks, exceptions, and the
 * garbage collector moving objects while other threads use them.
 *
 * <p>Stress [seconds per part] [part...]. Each part prints one line with a checksum that depends
 * only on the code being right, so runs in the engine and on a phone can be compared.
 */
public class Stress {
    interface Part { long run(long until) throws Throwable; }
    interface Shape { int area(); default int twice() { return 2 * area(); } }
    static class Square implements Shape { int s; Square(int s) { this.s = s; } public int area() { return s * s; } }
    static class Rect extends Square { int h; Rect(int w, int h) { super(w); this.h = h; } @Override public int area() { return s * h; } }
    static final class Tri implements Shape { int b, h; Tri(int b, int h) { this.b = b; this.h = h; } public int area() { return b * h / 2; } }

    static class Node {
        Node left, right; volatile Node vol; int key; long wide; byte b; short s; char c; boolean z; float f; double d; final Object tag;
        Node(int key) { this.key = key; this.tag = Integer.valueOf(key); }
    }

    static Object sRef; static volatile Object sVol; static int sInt; static long sLong;
    static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }
    static boolean more(long until) { return System.nanoTime() < until; }

    // ---- fields, arrays, calls, type checks

    static Node tree(int depth, int key) {
        Node n = new Node(key);
        if (depth > 0) { n.left = tree(depth - 1, 2 * key); n.right = tree(depth - 1, 2 * key + 1); }
        return n;
    }
    static long walk(Node n) { return n == null ? 0 : n.key + ((Integer) n.tag) + 3 * walk(n.left) + 5 * walk(n.right); }

    static long fields(long until) {
        long want = walk(tree(10, 1)), rounds = 0;
        do {
            Node n = tree(10, 1);
            check(walk(n) == want, "tree");
            for (int i = 0; i < 2000; i++) {
                n.wide += i; n.b = (byte) i; n.s = (short) (i * 7); n.c = (char) (i * 3); n.z = (i & 1) == 0; n.f = i * .5f; n.d = i * .25;
                n.vol = n.left; n.left = n.right; n.right = n.vol; sRef = n; sVol = n.left; sInt = i; sLong = i * 3L;
                check(((Node) sRef).right == n.vol && sVol == n.left && n.b == (byte) i && n.s == (short) (i * 7) && n.c == (char) (i * 3)
                        && n.z == ((i & 1) == 0) && n.f == i * .5f && n.d == i * .25 && sInt == i && sLong == i * 3L, "fields");
            }
            check(n.wide == 1999000, "wide");
            rounds++;
        } while (more(until));
        check(rounds > 0, "no rounds");
        return want;
    }

    static int classify(Object o) {
        if (o instanceof Rect) return 1;
        if (o instanceof Square) return 2;
        if (o instanceof Shape) return 3;
        if (o instanceof int[]) return 4;
        if (o instanceof Object[]) return 5;
        if (o instanceof CharSequence) return 6;
        return o == null ? 7 : 8;
    }

    static long calls(long until) {
        Shape[] shapes = new Shape[300];
        for (int i = 0; i < shapes.length; i++) shapes[i] = i % 3 == 0 ? new Square(i) : i % 3 == 1 ? new Rect(i, 3) : new Tri(i, 4);
        Object[] things = {new Rect(1, 2), new Square(1), new Tri(1, 2), new int[1], new String[1], "x", null, 1.5, new StringBuilder(), new Shape[1]};
        long want = 0;
        do {
            long sum = 0;
            for (Shape s : shapes) sum += s.area() + s.twice();
            for (Object o : things) sum = sum * 9 + classify(o);
            for (int i = 0; i < things.length; i++) {
                try { sum += ((Shape) things[i]) == null ? 5 : ((Shape) things[i]).area(); }
                catch (ClassCastException e) { sum += 11; }
                try { Object[] into = new Number[1]; into[0] = things[i]; sum += 1; }
                catch (ArrayStoreException e) { sum += 13; }
            }
            check(want == 0 || want == sum, "calls");
            want = sum;
        } while (more(until));
        return want;
    }

    // ---- arrays and arraycopy, all element types, constant and variable positions

    static long arrays(long until) {
        Random r = new Random(1);
        byte[] b = new byte[1000]; short[] s = new short[1000]; char[] c = new char[1000]; int[] n = new int[1000]; long[] l = new long[1000];
        float[] f = new float[1000]; double[] d = new double[1000]; boolean[] z = new boolean[1000]; Object[] o = new Object[1000]; String[] t = new String[1000];
        for (int i = 0; i < 1000; i++) {
            int v = r.nextInt(); b[i] = (byte) v; s[i] = (short) v; c[i] = (char) v; n[i] = v; l[i] = v * 77L; f[i] = v; d[i] = v; z[i] = v > 0; t[i] = "s" + v; o[i] = t[i];
        }
        long want = 0;
        do {
            long sum = 0;
            for (int i = 0; i < 1000; i++) sum = sum * 31 + b[i] + s[i] + c[i] + n[i] + l[i] + (long) f[i] + (long) d[i] + (z[i] ? 1 : 0) + o[i].hashCode() + t[i].length();
            int vec = 0; for (int i = 0; i < 1000; i++) vec += n[i]; sum += vec;                // vectorised loops
            int[] n2 = new int[1000]; for (int i = 0; i < 1000; i++) n2[i] = n[i] * 3 + 1; sum += Arrays.hashCode(n2);
            byte[] b2 = new byte[1000]; for (int i = 0; i < 1000; i++) b2[i] = (byte) (b[i] + 1); sum += Arrays.hashCode(b2);
            for (int len = 0; len < 140; len += 7) {
                int from = len * 3, to = 990 - len;
                Object[] o2 = new Object[1000]; System.arraycopy(o, from, o2, to, len); sum += Arrays.hashCode(o2);
                String[] t2 = new String[1000]; System.arraycopy(o, from, t2, to, len); sum += Arrays.hashCode(t2);
                System.arraycopy(t2, 1, t2, 0, len); System.arraycopy(t2, 0, t2, 3, len); sum += Arrays.hashCode(t2);
                char[] c2 = new char[1000]; System.arraycopy(c, from, c2, to, len); System.arraycopy(c, 5, c2, 2, 13); sum += Arrays.hashCode(c2);
                byte[] b3 = new byte[1000]; System.arraycopy(b, from, b3, to, len); sum += Arrays.hashCode(b3);
                int[] n3 = new int[1000]; System.arraycopy(n, from, n3, to, len); sum += Arrays.hashCode(n3);
                long[] l3 = l.clone(); System.arraycopy(l, 0, l3, len, len); sum += Arrays.hashCode(l3);
            }
            Object[] fixed = new Object[8]; System.arraycopy(o, 4, fixed, 1, 6); sum += Arrays.hashCode(fixed);
            int bad = 0;
            try { System.arraycopy(o, 999, fixed, 0, 2); } catch (ArrayIndexOutOfBoundsException e) { bad |= 1; }
            try { System.arraycopy(o, 0, n2, 0, 2); } catch (ArrayStoreException e) { bad |= 2; }
            try { System.arraycopy(null, 0, fixed, 0, 2); } catch (NullPointerException e) { bad |= 4; }
            try { System.arraycopy(o, 0, null, 0, 2); } catch (NullPointerException e) { bad |= 8; }
            try { System.arraycopy(new Object[]{"a", 1}, 0, new String[2], 0, 2); } catch (ArrayStoreException e) { bad |= 16; }
            try { sum += n[n.length + bad - 31]; } catch (ArrayIndexOutOfBoundsException e) { bad |= 32; }
            check(bad == 63, "arraycopy errors " + bad);
            int[][] grid = new int[20][30]; for (int i = 0; i < 20; i++) for (int j = 0; j < 30; j++) grid[i][j] = i * j;
            for (int[] row : grid) sum += Arrays.stream(row).sum();
            Arrays.sort(n2); Arrays.sort(t); sum += n2[500] + t[500].hashCode(); Collections.shuffle(Arrays.asList(t), new Random(5));
            for (int i = 0; i < 1000; i++) t[i] = (String) o[i];
            check(want == 0 || want == sum, "arrays");
            want = sum;
        } while (more(until));
        return want;
    }

    // ---- strings: plain 8-bit, 16-bit, and mixed; the compiler has its own versions of these methods

    static long strings(long until) {
        String[] a = {"", "a", "hello world", "hello worle", "a longer ascii string of text 0123456789", "\u041f\u0440\u0438\u0432\u0435\u0442", "hello \u4e16\u754c", "hello wor\u4e16", "az\u0259rbaycan"};
        long want = 0; int turn = 0;
        do {
            long sum = 0;
            for (String x : a) {
                String fresh = new String(x.toCharArray());
                check(fresh.equals(x) && x.equals(fresh) && fresh.compareTo(x) == 0 && fresh.hashCode() == x.hashCode() && !x.equals(null) && !x.equals((Object) 1), "same " + x);
                for (String y : a) { sum = sum * 7 + Integer.signum(x.compareTo(y)) + (x.equals(y) ? 3 : 0) + (x.contains(y) ? 5 : 0) + x.indexOf(y) + x.concat(y).length(); }
                sum += x.indexOf('l') + 3 * x.indexOf('w', 2) + 5 * x.indexOf(0x4e16) + 7 * x.lastIndexOf('o');
                char[] out = new char[60]; x.getChars(0, x.length(), out, 9); sum += Arrays.hashCode(out);
                if (x.length() > 3) { x.getChars(1, x.length() - 1, out, 0); sum += Arrays.hashCode(out) + x.charAt(2) + x.substring(1, 3).hashCode(); }
                sum += x.toUpperCase().hashCode() + x.replace('l', 'L').hashCode() + (x.isEmpty() ? 1 : 0);
            }
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < 200; i++) { sb.append(i).append(',').append(i * 0.5).append(a[i % a.length]).append((Object) null).append('x').append(i > 5); }
            sum += sb.toString().hashCode() + sb.indexOf("99,"); sb.reverse(); sum += sb.toString().hashCode(); sb.insert(3, "ins\u4e16").delete(10, 20); sum += sb.toString().hashCode();
            String joined = "k" + (turn % 1) + a[2] + 5L + 'c'; sum += joined.hashCode() + String.format("%05d|%s|%.3f", 42, a[5], 1.5).hashCode();
            check("literal" == "lit" + "eral" && new String("literal").intern() == "literal", "intern");
            check(want == 0 || want == sum, "strings");
            want = sum; turn++;
        } while (more(until));
        return want;
    }

    // ---- null checks: the access itself faults, and the fault becomes an exception

    static int npe(Node n, int[] a, Object[] o, String s, Shape shape, int which) {
        try {
            switch (which) {
                case 0: return n.key;
                case 1: n.key = 1; return 0;
                case 2: return n.left.key;
                case 3: return n.vol == null ? 1 : 0;
                case 4: n.vol = null; return 0;
                case 5: return a.length;
                case 6: return a[3];
                case 7: a[3] = 1; return 0;
                case 8: return o[1].hashCode();
                case 9: o[1] = "x"; return 0;
                case 10: return s.length();
                case 11: return s.charAt(0);
                case 12: return shape.area();
                case 13: synchronized (n) { return 0; }
                case 14: return (int) n.wide;
                case 15: n.d = 1; return 0;
                case 16: return n.getClass().hashCode() & 0;
                case 17: return s.equals("x") ? 1 : 0;
                case 18: return s.compareTo("x");
                case 19: return "x".compareTo(s);
                case 20: throw (RuntimeException) (Object) null;
                case 21: return n.left == n.right ? 1 : 0;
                case 22: n.left = n; return 0;
                default: return -1;
            }
        } catch (NullPointerException e) { return 100 + which; }
    }

    static long nulls(long until) {
        long want = 0;
        do {
            long sum = 0;
            for (int rep = 0; rep < 20; rep++) for (int w = 0; w < 23; w++) { int got = npe(null, null, null, null, null, w); check(got == 100 + w, "null " + w + " gave " + got); sum = sum * 3 + got; }
            Node n = new Node(4); n.left = n; check(npe(n, new int[4], new Object[]{1, 2}, "x", new Square(3), 0) == 4, "not null");
            check(want == 0 || want == sum, "nulls");
            want = sum;
        } while (more(until));
        return want;
    }

    static int deep(int n) { return n == 0 ? 0 : 1 + deep(n - 1); }
    static int forever(int n) { return forever(n + 1) + 1; }

    static long exceptions(long until) {
        long want = 0;
        do {
            long sum = deep(500);
            try { forever(0); check(false, "no overflow"); } catch (StackOverflowError e) { sum += 17; }
            for (int i = 0; i < 200; i++) {
                try { if (i % 3 == 0) throw new IllegalStateException("i" + i); if (i % 3 == 1) Integer.parseInt("zz"); sum += 10 / (i % 2); }
                catch (IllegalStateException | ArithmeticException e) { sum += e.getMessage().length() + (e.getStackTrace().length > 0 ? 1 : 0); }
                catch (NumberFormatException e) { sum += 9; }
                finally { sum++; }
            }
            check(want == 0 || want == sum, "exceptions");
            want = sum;
        } while (more(until));
        return want;
    }

    // ---- VarHandle, atomics, Unsafe through them, direct buffers, CRC32, references

    volatile int vi; volatile long vl; volatile Object vo; int plain; static volatile Object svo; static int si;
    static final VarHandle VI, VL, VO, SVO, SI, AI, AO, BYTES;
    static {
        try {
            MethodHandles.Lookup l = MethodHandles.lookup();
            VI = l.findVarHandle(Stress.class, "vi", int.class); VL = l.findVarHandle(Stress.class, "vl", long.class); VO = l.findVarHandle(Stress.class, "vo", Object.class);
            SVO = l.findStaticVarHandle(Stress.class, "svo", Object.class); SI = l.findStaticVarHandle(Stress.class, "si", int.class);
            AI = MethodHandles.arrayElementVarHandle(int[].class); AO = MethodHandles.arrayElementVarHandle(Object[].class);
            BYTES = MethodHandles.byteArrayViewVarHandle(int[].class, java.nio.ByteOrder.BIG_ENDIAN);
        } catch (ReflectiveOperationException e) { throw new Error(e); }
    }

    static long handles(long until) {
        long want = 0;
        do {
            Stress t = new Stress(); Object one = new Object(), two = new Object(); int[] ia = new int[10]; Object[] oa = new Object[10]; byte[] bytes = new byte[32]; long sum = 0; si = 0; svo = null;
            for (int i = 0; i < 300; i++) {
                VI.setVolatile(t, i); check((int) VI.getVolatile(t) == i && VI.compareAndSet(t, i, i + 1) && !VI.compareAndSet(t, i, 9) && (int) VI.getAndAdd(t, 5) == i + 1, "vi"); sum += (int) VI.get(t);
                VL.setRelease(t, (long) i << 33); check((long) VL.getAcquire(t) == (long) i << 33 && (long) VL.getAndSet(t, 1L) == (long) i << 33, "vl");
                VO.set(t, one); check(VO.compareAndSet(t, one, two) && !VO.compareAndSet(t, one, two) && VO.getAcquire(t) == two && VO.getAndSet(t, one) == two && VO.compareAndExchange(t, one, null) == one && VO.get(t) == null, "vo");
                SVO.setVolatile(one); check(SVO.getVolatile() == one && SVO.compareAndSet(one, two) && svo == two, "svo"); SI.setOpaque(i); check((int) SI.getAndAdd(1) == i && si == i + 1, "si");
                AI.setVolatile(ia, i % 10, i); check((int) AI.getAndAdd(ia, i % 10, 2) == i && ia[i % 10] == i + 2, "ai");
                AO.setRelease(oa, i % 10, one); check(AO.compareAndSet(oa, i % 10, one, two) && oa[i % 10] == two && AO.getAndSet(oa, i % 10, null) == two, "ao");
                BYTES.set(bytes, i % 28, i * 0x01010101); check((int) BYTES.get(bytes, i % 28) == i * 0x01010101, "bytes");
            }
            AtomicInteger ai = new AtomicInteger(); AtomicLong al = new AtomicLong(); AtomicReference<Object> ar = new AtomicReference<>(); AtomicIntegerArray aia = new AtomicIntegerArray(5); AtomicReferenceArray<Object> ara = new AtomicReferenceArray<>(5);
            for (int i = 0; i < 300; i++) {
                sum += ai.incrementAndGet() + al.addAndGet(i) + aia.addAndGet(i % 5, i); check(ar.compareAndSet(i == 0 ? null : (i % 2 == 0 ? one : two), i % 2 == 0 ? two : one), "ar");
                ara.set(i % 5, one); check(ara.getAndSet(i % 5, two) == one && ara.compareAndSet(i % 5, two, null), "ara");
            }
            java.nio.ByteBuffer direct = java.nio.ByteBuffer.allocateDirect(256), heap = java.nio.ByteBuffer.allocate(256);
            for (int i = 0; i < 32; i++) { direct.putLong(i * 8, i * 0x0102030405L); heap.putInt(i * 4, i * 7); } for (int i = 0; i < 32; i++) sum += direct.getLong(i * 8) + direct.getInt(i * 4) + heap.getInt(i * 4) + direct.get(i);
            CRC32 crc = new CRC32(); crc.update(bytes); crc.update(bytes, 3, 20); crc.update(7); crc.update(direct); sum += crc.getValue();
            WeakReference<Object> weak = new WeakReference<>(one); SoftReference<Object> soft = new SoftReference<>(two); check(weak.get() == one && soft.get() == two && weak.refersTo(one) && !soft.refersTo(one), "refs");
            Integer small = 100, same = 100, big = 100000; check(small == same && big == 100000 && Long.valueOf(5) == Long.valueOf(5), "boxes"); Reference.reachabilityFence(one);
            check(want == 0 || want == sum, "handles");
            want = sum;
        } while (more(until));
        return want;
    }

    // ---- the collector: allocation in several threads, checked graphs, weak references, big arrays

    // In calls of its own, so that no register of a running method still holds the object.
    static WeakReference<Object> unreferenced(int depth) { return depth > 0 ? unreferenced(depth - 1) : new WeakReference<>(new Object()); }

    static long gc(long until) throws Exception {
        int threads = 4; Throwable[] failed = new Throwable[1]; Thread[] all = new Thread[threads]; AtomicLong made = new AtomicLong();
        Object[] shared = new Object[4096];
        for (int t = 0; t < threads; t++) {
            int id = t;
            (all[t] = new Thread(() -> {
                try {
                    Random r = new Random(id); Map<Integer, Node> keep = new HashMap<>(); List<WeakReference<Object>> weak = new ArrayList<>();
                    while (more(until) && failed[0] == null) {
                        for (int i = 0; i < 2000; i++) {
                            int k = r.nextInt(5000); Node n = tree(r.nextInt(5), k); Node old = keep.put(k, n);
                            if (old != null) check(old.key == k && (Integer) old.tag == k && (old.left == null || old.left.key == 2 * k), "old graph");
                            shared[r.nextInt(4096)] = n; Object other = shared[r.nextInt(4096)]; if (other instanceof Node) { Node o = (Node) other; check((Integer) o.tag == o.key && (o.right == null || (Integer) o.right.tag == 2 * o.key + 1), "shared graph"); }
                            if (i % 50 == 0) { byte[] big = new byte[20000 + r.nextInt(60000)]; big[big.length - 1] = 7; shared[r.nextInt(4096)] = big; weak.add(new WeakReference<>(big)); }
                            if (i % 7 == 0) { String s = "n" + k; shared[r.nextInt(4096)] = s.intern(); check(s.equals("n" + k), "string"); }
                        }
                        made.addAndGet(2000); if (keep.size() > 4000) keep.clear();
                        weak.removeIf(w -> { Object b = w.get(); if (b == null) return true; check(((byte[]) b)[((byte[]) b).length - 1] == 7, "weak"); return false; });
                    }
                } catch (Throwable e) { failed[0] = e; }
            }, "gc-" + t)).start();
        }
        long last = System.nanoTime();
        while (more(until) && failed[0] == null) { Thread.sleep(20); System.gc(); }
        for (Thread t : all) t.join();
        if (failed[0] != null) throw new AssertionError(failed[0]);
        WeakReference<Object> gone = unreferenced(100); for (int i = 0; i < 20 && !gone.refersTo(null); i++) { System.gc(); Thread.sleep(5); }
        check(gone.refersTo(null), "never collected");
        System.err.println("  gc: " + made.get() + " trees in " + threads + " threads");
        return 1;
    }

    static long oom(long until) {
        List<byte[]> hold = new ArrayList<>(); boolean hit = false;
        try { while (true) hold.add(new byte[8 << 20]); } catch (OutOfMemoryError e) { int n = hold.size(); hold.clear(); hit = n > 2; }
        check(hit, "no OutOfMemoryError"); byte[] after = new byte[8 << 20]; after[5] = 1;
        return 1;
    }

    // ---- threads and locks

    static long threads(long until) throws Exception {
        do {
            int n = 8; Object lock = new Object(); int[] count = new int[1]; CountDownLatch go = new CountDownLatch(1), done = new CountDownLatch(n); ConcurrentHashMap<Integer, Integer> map = new ConcurrentHashMap<>(); ConcurrentLinkedQueue<Integer> q = new ConcurrentLinkedQueue<>();
            ThreadLocal<int[]> local = ThreadLocal.withInitial(() -> new int[1]); AtomicInteger bad = new AtomicInteger();
            for (int t = 0; t < n; t++) {
                int id = t;
                new Thread(() -> {
                    try {
                        go.await();
                        for (int i = 0; i < 3000; i++) { synchronized (lock) { synchronized (lock) { count[0]++; } if (i % 500 == 0) lock.wait(1); if (i % 100 == 0) lock.notifyAll(); } map.merge(i, 1, Integer::sum); local.get()[0]++; if (i % 10 == 0) q.add(id); if (i % 1000 == 0) lock.hashCode(); }
                        if (local.get()[0] != 3000) bad.incrementAndGet();
                    } catch (Throwable e) { bad.incrementAndGet(); } finally { done.countDown(); }
                }).start();
            }
            go.countDown(); done.await();
            check(bad.get() == 0 && count[0] == 3000 * n && q.size() == 300 * n, "threads " + count[0]); for (int i = 0; i < 3000; i++) check(map.get(i) == n, "map");
        } while (more(until));
        return 1;
    }

    static long reflection(long until) throws Throwable {
        long want = 0;
        do {
            long sum = 0; Node n = new Node(6);
            for (java.lang.reflect.Field f : Node.class.getDeclaredFields()) { if (f.isSynthetic()) continue; Object v = f.get(n); sum += f.getName().hashCode() + (v == null ? 1 : v.toString().hashCode()); }
            java.lang.reflect.Method m = Shape.class.getMethod("twice"); sum += (Integer) m.invoke(new Rect(3, 4)); Object p = java.lang.reflect.Proxy.newProxyInstance(Stress.class.getClassLoader(), new Class<?>[]{Shape.class}, (x, me, args) -> 21); sum += ((Shape) p).area();
            sum += (int) MethodHandles.lookup().findVirtual(Rect.class, "area", java.lang.invoke.MethodType.methodType(int.class)).invokeExact(new Rect(5, 6)); Object arr = java.lang.reflect.Array.newInstance(String.class, 3); java.lang.reflect.Array.set(arr, 1, "q"); sum += Arrays.hashCode((String[]) arr);
            Runnable[] box = new Runnable[1]; int[] hit = new int[1]; box[0] = () -> hit[0]++; box[0].run(); sum += hit[0]; try { m.invoke(null); } catch (NullPointerException e) { sum += 3; }
            check(want == 0 || want == sum, "reflection");
            want = sum;
        } while (more(until));
        return want;
    }

    static final Map<String, Part> PARTS = new java.util.LinkedHashMap<>();
    static {
        PARTS.put("fields", Stress::fields); PARTS.put("calls", Stress::calls); PARTS.put("arrays", Stress::arrays); PARTS.put("strings", Stress::strings); PARTS.put("nulls", Stress::nulls);
        PARTS.put("exceptions", Stress::exceptions); PARTS.put("handles", Stress::handles); PARTS.put("reflection", Stress::reflection); PARTS.put("threads", Stress::threads); PARTS.put("gc", Stress::gc); PARTS.put("oom", Stress::oom);
    }

    public static void main(String[] args) throws Exception {
        double seconds = args.length > 0 ? Double.parseDouble(args[0]) : 1; int failed = 0;
        for (Map.Entry<String, Part> p : PARTS.entrySet()) {
            if (args.length > 1 && !Arrays.asList(args).contains(p.getKey())) continue;
            try { System.out.println("ok " + p.getKey() + " " + Long.toHexString(p.getValue().run(System.nanoTime() + (long) (seconds * 1e9)))); }
            catch (Throwable e) { failed++; System.out.println("FAILED " + p.getKey() + " " + e); e.printStackTrace(); }
        }
        System.out.println(failed == 0 ? "all ok" : failed + " failed"); System.exit(failed == 0 ? 0 : 1);
    }
}
