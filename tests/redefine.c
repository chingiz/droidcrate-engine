// The native half of tests/java/Redefine.java: gives its class Word the code that is in the dex file named by the options.
#include <jvmti.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

JNIEXPORT jint JNICALL Agent_OnAttach(JavaVM *vm, char *dex, void *reserved) {
    jvmtiEnv *t;
    if ((*vm)->GetEnv(vm, (void **)&t, JVMTI_VERSION_1_2)) return JNI_ERR;
    jvmtiCapabilities can = {.can_redefine_classes = 1};
    FILE *f = fopen(dex, "r");
    if (!f || (*t)->AddCapabilities(t, &can)) return JNI_ERR;
    static unsigned char bytes[100000];
    jvmtiClassDefinition d = {.class_byte_count = (jint)fread(bytes, 1, sizeof bytes, f), .class_bytes = bytes};
    jint n = 0; jclass *all; char *name;
    (*t)->GetLoadedClasses(t, &n, &all);
    for (int i = 0; i < n; i++) if (!(*t)->GetClassSignature(t, all[i], &name, NULL) && !strcmp(name, "LWord;")) d.klass = all[i];
    jvmtiError e = (*t)->RedefineClasses(t, 1, &d);
    if (e) printf("error %d ", e);
    fflush(stdout);
    return JNI_OK;
}
