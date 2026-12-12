/* Owns the lint rule table of lint_rules.h: the rules in code order. */
#include "tooling/lint_rules.h"

#include <stddef.h>

#include "base/chars.h"

const MsLintRule MS_LINT_RULES[] = {
    {"MSL001", "Trailing whitespace", MS_LINT_WARNING,
     "delete the spaces or tabs at the end of the line; `ms check --only lint --fix` does it"},
    {"MSL002", "Missing final newline", MS_LINT_WARNING,
     "end the file with a newline; `ms check --only lint --fix` does it"},
    {"MSL102", "Unused import", MS_LINT_WARNING,
     "remove the import or use the name; `ms check --only lint --fix` removes it"},
    {"MSL103", "Unreachable statement", MS_LINT_WARNING,
     "delete the statement or the `return`, `break` or `continue` before it"},
    {"MSL106", "Match arm binding shadows a type or case", MS_LINT_ERROR,
     "rename the binding to a lowercase name, or write the case with its payload in a helper"},
    {"MSL107", "Nested match", MS_LINT_ERROR,
     "bind the outer payload with an early exit, use a compatible trailing `?`, or call a small helper"},
    {"MSL108", "nullable matched with only a payload arm and null", MS_LINT_WARNING,
     "use `if value := ... { ... }` with `else { ... }`, or a nullable method such as `get_or(default)` or `map`"},
    {"MSL109", "Result matched with only ok and error", MS_LINT_WARNING,
     "use a trailing `?`, `if value := ... { ... }` with `else { ... }`, or a Result method such as `get_or(default)`, `is_error` or `err`"},
    {"MSL111", "Loop that never waits or exits", MS_LINT_ERROR,
     "wait inside the loop (sleep, or wait on a promise or a pipe), or return"},
    {"MSL112", "Unconditional recursion", MS_LINT_ERROR,
     "add a base case that returns before the recursive call"},
    {"MSL114", "Resource closed at scope end with an uncalled flush", MS_LINT_ERROR,
     "call `name.flush()?` (or `sync`, `commit`) before the scope ends, or close the resource explicitly"},
    {"MSL115", "Promise dropped as soon as it is made", MS_LINT_WARNING,
     "bind the promise and call `wait()` on it, or pass it to `wait_all`; dropping a promise cancels it"},
    {"MSL116", "Undeclared effect", MS_LINT_WARNING,
     "permit it with `// ms: allow_effect <effect>` above the function or in the file header, or move the call to the caller, or take a capability parameter"},
    {"MSL117", "Integer literal interpolated into text", MS_LINT_WARNING,
     "drop the `f` so braces are plain text, or write `\\{4\\}` for literal braces in `f\"...\"` text; delete the braces to write the number"},
    {"MSL118", "Length compared with zero", MS_LINT_ERROR,
     "write `xs.is_empty()` or `not xs.is_empty()`; `ms check --only lint --fix` does it"},
    {"MSL121", "Default overridden by a one-line if", MS_LINT_ERROR,
     "write `x := if c { b } else { a }`; `ms check --only lint --fix` does it for a literal or name default"},
    {"MSL123", "Index loop that only reads xs[i]", MS_LINT_WARNING,
     "write `for item in xs { ... }` and use `item`"},
    {"MSL124", "Loop that appends or adds into a fresh accumulator", MS_LINT_WARNING,
     "write `xs.map(x => ...)`, `xs.filter(x => ...)` or `xs.sum()`"},
    {"MSL125", "Loop that appends every element", MS_LINT_WARNING,
     "write `out.extend(xs)`"},
    {"MSL126", "Binding returned on the next line", MS_LINT_ERROR,
     "write `return <expression>`"},
    {"MSL127", "Map entry rebuilt from its own lookup", MS_LINT_ERROR,
     "write `m[k] -= v` (or `+=`, `*=`, `/=`, `%=`)"},
    {"MSL128", "Final return the end of the function already makes", MS_LINT_ERROR,
     "delete the final `return ok()` (`Void!`) or `return` (`Void`)"},
    {"MSL130", "Statement get() on a Result", MS_LINT_WARNING,
     "write `call()?` in a function that returns a Result (`main` can return `Void!`), or `void call()` to ignore the outcome"},
    {"MSL131", "Result printed as a value", MS_LINT_WARNING,
     "write `call()?` in a function that returns a Result, or `if value := call() { ... }` to read the success"},
    {"MSL132", "slice result replaced by a fallback", MS_LINT_WARNING,
     "write `xs.slice(a, b)?`, or clamp the end with `min(end, xs.length())` before slicing"},
    {"MSL133", "`//` after an operand reads like floor division", MS_LINT_WARNING,
     "`//` starts a comment, so the number after it is ignored; Int `/` already truncates, so write `a / 2`"},
    {"MSL134", "Void value bound or printed", MS_LINT_WARNING,
     "call `xs.sort()` or `xs.reverse()` as a statement, or use `sorted()` or `reversed()` for a new list"},
    {"MSL135", "`to_string()` on Bytes", MS_LINT_WARNING,
     "`bytes.to_string()` renders `Bytes(104, 105)`; write `ok_or(bytes.decode_utf8(), Error(\"not UTF-8\", kind: \"EBADMSG\"))?` for the text"},
    {"MSL136", "Invalid effect directive", MS_LINT_ERROR,
     "use `// ms: allow_effect <pattern>` or `// ms: effect <name>` (user declarations may not use the reserved `std.*` prefix)"},
    {"MSL137", "File too long", MS_LINT_WARNING,
     "split the file by responsibility, or raise `file_lines` under `[lint.limits]` in ms.toml"},
    {"MSL138", "Function too long", MS_LINT_WARNING,
     "extract a helper for each step, or raise `function_lines` under `[lint.limits]` in ms.toml"},
    {"MSL139", "Too many parameters", MS_LINT_WARNING,
     "group related parameters into a record, or raise `parameters` under `[lint.limits]` in ms.toml"},
    {"MSL140", "Blocks nested too deeply", MS_LINT_WARNING,
     "return early, use `?`, or move the inner block into a helper"},
    {"MSL141", "Function too complex (cyclomatic)", MS_LINT_WARNING,
     "split the branches into helpers, or raise `cyclomatic` under `[lint.limits]` in ms.toml"},
    {"MSL142", "Function too complex (cognitive)", MS_LINT_WARNING,
     "flatten nested branches with early exits and helpers, or raise `cognitive` under `[lint.limits]` in ms.toml"},
    {"MSL143", "Pointer to Void", MS_LINT_WARNING,
     "declare `extern type Name` for the C type and write `Ptr[Name]` or `ConstPtr[Name]`; keep `Ptr[Void]` only for "
     "memory with no C type, and then allow it with `// ms: allow MSL143 <reason>`"},
    {"MSL156", "Integer literal converted at run time", MS_LINT_WARNING,
     "give the binding or parameter the integer type (`x UInt8 := 5`); the literal takes it and is range-checked at compile time"},
    {"MSL157", "Constant text parsed at run time", MS_LINT_WARNING,
     "write the pieces as a List or Map `const` instead of splitting fixed text with `lines()` or `split()`"},
    {"MSL158", "Private function that only forwards", MS_LINT_WARNING,
     "call the target where the wrapper is called, or give the wrapper work of its own; exported functions are exempt"},
    {"MSL159", "Banned word", MS_LINT_ERROR,
     "use the advice the message gives, or remove the word from `[lint.banned]` in ms.toml"},
    {"MSL160", "Internal: comment", MS_LINT_WARNING,
     "drop the `export` and the label so the helper is unexported, and describe what it does"},
    {"MSL149", "Redundant `= null` default", MS_LINT_WARNING,
     "delete `= null`: a `T?` parameter or field is null when no value is given"},
    {"MSL154", "Project too large", MS_LINT_WARNING,
     "split the project into packages, or raise `project_lines` under `[lint.limits]` in ms.toml"},
    {"MSL155", "Unknown lint rule or malformed allow comment", MS_LINT_ERROR,
     "name a rule `ms help` lists, and give `// ms: allow <code> <reason>` a reason"},
};

const size_t MS_LINT_RULE_COUNT = sizeof MS_LINT_RULES / sizeof MS_LINT_RULES[0];

const MsLintRule *ms_lint_rule(MsSpan code) {
  for (size_t i = 0; i < MS_LINT_RULE_COUNT; i++) {
    if (ms_ascii_equal_fold(ms_span_of_text(MS_LINT_RULES[i].code), code)) {
      return &MS_LINT_RULES[i];
    }
  }
  return NULL;
}
