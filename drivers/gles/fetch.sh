#!/bin/bash
# Development only: SwiftShader's source, only the parts we build (25 MB to download), with our changes.
set -euo pipefail
cd "$(dirname "$0")"
commit=103a69bd6c82980c967c2f4002c9a302ea67c716 to=../../swiftshader-src llvm=third_party/llvm-10.0
[[ ! -e $to ]] || { echo "$to is already there"; exit 0; }
trap 'rm -rf "$to.tmp"' EXIT
rm -rf "$to.tmp"; git init -q "$to.tmp"
git() { command git -C "$to.tmp" "$@"; }
git remote add origin https://github.com/google/swiftshader.git
git config remote.origin.promisor true; git config remote.origin.partialclonefilter blob:none; git config core.sparseCheckout true
{ printf '%s\n' '/*' '!/*/' /src/ /include/ /$llvm/ /third_party/{marl,SPIRV-Tools,SPIRV-Headers,astc-encoder}/
  for t in X86 ARM AMDGPU Hexagon PowerPC Mips SystemZ NVPTX WebAssembly RISCV AVR BPF Lanai MSP430 Sparc XCore ARC; do
    printf '%s\n' "!/$llvm/llvm/lib/Target/$t/" "!/$llvm/configs/common/lib/Target/$t/"
  done; } > "$to.tmp/.git/info/sparse-checkout"
git fetch -q --depth 1 --filter=blob:none origin $commit
git checkout -q FETCH_HEAD
command git -C "$to.tmp" apply "$PWD/droidcrate.patch"
mv "$to.tmp" "$to"
