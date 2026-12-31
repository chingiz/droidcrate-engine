/**
 * Puts another version of a class into a running program (tests/redefine.c), as the helper that Android Studio adds to apps does
 * at each start. The class has a method without parameters, because the runtime once stopped the program at those.
 *   app_process / Redefine LIBRARY DEX
 */
public class Redefine {
    public static void main(String[] args) throws Exception {
        Word w = new Word();
        String before = w.word(1, "a");
        Class.forName("dalvik.system.VMDebug").getMethod("attachAgent", String.class, ClassLoader.class).invoke(null, args[0] + "=" + args[1], null);
        System.out.println(before + " " + w.word(1, "a"));
    }
}

class Word {
    String word() { return "before"; }
    String word(int n, String s) { return word() + n + s; }
}
