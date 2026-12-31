import com.android.tools.smali.dexlib2.DexFileFactory;
import com.android.tools.smali.dexlib2.Opcode;
import com.android.tools.smali.dexlib2.Opcodes;
import com.android.tools.smali.dexlib2.builder.MutableMethodImplementation;
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction11x;
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction35c;
import com.android.tools.smali.dexlib2.iface.ClassDef;
import com.android.tools.smali.dexlib2.iface.Method;
import com.android.tools.smali.dexlib2.iface.instruction.OneRegisterInstruction;
import com.android.tools.smali.dexlib2.immutable.ImmutableClassDef;
import com.android.tools.smali.dexlib2.immutable.ImmutableDexFile;
import com.android.tools.smali.dexlib2.immutable.ImmutableMethod;
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference;
import java.io.File;
import java.util.ArrayList;
import java.util.List;

/**
 * Development only: services.jar -> a dex file with one class of it, the one that describes a package to apps. It passes
 * that through GoogleSignature.show() first.     java -cp dexlib2 Patch.java API services.jar out.dex
 */
class Patch {
    static final String INFO = "Landroid/content/pm/PackageInfo;";

    public static void main(String[] args) throws Exception {
        int api = Integer.parseInt(args[0]);
        // Up to Android 10 the package manager has a method for this, since 11 there is a class of its own
        String type = api < 30 ? "Lcom/android/server/pm/PackageManagerService;" : "Lcom/android/server/pm/parsing/PackageInfoUtils;";
        String name = api < 30 ? "generatePackageInfo" : "generate";
        var container = DexFileFactory.loadDexContainer(new File(args[1]), Opcodes.forApi(api));
        for (String dex : container.getDexEntryNames())
            for (ClassDef c : container.getEntry(dex).getDexFile().getClasses())
                if (c.getType().equals(type)) { write(c, name, api, args[2]); return; }
        throw new Exception("no " + type);
    }

    static void write(ClassDef c, String name, int api, String out) throws Exception {
        var methods = new ArrayList<Method>();
        var changed = new ArrayList<String>();
        for (Method m : c.getMethods()) {
            // Android 11 to 12L have a second one with this name, for parts of Android itself (APEX), which aren't apps
            if (m.getName().equals(name) && m.getReturnType().equals(INFO) && !m.getParameterTypes().contains("Landroid/apex/ApexInfo;")) {
                m = patched(m);
                changed.add(m.toString());
            }
            methods.add(m);
        }
        if (changed.size() != 1) throw new Exception("methods to change: " + changed + " instead of one");
        var patched = new ImmutableClassDef(c.getType(), c.getAccessFlags(), c.getSuperclass(), c.getInterfaces(), c.getSourceFile(),
                c.getAnnotations(), c.getFields(), methods);
        DexFileFactory.writeDexFile(out, new ImmutableDexFile(Opcodes.forApi(Math.min(api, 29)), List.of(patched)));
    }

    /** return info;  ->  return GoogleSignature.show(info); */
    static Method patched(Method m) throws Exception {
        var code = new MutableMethodImplementation(m.getImplementation());
        var show = new ImmutableMethodReference("Lio/github/chingiz/droidcrate/GoogleSignature;", "show", List.of(INFO), INFO);
        int returns = 0;
        for (int i = 0; i < code.getInstructions().size(); i++) {
            if (code.getInstructions().get(i).getOpcode() != Opcode.RETURN_OBJECT) continue;
            int r = ((OneRegisterInstruction) code.getInstructions().get(i)).getRegisterA();
            if (r > 15) throw new Exception("the result is in register " + r + ", which this kind of call can't reach");
            // In place of the return, so that jumps to it come here
            code.replaceInstruction(i, new BuilderInstruction35c(Opcode.INVOKE_STATIC, 1, r, 0, 0, 0, 0, show));
            code.addInstruction(++i, new BuilderInstruction11x(Opcode.MOVE_RESULT_OBJECT, r));
            code.addInstruction(++i, new BuilderInstruction11x(Opcode.RETURN_OBJECT, r));
            returns++;
        }
        if (returns == 0) throw new Exception("nothing is returned in " + m);
        return new ImmutableMethod(m.getDefiningClass(), m.getName(), m.getParameters(), m.getReturnType(), m.getAccessFlags(), m.getAnnotations(),
                m.getHiddenApiRestrictions(), code);
    }
}
