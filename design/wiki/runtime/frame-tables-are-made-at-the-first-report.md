# Frame tables are made at the first report, not at start-up

`ms_frames_install` only records the tables; `ms_frames_tables` joins and sorts them the first time a fault report, a profile or a perf map asks (`src/runtime/core/frames.c`). A program with many functions and call sites (the self-hosted compiler) copied and checked every line entry before its first statement: 16 M instructions, 12 ms of every run (`ms1 help` 15 ms, now 3 ms).

A profile sample cannot allocate, so `ms_profile_prepare` makes the tables right after install when profiling is on. Keep any new reader of the tables behind `ms_frames_tables()`, and never read `installed_tables` directly.
