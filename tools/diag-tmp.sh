set +e
ms=.artifacts/build/ci/src/cli/ms
for t in e1 e3 e4; do
  echo "=== BUILD $t"
  $ms build tests/lang/lists/zzdiag-$t.ms -o /tmp/prog-$t
  exe=/tmp/prog-$t; [ -f $exe.exe ] && exe=$exe.exe
  echo "--- RUN $t"; $exe; echo "exit=$?"
  echo "--- SYMS $t"
  if [ "$(uname)" = Darwin ]; then
    nm -n $exe | grep "ms\.d\." | head -40
    otool -l $exe | grep -iE "fixups|dyld_info|LC_DYLD|segname|sectname" | head -60
    xcrun dyldinfo -rebase $exe 2>&1 | head -60
    echo "--- BYTES"; otool -s __DATA_CONST __const $exe 2>&1 | head -60; otool -s __TEXT __const $exe 2>&1 | head -40; otool -s __DATA __const $exe 2>&1 | head -40
  else
    llvm-objdump -t $exe | grep "ms\.d\." | head -40
    llvm-objdump -h $exe | head -30
    echo "--- RDATA"; llvm-objdump -s --section=.rdata $exe | head -120
    echo "--- BASERELOC"; llvm-objdump --coff-base-reloc $exe | head -60
    echo "--- PEHDR"; llvm-objdump -p $exe | head -40
  fi
done
