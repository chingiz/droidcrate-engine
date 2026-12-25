// How fast is ART here? Prints nanoseconds per operation, the best of several short rounds.
import java.io.*;
import java.util.*;

public class Speed {
    interface Work { long run(int n) throws Exception; }
    static volatile long sink;
    static class Node { Node left, right; int v; Node(int d) { v = d; if (d > 0) { left = new Node(d - 1); right = new Node(d - 1); } } int sum() { return left == null ? 1 : left.sum() + right.sum() + 1; } }

    static void time(String name, int n, Work w) throws Exception {
        long best = Long.MAX_VALUE, end = System.nanoTime() + 700_000_000L;
        for (int round = 0; round < 5 || System.nanoTime() < end; round++) {
            long t = System.nanoTime();
            sink += w.run(n);
            best = Math.min(best, System.nanoTime() - t);
        }
        System.out.printf("%-34s %10.1f%n", name, (double) best / n);
    }
    static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
    static int length(String s) { return s.length(); }

    public static void main(String[] a) throws Exception {
        time("integer loop", 2_000_000, n -> { long h = 1; for (int i = 0; i < n; i++) h = h * 31 + (h >>> 7) + i; return h; });
        time("calls (fib 27)", 832_040, n -> fib(27));
        time("linked list walk", 1_000_000, n -> { Node[] r = new Node[1000]; for (int i = 0; i < 1000; i++) { r[i] = new Node(0); r[i].left = i > 0 ? r[i - 1] : null; } long s = 0; for (int k = 0; k < n / 1000; k++) for (Node x = r[999]; x != null; x = x.left) s += x.v + k; return s; });
        time("make and collect tree nodes", 1 << 18, n -> new Node(17).sum());
        time("HashMap put and get", 200_000, n -> { HashMap<Integer, Integer> m = new HashMap<>(); for (int i = 0; i < n; i++) m.put(i, i); long s = 0; for (int i = 0; i < n; i++) s += m.get(i); return s; });
        time("build strings", 100_000, n -> { long s = 0; for (int i = 0; i < n; i++) s += ("item " + i + ", " + (i * 7)).hashCode(); return s; });
        time("sort", 200_000, n -> { int[] x = new int[n]; Random r = new Random(1); for (int i = 0; i < n; i++) x[i] = r.nextInt(); Arrays.sort(x); return x[5]; });
        time("synchronized", 1_000_000, n -> { Object o = new Object(); long s = 0; for (int i = 0; i < n; i++) synchronized (o) { s += i; } return s; });
        time("native call (nanoTime)", 200_000, n -> { long s = 0; for (int i = 0; i < n; i++) s += System.nanoTime(); return s; });
        time("throw and catch", 20_000, n -> { long s = 0; for (int i = 0; i < n; i++) try { throw new Exception(); } catch (Exception e) { s++; } return s; });
        time("null pointer exception", 5_000, n -> { long s = 0; for (int i = 0; i < n; i++) try { s += length(null); } catch (NullPointerException e) { s++; } return s; });
        time("start and join a thread", 300, n -> { for (int i = 0; i < n; i++) { Thread t = new Thread(() -> sink++); t.start(); t.join(); } return 0; });
        time("switch between two threads", 4_000, n -> { java.util.concurrent.SynchronousQueue<Integer> q = new java.util.concurrent.SynchronousQueue<>(), r = new java.util.concurrent.SynchronousQueue<>(); Thread t = new Thread(() -> { try { for (int i = 0; i < n; i++) r.put(q.take()); } catch (InterruptedException e) {} }); t.start(); long s = 0; for (int i = 0; i < n; i++) { q.put(i); s += r.take(); } t.join(); return s; });
        File f = new File("/data/local/tmp/speed." + System.nanoTime());
        time("write and read a 4 KB file", 500, n -> { byte[] b = new byte[4096]; long s = 0; for (int i = 0; i < n; i++) { try (FileOutputStream o = new FileOutputStream(f)) { o.write(b); } try (FileInputStream in = new FileInputStream(f)) { s += in.read(b); } } return s; });
        f.delete();
        System.gc();
        long t = System.nanoTime();
        for (int i = 0; i < 20; i++) System.gc();
        System.out.printf("%-34s %10.1f%n", "full collection", (System.nanoTime() - t) / 20.0);
    }
}
