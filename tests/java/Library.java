// Parts of Android's core library that lean on the system: files, processes, text, crypto, signals.
// Prints only things that must be the same everywhere.
import java.io.*;
import java.nio.*;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.locks.LockSupport;
import java.util.zip.*;

public class Library {
    interface Test { Object run() throws Throwable; }
    static String only;
    static void test(String name, Test t) {
        if (only != null && !only.equals(name)) return;
        Object r;
        try { r = t.run(); } catch (Throwable e) { r = "threw " + e; }
        System.out.println(name + ": " + r);
    }
    static String hex(byte[] b) { StringBuilder s = new StringBuilder(); for (byte x : b) s.append(String.format("%02x", x)); return s.toString(); }
    static int depth;
    static void deeper() { depth++; deeper(); }
    static String overflow() { depth = 0; try { deeper(); } catch (StackOverflowError e) { return depth > 1000 ? "caught" : "too early: " + depth; } return "?"; }
    static int length(String s) { return s.length(); }

    public static void main(String[] args) throws Throwable {
        if (args.length > 0 && args[0].equals("exit")) System.exit(7);
        if (args.length > 0 && args[0].equals("throw")) throw new IllegalStateException("on purpose");
        if (args.length > 0) only = args[0].replace('_', ' ');
        File dir = new File("/data/local/tmp/library." + System.nanoTime());
        dir.mkdirs();
        File f = new File(dir, "file");
        byte[] data = new byte[300000];
        new Random(5).nextBytes(data);
        test("write and read", () -> { try (FileOutputStream o = new FileOutputStream(f)) { o.write(data); } return Arrays.equals(data, Files.readAllBytes(f.toPath())); });
        test("size", () -> f.length());
        test("map", () -> { try (RandomAccessFile r = new RandomAccessFile(f, "rw")) { MappedByteBuffer m = r.getChannel().map(FileChannel.MapMode.READ_WRITE, 0, 300000); m.put(7, (byte) 99); m.force(); r.seek(7); return r.read() + " " + m.get(299999); } });
        test("rename and list", () -> { f.renameTo(new File(dir, "other")); return Arrays.toString(dir.list()); });
        test("missing file", () -> new FileInputStream(dir + "/nothing").read());
        test("delete", () -> new File(dir, "other").delete() + " " + dir.delete());
        test("direct memory", () -> { ByteBuffer b = ByteBuffer.allocateDirect(1 << 20).order(ByteOrder.LITTLE_ENDIAN); b.putLong(4096, 0x123456789L); return b.get(4096) + " " + b.getLong(4096); });
        test("gzip", () -> { ByteArrayOutputStream o = new ByteArrayOutputStream(); try (GZIPOutputStream g = new GZIPOutputStream(o)) { g.write(new byte[100000]); } return o.size() + " " + new GZIPInputStream(new ByteArrayInputStream(o.toByteArray())).read(); });
        test("crc32", () -> { CRC32 c = new CRC32(); c.update(data); return c.getValue(); });
        test("sha-256", () -> hex(MessageDigest.getInstance("SHA-256").digest(data)));
        test("aes", () -> { javax.crypto.Cipher c = javax.crypto.Cipher.getInstance("AES/CBC/PKCS5Padding"); c.init(1, new javax.crypto.spec.SecretKeySpec(new byte[16], "AES"), new javax.crypto.spec.IvParameterSpec(new byte[16])); return hex(c.doFinal("hello".getBytes())); });
        test("random", () -> new SecureRandom().nextLong() != new SecureRandom().nextLong());
        test("text", () -> String.format(Locale.GERMANY, "%,.3f %tA", 1234567.891, new GregorianCalendar(2026, 0, 1)) + " " + "stra\u00dfe".toUpperCase(Locale.GERMANY));
        test("sorting", () -> { String[] s = {"z", "\u00e4", "a"}; Arrays.sort(s, java.text.Collator.getInstance(Locale.GERMANY)); return Arrays.toString(s); });
        test("time zones", () -> java.time.ZonedDateTime.of(2026, 7, 1, 12, 0, 0, 0, java.time.ZoneId.of("Europe/Berlin")).toInstant());
        test("regex", () -> "a1b22c333".replaceAll("[0-9]+", "#"));
        test("bad utf-8", () -> new String(new byte[] {65, (byte) 0xff, 66}, StandardCharsets.UTF_8).codePointAt(1));
        test("overflow on main", Library::overflow);
        test("overflow on main again", Library::overflow);
        test("overflow on a thread", () -> { String[] r = {null}; Thread t = new Thread(() -> r[0] = overflow()); t.start(); t.join(); return r[0]; });
        test("null message", () -> length(null));
        test("wait and notify", () -> { Object o = new Object(); boolean[] go = {false}; Thread t = new Thread(() -> { synchronized (o) { go[0] = true; o.notifyAll(); } }); synchronized (o) { t.start(); while (!go[0]) o.wait(); } t.join(); return "ok"; });
        test("timed wait", () -> { long t = System.nanoTime(); synchronized (dir) { dir.wait(50); } LockSupport.parkNanos(50_000_000); Thread.sleep(50); t = (System.nanoTime() - t) / 1_000_000; return t >= 149 && t < 400 ? "ok" : t + " ms"; });
        test("interrupt", () -> { Thread t = Thread.currentThread(); new Thread(() -> { try { Thread.sleep(20); } catch (InterruptedException e) {} t.interrupt(); }).start(); Thread.sleep(5000); return "slept"; });
        test("pool", () -> { ExecutorService p = Executors.newFixedThreadPool(8); List<Future<Integer>> l = new ArrayList<>(); for (int i = 0; i < 200; i++) { int n = i; l.add(p.submit(() -> n * n)); } int s = 0; for (Future<Integer> x : l) s += x.get(); p.shutdown(); return s + " " + p.awaitTermination(5, TimeUnit.SECONDS); });
        test("parallel stream", () -> java.util.stream.IntStream.range(0, 1000000).parallel().filter(i -> i % 7 == 0).count());
        test("child process", () -> { Process p = new ProcessBuilder("/system/bin/sh", "-c", "read x; echo got $x; exit 3").start(); p.getOutputStream().write("this\n".getBytes()); p.getOutputStream().close(); String s = new BufferedReader(new InputStreamReader(p.getInputStream())).readLine(); return s + ", " + p.waitFor(); });
        test("missing program", () -> Runtime.getRuntime().exec("/no/such/program").waitFor());
        test("thread count", () -> Thread.getAllStackTraces().size() > 3);
        test("stack trace", () -> new Throwable().getStackTrace()[0].getMethodName().startsWith("lambda"));
        Runtime.getRuntime().addShutdownHook(new Thread(() -> System.out.println("shutdown hook")));
    }
}
