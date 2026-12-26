import com.android.tools.smali.dexlib2.DexFileFactory;
import com.android.tools.smali.dexlib2.Opcode;
import com.android.tools.smali.dexlib2.Opcodes;
import com.android.tools.smali.dexlib2.iface.ClassDef;
import com.android.tools.smali.dexlib2.iface.Method;
import com.android.tools.smali.dexlib2.iface.reference.MethodReference;
import com.android.tools.smali.dexlib2.iface.instruction.ReferenceInstruction;
import com.android.tools.smali.dexlib2.immutable.ImmutableClassDef;
import com.android.tools.smali.dexlib2.immutable.ImmutableDexFile;
import com.android.tools.smali.dexlib2.immutable.ImmutableMethod;
import com.android.tools.smali.dexlib2.immutable.ImmutableMethodImplementation;
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction11x;
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction35c;
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction3rc;
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference;
import java.io.File;
import java.util.ArrayList;
import java.util.List;

/**
 * Development only: services.jar -> a dex file with one class of it, PackageInfoUtils, which passes what it says about
 * a package through GoogleSignature.show() first.     java -cp dexlib2 Patch.java services.jar out.dex
 */
class Patch {
    static final String CLASS = "Lcom/android/server/pm/parsing/PackageInfoUtils;", INFO = "Landroid/content/pm/PackageInfo;";

    public static void main(String[] args) throws Exception {
        var container = DexFileFactory.loadDexContainer(new File(args[0]), Opcodes.forApi(35));
        for (String name : container.getDexEntryNames())
            for (ClassDef c : container.getEntry(name).getDexFile().getClasses())
                if (c.getType().equals(CLASS)) { write(c, args[1]); return; }
        throw new Exception("no " + CLASS);
    }

    static void write(ClassDef c, String out) throws Exception {
        var methods = new ArrayList<Method>();
        int changed = 0;
        for (Method m : c.getMethods()) {
            if (m.getName().equals("generate")) { m = patched(m); changed++; }
            methods.add(m);
        }
        if (changed != 1) throw new Exception(changed + " methods to change instead of 1");
        var patched = new ImmutableClassDef(c.getType(), c.getAccessFlags(), c.getSuperclass(), c.getInterfaces(), c.getSourceFile(),
                c.getAnnotations(), c.getFields(), methods);
        DexFileFactory.writeDexFile(out, new ImmutableDexFile(Opcodes.forApi(29), List.of(patched)));
    }

    /** return generateWithComponents(...)  ->  return GoogleSignature.show(generateWithComponents(...)) */
    static Method patched(Method m) throws Exception {
        var code = new ArrayList<Opcode>();
        MethodReference inner = null;
        for (var i : m.getImplementation().getInstructions()) {
            code.add(i.getOpcode());
            if (i instanceof ReferenceInstruction r) inner = (MethodReference) r.getReference();
        }
        if (!code.equals(List.of(Opcode.INVOKE_STATIC_RANGE, Opcode.MOVE_RESULT_OBJECT, Opcode.RETURN_OBJECT))) throw new Exception("generate() looks different: " + code);
        int registers = m.getImplementation().getRegisterCount();
        var show = new ImmutableMethodReference("Lio/github/chingiz/droidcrate/GoogleSignature;", "show", List.of(INFO), INFO);
        return new ImmutableMethod(m.getDefiningClass(), m.getName(), m.getParameters(), m.getReturnType(), m.getAccessFlags(), m.getAnnotations(),
                m.getHiddenApiRestrictions(), new ImmutableMethodImplementation(registers, List.of(
                        new ImmutableInstruction3rc(Opcode.INVOKE_STATIC_RANGE, 0, registers, inner),
                        new ImmutableInstruction11x(Opcode.MOVE_RESULT_OBJECT, 0),
                        new ImmutableInstruction35c(Opcode.INVOKE_STATIC, 1, 0, 0, 0, 0, 0, show),
                        new ImmutableInstruction11x(Opcode.MOVE_RESULT_OBJECT, 0),
                        new ImmutableInstruction11x(Opcode.RETURN_OBJECT, 0)), List.of(), List.of()));
    }
}
