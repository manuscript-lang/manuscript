# Set and Bool-map inserts copy the entry by constant size

`ms_map_insert` has plain fast paths for Int and String keys with 8-byte or Bool values. The slot layout and copy size are compile-time constants (`insert_int_plain`, `insert_str_plain` in `src/base/map.c`), so a `Set[Int]` add no longer goes through the generic layout walk.

Measured: 2M `Set[Int].add` plus 2M `contains` fell from 460 M to 281 M instructions (C `ms`: 431 M before the change). Extend by adding a size to the dispatch, never by naming a type.
