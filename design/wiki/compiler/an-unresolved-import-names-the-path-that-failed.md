# An unresolved import names the path that failed

`cannot find module ./lib/value.ms (looked for lib)` names the first part of the written path that does not exist, as C's `explain` does: relative to the working directory when it lies inside, otherwise absolute (`looked_for`, `tools/ms1/project/src/loader.ms`). A path that is neither relative nor an alias gets C's "imports require a relative path or alias" text. Only the first unresolved import of the project is reported, because C stops loading at the first module it cannot find.
