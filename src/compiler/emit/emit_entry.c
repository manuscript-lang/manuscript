/* Owns the program's C `main`. */
#include "compiler/emit/emit.h"

#include "compiler/mir/mir_tables.h"

void emit_entry_main(const MirModule *module, bool tables, MsStrBuild *out) {
  if (module->entry == MIR_NONE) {
    return;
  }
  ms_strbuild_printf(out,
                     "%sdeclare i32 @msrt_start(ptr, ptr, i32, ptr)\n\n"
                     "define i32 @main(i32 %%argc, ptr %%argv) {\n"
                     "  %%r = call i32 @msrt_start(ptr @\"" MIR_ENTRY_SYMBOL "\", ptr %s, i32 %%argc, ptr %%argv)\n"
                     "  ret i32 %%r\n}\n",
                     tables ? "@ms_tables = external global i8\n" : "", tables ? "@ms_tables" : "null");
}
