import java.io.BufferedReader;
import java.io.FileReader;

/** Prints where ART and its heap are mapped, so a test can check that it ran the build it meant to. */
public class Maps {
    public static void main(String[] args) throws Exception {
        try (BufferedReader r = new BufferedReader(new FileReader("/proc/self/maps"))) {
            for (String l; (l = r.readLine()) != null; ) {
                if (l.contains("main space") || l.contains("region space") || l.contains("non moving space")
                        || (l.contains("libart.so") && l.contains("r-xp")) || l.contains("jit-cache")) {
                    System.out.println(l.replaceAll(" +", " "));
                }
            }
        }
    }
}
