# The files of LLVM that this processor needs, from SwiftShader's CMakeLists.txt
/^set\(LLVM_LIST/ { on = 1 }
/^\)|^endif/      { on = 0 }
/^(else)?if\(ARCH/ { on = /"aarch64"/ }
on && /\.c/       { sub(/.*LLVM_DIR./, "llvm"); print }
