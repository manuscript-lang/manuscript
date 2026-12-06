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

/* Single-field structs (1, 2, 4, 8 bytes), 4-float HFA, non-HFA FloatDouble, Int2Byte, FloatPair, ThreeShort, Bytes16. */
typedef struct { signed char a; } OneByte;
typedef struct { short a; } OneShort;
typedef struct { int a; } OneInt;
typedef struct { float x; } OneFloat;
typedef struct { double x; } OneDouble;
typedef struct { float x, y, z, w; } Vec4;
typedef struct { float a; double b; } FloatDouble;
typedef struct { int a, b; signed char c; } Int2Byte;
typedef struct { float a, b; } FloatPair;
typedef struct { short a, b, c; } ThreeShort;
typedef struct {
  signed char b0, b1, b2, b3, b4, b5, b6, b7, b8, b9, b10, b11, b12, b13, b14, b15;
} Bytes16;

OneByte one_byte_make(signed char a) { OneByte v = {a}; return v; }
i64 one_byte_fold(OneByte v) { return v.a; }
OneShort one_short_make(short a) { OneShort v = {a}; return v; }
i64 one_short_fold(OneShort v) { return v.a; }
OneInt one_int_make(int a) { OneInt v = {a}; return v; }
i64 one_int_fold(OneInt v) { return v.a; }
OneFloat one_float_make(float x) { OneFloat v = {x}; return v; }
double one_float_fold(OneFloat v) { return v.x; }
OneDouble one_double_make(double x) { OneDouble v = {x}; return v; }
double one_double_fold(OneDouble v) { return v.x; }

Vec4 vec4_make(float x, float y, float z, float w) { Vec4 v = {x, y, z, w}; return v; }
double vec4_fold(Vec4 v) { return (double)(v.x * 1000 + v.y * 100 + v.z * 10 + v.w); }
double late_vec4(double a, double b, double c, double d, double e, Vec4 v, float tail) {
  return a + b + c + d + e + v.x * 1000 + v.y * 100 + v.z * 10 + v.w + tail;
}

FloatDouble float_double_make(float a, double b) { FloatDouble v = {a, b}; return v; }
double float_double_fold(FloatDouble v) { return (double)v.a * 10 + v.b; }
Int2Byte int2byte_make(int a, int b, signed char c) { Int2Byte v = {a, b, c}; return v; }
i64 int2byte_fold(Int2Byte v) { return v.a * 10000 + v.b * 100 + v.c; }
FloatPair float_pair_make(float a, float b) { FloatPair v = {a, b}; return v; }
double float_pair_fold(FloatPair v) { return (double)(v.a * 10 + v.b); }
ThreeShort three_short_make(short a, short b, short c) { ThreeShort v = {a, b, c}; return v; }
i64 three_short_fold(ThreeShort v) { return v.a * 10000 + v.b * 100 + v.c; }

Bytes16 bytes16_make(signed char base) {
  Bytes16 v = {base, (signed char)(base + 1), (signed char)(base + 2), (signed char)(base + 3),
               (signed char)(base + 4), (signed char)(base + 5), (signed char)(base + 6), (signed char)(base + 7),
               (signed char)(base + 8), (signed char)(base + 9), (signed char)(base + 10), (signed char)(base + 11),
               (signed char)(base + 12), (signed char)(base + 13), (signed char)(base + 14), (signed char)(base + 15)};
  return v;
}
i64 bytes16_fold(Bytes16 v) {
  return v.b0 + v.b1 + v.b2 + v.b3 + v.b4 + v.b5 + v.b6 + v.b7 + v.b8 + v.b9 + v.b10 + v.b11 + v.b12 + v.b13 + v.b14 +
         v.b15;
}

/* Spilled non-HFA structs of align 1, 2, 4, 1 followed by narrow stack scalars (exercises Apple arm64 packed stack). */
i64 late_non_hfa(i64 a0, i64 a1, i64 a2, i64 a3, i64 a4, i64 a5, i64 a6, i64 a7,
                 Tiny3 t3, ThreeShort ts, Triple tr, Bytes16 b16, signed char c, short s, int n, _Bool flag) {
  return a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + tiny3_fold(t3) + three_short_fold(ts) + triple_fold(tr) +
         bytes16_fold(b16) + c * 1000 + s * 10 + n + (flag ? 1 : 0);
}

/* Non-struct C function spilling narrow scalars past 8 integer registers. */
i64 many_narrow(i64 a0, i64 a1, i64 a2, i64 a3, i64 a4, i64 a5, i64 a6, i64 a7,
                signed char c, unsigned char uc, short s, unsigned short us, int n, unsigned int un, _Bool flag,
                float f) {
  return a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + c + uc + s + us + n + (i64)un + (flag ? 100000 : 0) + (i64)(f * 10);
}

/* Bool parameter beside a struct, Bool return value, and signed byte return value. */
_Bool bool_beside(Pair32 v, _Bool flag) { return flag && (v.quot + v.rem > 0); }
signed char signed_byte_ret(signed char x) { return (signed char)(-x); }
