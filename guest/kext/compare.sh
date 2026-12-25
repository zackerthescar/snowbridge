#!/usr/bin/env bash
# compare a rebuilt kext binary with VIM's prebuilt: undefined imports, sections.  usage: guest/kext/compare.sh DIR
cd "$(dirname "$0")/../.."
P=third_party/vim/prebuilt/PassthroughOpenGL
for o in snowleopard lion; do
  A=$P/$o/Kernel/VMsvga2Accel.kext/Contents/MacOS/VMsvga2Accel; B=$1/$o/Kernel/VMsvga2Accel.kext/Contents/MacOS/VMsvga2Accel
  [ -f "$B" ] || { echo "missing $B"; exit 1; }
  echo "== $o"; echo "imports only in prebuilt (<) / rebuild (>):"
  diff <(llvm-nm -u "$A" | awk '{print $NF}' | sort) <(llvm-nm -u "$B" | awk '{print $NF}' | sort)
  diff <(llvm-objdump --macho --private-headers "$A" | grep -A1 sectname | grep -v -- -- | paste - - | awk '{print $2}') \
       <(llvm-objdump --macho --private-headers "$B" | grep -A1 sectname | grep -v -- -- | paste - - | awk '{print $2}') && echo "same section list"
done
