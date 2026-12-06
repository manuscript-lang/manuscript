/* C functions that take and return structs by value, one per shape the C ABI classifies differently: the struct
 * argument of each is folded into one number, and each result is built from its scalar arguments. No headers, so it
 * builds with any C compiler for any target. */
typedef long long i64;

typedef struct { int quot, rem; } Pair32;
typedef struct { i64 a, b; } Pair64;
typedef struct { double x, y; } Point;
typedef struct { float x, y, z; } Vec3;
typedef struct { i64 id; double score; } Mixed;
typedef struct { int word; signed char tag; } Inner;
typedef struct { Inner inner; signed char last; } Nested;
typedef struct { signed char small; _Bool flag; short half; int full; } Narrow;

i64 pair32_fold(Pair32 v) { return v.quot * 100 + v.rem; }
Pair32 pair32_make(int q, int r) { Pair32 v = {q, r}; return v; }
i64 pair64_fold(Pair64 v) { return v.a * 1000 + v.b; }
Pair64 pair64_make(i64 a, i64 b) { Pair64 v = {a, b}; return v; }
double point_fold(Point v) { return v.x * 10 + v.y; }
Point point_make(double x, double y) { Point v = {x, y}; return v; }
double vec3_fold(Vec3 v) { return (double)(v.x * 100 + v.y * 10 + v.z); }
Vec3 vec3_make(float x, float y, float z) { Vec3 v = {x, y, z}; return v; }
double mixed_fold(Mixed v) { return (double)v.id * 10 + v.score; }
Mixed mixed_make(i64 id, double score) { Mixed v = {id, score}; return v; }
i64 nested_fold(Nested v) { return v.inner.word * 10000 + v.inner.tag * 100 + v.last; }
Nested nested_make(int word, signed char tag, signed char last) { Nested v = {{word, tag}, last}; return v; }
i64 narrow_fold(Narrow v) { return v.small * 1000000 + v.flag * 100000 + v.half * 100 + v.full; }
Narrow narrow_make(signed char small, _Bool flag, short half, int full) { Narrow v = {small, flag, half, full}; return v; }

/* Registers run out before the struct, so it goes on the stack; with one register still free (squeeze_pair on System V,
 * late_point on both), the argument after it takes that register. */
i64 late_pair(i64 a, i64 b, i64 c, i64 d, i64 e, i64 f, i64 g, Pair64 v, i64 h) {
  return a + b + c + d + e + f + g + v.a * 1000 + v.b * 100 + h;
}
double late_point(double a, double b, double c, double d, double e, double f, double g, Point v, double h) {
  return a + b + c + d + e + f + g + v.x * 1000 + v.y * 100 + h;
}
i64 squeeze_pair(i64 a, i64 b, i64 c, i64 d, i64 e, Pair64 v, i64 h) {
  return a + b + c + d + e + v.a * 1000 + v.b * 100 + h * 10000;
}

/* An eightbyte holding an int and a float is INTEGER (System V); 12 bytes pass by address on Win64. */
typedef struct { int n; float f; } IntFloat;
typedef struct { int a, b, c; } Triple;
/* Floats through a nested struct still form one homogeneous float aggregate (AAPCS64). */
typedef struct { float x, y; } Flat;
typedef struct { Flat at; float z; } Space;
/* A pointer field. */
typedef struct { const int *p; i64 n; } Handle;
static const int handle_target = 41;

double int_float_fold(IntFloat v) { return v.n * 10 + v.f; }
IntFloat int_float_make(int n, float f) { IntFloat v = {n, f}; return v; }
i64 triple_fold(Triple v) { return v.a * 10000 + v.b * 100 + v.c; }
Triple triple_make(int a, int b, int c) { Triple v = {a, b, c}; return v; }
double space_fold(Space v) { return v.at.x * 100 + v.at.y * 10 + v.z; }
Space space_make(float x, float y, float z) { Space v = {{x, y}, z}; return v; }
/* A float struct that no longer fits: Apple packs its members and the Float32 after it at their own size. */
double late_space(double a, double b, double c, double d, double e, double f, double g, Space v, float h) {
  return a + b + c + d + e + f + g + v.at.x * 1000 + v.at.y * 100 + v.z * 10 + h;
}
Handle handle_make(i64 n) { Handle v = {&handle_target, n}; return v; }
i64 handle_fold(Handle v) { return *v.p * 1000 + v.n; }
i64 signed_beside(Pair64 v, signed char x, short y) { return v.a * 1000000 + x * 1000 + y; }

/* SSE then INTEGER (System V), and a 3-byte struct (Win64 passes it by address, returns it through a hidden pointer). */
typedef struct { double d; int n; } DoubleInt;
typedef struct { signed char a, b, c; } Tiny3;

double double_int_fold(DoubleInt v) { return v.d * 10 + v.n; }
DoubleInt double_int_make(double d, int n) { DoubleInt v = {d, n}; return v; }
i64 tiny3_fold(Tiny3 v) { return v.a * 10000 + v.b * 100 + v.c; }
Tiny3 tiny3_make(signed char a, signed char b, signed char c) { Tiny3 v = {a, b, c}; return v; }
