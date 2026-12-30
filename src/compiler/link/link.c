/* Owns the shared link workflow (`link_executable`), command-line builder helpers, and symbol advice (see link.h). */
#include "compiler/link/link.h"

#include "base/alloc.h"
#include "base/clock.h"
#include "base/fatal.h"
#include "base/file.h"
#include "base/list.h"
#include "base/path.h"
#include "base/process.h"
#include "base/search.h"

MS_LIST_DEFINE(LinkArgList, link_arg_list, MsString)

typedef struct LinkJob {
  const LinkOptions *options; /* borrowed */
  const LinkRequest *request; /* borrowed */
  LinkArgList args;           /* owned: the lld command line */
  MsString scratch;           /* owned: a directory made for this link and removed afterwards; empty if none */
  bool has_debug;             /* whether the object or inputs carry debug info */
} LinkJob;

MS_NODISCARD static bool link_host_prepare(LinkJob *job, MsStrBuild *why);
MS_NODISCARD static bool link_host_finish(LinkJob *job, bool linked, MsStrBuild *why);
static void link_host_advice(bool musl, MsStrBuild *out);

static void link_job_push(LinkJob *job, MsSpan argument) { link_arg_list_push(&job->args, ms_string_from_span(argument)); }
static void link_job_push_text(LinkJob *job, const char *literal) { link_job_push(job, ms_span_of_text(literal)); }
static void link_job_push_all(LinkJob *job, const char *const *literals, size_t count) {
  for (size_t i = 0; i < count; i++) link_job_push_text(job, literals[i]);
}

#if !defined(__APPLE__)
static void link_job_push_in(LinkJob *job, MsSpan directory, const char *name) {
  MsStrBuild path = ms_strbuild_new();
  ms_path_append_joined(&path, directory, ms_span_of_text(name));
  link_job_push(job, ms_strbuild_span(&path));
  ms_strbuild_free(&path);
}
#endif

static MsString link_suffix(MsSpan base, const char *suffix) {
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append(&out, base);
  ms_strbuild_append_text(&out, suffix);
  return ms_strbuild_finish(&out);
}

/* The text after each `undefined symbol: ` marker, up to the end of its line without trailing spaces. */
static bool next_undefined(MsSpan *rest, MsSpan *name) {
  const MsSpan marker = ms_span_of_text("undefined symbol: ");
  const size_t at = ms_find(rest->ptr, rest->len, marker.ptr, marker.len);
  if (at == SIZE_MAX) return false;
  size_t start = at + marker.len, end = start;
  while (end < rest->len && rest->ptr[end] != '\n' && rest->ptr[end] != '\r') end++;
  *name = ms_span_of(rest->ptr + start, end - start);
  while (name->len > 0 && name->ptr[name->len - 1] == ' ') name->len--;
  *rest = ms_span_of(rest->ptr + end, rest->len - end);
  return true;
}

static void link_foreign_advice(MsSpan detail, MsStrBuild *out) {
  MsSpan rest = detail, name = ms_span_of(NULL, 0);
  while (next_undefined(&rest, &name)) {
    if (ms_span_starts_with_text(name, "msrt_") || ms_span_starts_with_text(name, "msstd_")) continue;
    ms_strbuild_append(out, name);
    ms_strbuild_append_text(out, " is not part of the Manuscript runtime; if an extern fn declares it, pass the "
                                 "object or static library that defines it with --link <file>");
    return;
  }
  ms_strbuild_append_text(out, "A missing symbol or library usually means the Manuscript runtime does not match this "
                               "compiler, not a mistake in your source; reinstall ms");
}

static void job_free(LinkJob *job) {
  for (size_t i = 0; i < job->args.len; i++) ms_string_release(&job->args.ptr[i]);
  link_arg_list_free(&job->args);
  ms_string_release(&job->scratch);
}

enum { RSP_ARG_THRESHOLD = 64, RSP_BYTE_THRESHOLD = 8192 };

/* Appends one argument quoted for lld's response-file parser (Windows vs POSIX rules). */
static void append_rsp_arg(MsStrBuild *out, MsSpan arg) {
  ms_strbuild_append_byte(out, '"');
#ifdef _WIN32
  size_t backslashes = 0;
  for (size_t i = 0; i < arg.len; i++) {
    const uint8_t c = arg.ptr[i];
    if (c == '\\') { backslashes++; continue; }
    for (size_t k = 0; k < (c == '"' ? backslashes * 2 + 1 : backslashes); k++) ms_strbuild_append_byte(out, '\\');
    ms_strbuild_append_byte(out, c);
    backslashes = 0;
  }
  for (size_t k = 0; k < backslashes * 2; k++) ms_strbuild_append_byte(out, '\\');
#else
  for (size_t i = 0; i < arg.len; i++) {
    const uint8_t c = arg.ptr[i];
    if (c == '"' || c == '\\') ms_strbuild_append_byte(out, '\\');
    ms_strbuild_append_byte(out, c);
  }
#endif
  ms_strbuild_append_text(out, "\"\n");
}

static bool run_lld(LinkJob *job, MsStrBuild *why) {
  size_t total_bytes = 0, argc = 0;
  for (size_t i = 1; i < job->args.len; i++) total_bytes += ms_string_span(&job->args.ptr[i]).len + 1;
  const bool use_rsp = (job->args.len > RSP_ARG_THRESHOLD || total_bytes > RSP_BYTE_THRESHOLD) && job->args.len >= 4;
  MsString rsp_path = ms_string_empty(), rsp_arg = ms_string_empty();
  MsSpan rsp_argv[4], *argv = NULL;

  if (use_rsp) {
    const size_t prefix = ms_span_is_text(ms_string_span(&job->args.ptr[1]), "-flavor") ? 3 : 1;
    rsp_path = link_suffix(job->request->output, ".link.rsp");
    MsStrBuild body = ms_strbuild_new();
    for (size_t i = prefix; i < job->args.len; i++) append_rsp_arg(&body, ms_string_span(&job->args.ptr[i]));
    const bool wrote = ms_file_write(ms_string_span(&rsp_path), ms_strbuild_span(&body));
    ms_strbuild_free(&body);
    if (!wrote) {
      ms_strbuild_append_text(why, "cannot write linker response file ");
      ms_strbuild_append(why, ms_string_span(&rsp_path));
      ms_string_release(&rsp_path);
      return false;
    }
    MsStrBuild at = ms_strbuild_new();
    ms_strbuild_append_byte(&at, '@');
    ms_strbuild_append(&at, ms_string_span(&rsp_path));
    rsp_arg = ms_strbuild_finish(&at);
    for (size_t i = 0; i < prefix; i++) rsp_argv[i] = ms_string_span(&job->args.ptr[i]);
    rsp_argv[prefix] = ms_string_span(&rsp_arg);
    argv = rsp_argv;
    argc = prefix + 1;
  } else {
    size_t argv_bytes = 0;
    if (!ms_size_mul(job->args.len, sizeof(MsSpan), &argv_bytes)) ms_fatal(MS_FATAL_OVERFLOW, "argument count");
    argv = ms_alloc(argv_bytes);
    for (size_t i = 0; i < job->args.len; i++) argv[i] = ms_string_span(&job->args.ptr[i]);
    argc = job->args.len;
  }

  MsString log = link_suffix(job->request->output, ".link.log");
  MsProcessSpec spec = {.argv = argv, .argc = argc, .directory = ms_span_of(NULL, 0), .log_path = ms_string_span(&log)};
  MsStrBuild detail = ms_strbuild_new();
  const bool ok = ms_process_run_logged(ms_span_of_text("the bundled linker"), &spec, &detail);
  if (!ok) {
    ms_strbuild_append_text(why, "linking failed; the linker output follows. ");
    link_foreign_advice(ms_strbuild_span(&detail), why);
    link_host_advice(job->options->musl, why);
    ms_strbuild_append_text(why, ":\n");
    ms_strbuild_append(why, ms_strbuild_span(&detail));
  }
  ms_strbuild_free(&detail);
  ms_path_remove(ms_string_span(&log));
  ms_string_release(&log);
  if (use_rsp) { ms_path_remove(ms_string_span(&rsp_path)); ms_string_release(&rsp_path); ms_string_release(&rsp_arg); }
  else ms_free(argv);
  return ok;
}

bool link_executable(const LinkOptions *options, const LinkRequest *request, MsStrBuild *why) {
  LinkJob job = {.options = options, .request = request, .scratch = ms_string_empty()};
  const bool report = ms_build_times_enabled();
  int64_t mark = ms_clock_ns();
  bool ok = link_host_prepare(&job, why);
  ms_build_time_step(report, "  prepare", &mark);
  if (ok) ok = run_lld(&job, why);
  ms_build_time_step(report, "  lld", &mark);
  ok = link_host_finish(&job, ok, why) && ok;
  ms_build_time_step(report, "  finish", &mark);
  job_free(&job);
  return ok;
}

/* ---- host linkers and glibc 2.28 floor stubs (formerly link_hosts.c) ---- */

#if defined(_WIN32)

#if defined(__aarch64__)
#define MACHINE "arm64pe"
#else
#define MACHINE "i386pep"
#endif

static const char *const win_libraries[] = {
    "libmingw32.a", "libunwind.a", "libmoldname.a", "libmingwex.a", "libucrt.a", "libadvapi32.a", "libbcrypt.a",
    "libcrypt32.a", "libdbghelp.a", "libntdll.a", "libsecur32.a", "libshell32.a", "libuser32.a", "libuserenv.a",
    "libiphlpapi.a", "libpsapi.a", "libole32.a", "libws2_32.a", "libsynchronization.a", "libclang_rt.builtins.a",
    "libkernel32.a"};

static bool link_host_prepare(LinkJob *job, MsStrBuild *why) {
  (void)why;
  const LinkOptions *o = job->options;
  const char *const head[] = {"-flavor", "gnu", "-m", MACHINE, "--gc-sections", "--subsystem", "console",
                              "--no-insert-timestamp", "-o"};
  link_job_push(job, o->lld);
  link_job_push_all(job, head, MS_COUNT_OF(head));
  link_job_push(job, job->request->output);
  if (o->strip) link_job_push_text(job, "--strip-all");
  link_job_push_in(job, o->files, "crt2.o");
  link_job_push(job, job->request->object);
  link_job_push_text(job, "--start-group");
  for (size_t i = 0; i < job->request->input_count; i++) link_job_push(job, job->request->inputs[i]);
  for (size_t i = 0; i < MS_COUNT_OF(win_libraries); i++) link_job_push_in(job, o->files, win_libraries[i]);
  link_job_push_text(job, "--end-group");
  return true;
}

static bool link_host_finish(LinkJob *job, bool linked, MsStrBuild *why) {
  const MsSpan output = job->request->output;
  if (!linked || ms_file_is_regular(output) || ms_path_ext(ms_path_file_name(output)).len > 0) return true;
  MsString renamed = link_suffix(output, ".exe");
  const bool ok = !ms_file_is_regular(ms_string_span(&renamed)) || ms_file_rename(ms_string_span(&renamed), output);
  if (!ok) { ms_strbuild_append_text(why, "cannot place the executable "); ms_strbuild_append(why, output); }
  ms_string_release(&renamed);
  return ok;
}

static void link_host_advice(bool musl, MsStrBuild *out) { (void)musl; (void)out; }

#elif defined(__APPLE__)

#include "base/chars.h"
#include "base/intern.h"
#include "base/process.h"

#if defined(__aarch64__)
#define ARCH "arm64"
#else
#define ARCH "x86_64"
#endif

#define MACHO_MAGIC_64 0xfeedfacfu

enum {
  LC_SEGMENT_64 = 0x19, LC_SYMTAB = 0x2, N_EXT = 0x01, N_PEXT = 0x10, N_STAB = 0xe0, N_TYPE = 0x0e,
  HEADER_SIZE = 32, SEGMENT_SIZE = 72, SECTION_SIZE = 80, NLIST_SIZE = 16,
  ARCHIVE_HEADER_SIZE = 60, ARCHIVE_SIZE_OFFSET = 48, ARCHIVE_SIZE_DIGITS = 10,
  LIBRARY_SYSTEM = 0, LIBRARY_SECURITY, LIBRARY_CORE, LIBRARY_CONFIGURATION, LIBRARY_COUNT
};

typedef struct MachoSymbols { MsSpanList defined, undefined; bool debug; } MachoSymbols;
typedef struct SdkLibrary { const char *file, *install_name; MsNames symbols; } SdkLibrary;
MS_LIST_DEFINE(FileList, file_list, MsBytes)

static bool within(size_t length, uint64_t at, uint64_t size) { return at <= length && size <= length - at; }
static uint32_t word32(MsSpan data, size_t at) { return ms_load32(data.ptr + at); }

static void note_debug_sections(MsSpan data, size_t cmd, uint32_t size, MachoSymbols *out) {
  const uint32_t sections = word32(data, cmd + 64);
  const MsSpan wanted = ms_span_of((const uint8_t *)"__debug_info", sizeof "__debug_info");
  for (uint32_t i = 0; i < sections && SEGMENT_SIZE + (size_t)(i + 1) * SECTION_SIZE <= size; i++) {
    out->debug = out->debug || ms_span_starts_with(ms_span_of(data.ptr + cmd + SEGMENT_SIZE + (size_t)i * SECTION_SIZE, SECTION_SIZE), wanted);
  }
}

static void note_symbol(MsSpan data, size_t entry, size_t strings, uint32_t string_size, MachoSymbols *out) {
  const uint32_t name = word32(data, entry);
  const uint8_t type = data.ptr[entry + 4];
  if ((type & N_STAB) != 0 || (type & (N_EXT | N_PEXT)) != N_EXT || name >= string_size) return;
  size_t len = 0;
  while (name + len < string_size && data.ptr[strings + name + len] != 0) len++;
  if (len == 0) return;
  const bool undef = (type & N_TYPE) == 0 && ms_load64(data.ptr + entry + 8) == 0;
  ms_span_list_push(undef ? &out->undefined : &out->defined, ms_span_of(data.ptr + strings + name, len));
}

static void read_object(MsSpan data, MachoSymbols *out) {
  if (data.len < HEADER_SIZE || word32(data, 0) != MACHO_MAGIC_64) return;
  const uint32_t commands = word32(data, 16);
  size_t at = HEADER_SIZE;
  for (uint32_t i = 0; i < commands && within(data.len, at, 8); i++) {
    const uint32_t cmd = word32(data, at), size = word32(data, at + 4);
    if (size < 8 || !within(data.len, at, size)) return;
    if (cmd == LC_SEGMENT_64 && size >= SEGMENT_SIZE) note_debug_sections(data, at, size, out);
    else if (cmd == LC_SYMTAB && size >= 24) {
      const uint32_t so = word32(data, at + 8), sc = word32(data, at + 12), sto = word32(data, at + 16), sts = word32(data, at + 20);
      if (within(data.len, so, (uint64_t)sc * NLIST_SIZE) && within(data.len, sto, sts)) {
        for (uint32_t k = 0; k < sc; k++) note_symbol(data, so + (size_t)k * NLIST_SIZE, sto, sts, out);
      }
    }
    at += size;
  }
}

static size_t decimal(MsSpan field) {
  size_t v = 0;
  for (size_t i = 0; i < field.len && ms_ascii_is_digit(field.ptr[i]); i++) v = v * 10 + (size_t)(field.ptr[i] - '0');
  return v;
}

static void macho_collect(MsSpan data, MachoSymbols *out) {
  const MsSpan magic = ms_span_of_text("!<arch>\n");
  if (!ms_span_starts_with(data, magic)) { read_object(data, out); return; }
  for (size_t at = magic.len; within(data.len, at, ARCHIVE_HEADER_SIZE);) {
    const MsSpan hdr = ms_span_of(data.ptr + at, ARCHIVE_HEADER_SIZE);
    const size_t size = decimal(ms_span_of(hdr.ptr + ARCHIVE_SIZE_OFFSET, ARCHIVE_SIZE_DIGITS)), body = at + ARCHIVE_HEADER_SIZE;
    if (!within(data.len, body, size)) return;
    const size_t skip = ms_span_starts_with_text(hdr, "#1/") ? decimal(ms_span_of(hdr.ptr + 3, 13)) : 0;
    if (skip <= size) read_object(ms_span_of(data.ptr + body + skip, size - skip), out);
    at = body + size + (size & 1);
  }
}

static size_t library_of(MsSpan n) {
  if (ms_span_starts_with_text(n, "_Sec") || ms_span_starts_with_text(n, "_kSec")) return LIBRARY_SECURITY;
  if (ms_span_starts_with_text(n, "_CF") || ms_span_starts_with_text(n, "_kCF")) return LIBRARY_CORE;
  if (ms_span_starts_with_text(n, "_SC") || ms_span_starts_with_text(n, "_kSC")) return LIBRARY_CONFIGURATION;
  return LIBRARY_SYSTEM;
}

static bool write_stub(MsSpan sdk, const SdkLibrary *lib, MsStrBuild *why) {
  MsStrBuild path = ms_strbuild_new(), text = ms_strbuild_new();
  ms_path_append_joined(&path, sdk, ms_span_of_text(lib->file));
  const MsSpan full = ms_strbuild_span(&path);
  ms_strbuild_append_text(&text, "--- !tapi-tbd\ntbd-version: 4\ntargets: [ " ARCH "-macos ]\ninstall-name: '");
  ms_strbuild_append_text(&text, lib->install_name);
  ms_strbuild_append_text(&text, "'\ncurrent-version: 1\nexports:\n  - targets: [ " ARCH "-macos ]\n    symbols: [");
  for (size_t i = 1, n = ms_names_count(&lib->symbols); i < n; i++) {
    ms_strbuild_append_text(&text, i == 1 ? "\n      '" : ",\n      '");
    ms_strbuild_append(&text, ms_names_span(&lib->symbols, (MsName)i));
    ms_strbuild_append_byte(&text, '\'');
  }
  ms_strbuild_append_text(&text, " ]\n...\n");
  const bool ok = ms_dir_make_all(ms_path_parent(full)) && ms_file_write(full, ms_strbuild_span(&text));
  if (!ok) { ms_strbuild_append_text(why, "cannot write the SDK stubs: "); ms_strbuild_append(why, full); }
  ms_strbuild_free(&path); ms_strbuild_free(&text);
  return ok;
}

static bool link_sdk_stubs(MsSpan sdk, const MachoSymbols *symbols, MsStrBuild *why) {
  SdkLibrary libs[LIBRARY_COUNT] = {
      [LIBRARY_SYSTEM] = {.file = "usr/lib/libSystem.tbd", .install_name = "/usr/lib/libSystem.B.dylib"},
      [LIBRARY_SECURITY] = {.file = "System/Library/Frameworks/Security.framework/Security.tbd",
                            .install_name = "/System/Library/Frameworks/Security.framework/Versions/A/Security"},
      [LIBRARY_CORE] = {.file = "System/Library/Frameworks/CoreFoundation.framework/CoreFoundation.tbd",
                        .install_name = "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"},
      [LIBRARY_CONFIGURATION] = {.file = "System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration.tbd",
                                 .install_name = "/System/Library/Frameworks/SystemConfiguration.framework/Versions/A/SystemConfiguration"}};
  MsNames defined;
  ms_names_init(&defined);
  for (size_t i = 0; i < LIBRARY_COUNT; i++) ms_names_init(&libs[i].symbols);
  for (size_t i = 0; i < symbols->defined.len; i++) (void)ms_names_intern(&defined, symbols->defined.ptr[i]);
  MsName found = 0;
  for (size_t i = 0; i < symbols->undefined.len; i++) {
    const MsSpan name = symbols->undefined.ptr[i];
    if (!ms_names_find(&defined, name, &found)) (void)ms_names_intern(&libs[library_of(name)].symbols, name);
  }
  (void)ms_names_intern(&libs[LIBRARY_SYSTEM].symbols, ms_span_of_text("dyld_stub_binder"));
  bool ok = true;
  for (size_t i = 0; i < LIBRARY_COUNT; i++) { ok = ok && write_stub(sdk, &libs[i], why); ms_names_free(&libs[i].symbols); }
  ms_names_free(&defined);
  return ok;
}

static bool collect_symbols(const LinkJob *job, FileList *files, MachoSymbols *symbols, MsStrBuild *why) {
  const LinkRequest *r = job->request;
  for (size_t i = 0; i <= r->input_count; i++) {
    const MsSpan path = i == 0 ? r->object : r->inputs[i - 1];
    MsBytes bytes = {0};
    if (!ms_file_read(path, &bytes)) { ms_strbuild_append_text(why, "cannot read "); ms_strbuild_append(why, path); return false; }
    file_list_push(files, bytes);
    macho_collect(ms_bytes_span(&files->ptr[files->len - 1]), symbols);
  }
  return true;
}

static MsString absolute(MsSpan path) {
  if (path.len > 0 && path.ptr[0] == '/') return ms_string_from_span(path);
  MsString cur = ms_string_empty();
  if (!ms_dir_current(&cur)) return ms_string_from_span(path);
  MsStrBuild joined = ms_strbuild_new();
  ms_path_append_joined(&joined, ms_string_span(&cur), path);
  ms_string_release(&cur);
  return ms_strbuild_finish(&joined);
}

static bool stage_stubs(LinkJob *job, MsStrBuild *why) {
  if (!ms_dir_make_temp(job->options->files, ms_span_of_text(".sdk-"), &job->scratch)) {
    ms_strbuild_append_text(why, "cannot stage the SDK stubs in "); ms_strbuild_append(why, job->options->files); return false;
  }
  FileList files = {0}; MachoSymbols symbols = {0};
  const bool ok = collect_symbols(job, &files, &symbols, why) && link_sdk_stubs(ms_string_span(&job->scratch), &symbols, why);
  job->has_debug = symbols.debug;
  ms_span_list_free(&symbols.defined); ms_span_list_free(&symbols.undefined);
  for (size_t i = 0; i < files.len; i++) ms_bytes_free(&files.ptr[i]);
  file_list_free(&files);
  return ok;
}

static bool objects_share_dir(const LinkRequest *r, MsSpan dir) {
  for (size_t i = 0; i < r->input_count; i++) {
    if (!ms_span_is_text(ms_path_ext(r->inputs[i]), ".o")) continue;
    MsString abs = absolute(r->inputs[i]);
    const bool same = ms_span_equal(ms_path_parent(ms_string_span(&abs)), dir);
    ms_string_release(&abs);
    if (!same) return false;
  }
  return true;
}

static bool link_host_prepare(LinkJob *job, MsStrBuild *why) {
  if (!stage_stubs(job, why)) return false;
  const char *const head[] = {"-flavor", "darwin", "-arch", ARCH, "-platform_version", "macos", "12.0", "12.0", "-syslibroot"};
  const char *const tail[] = {"-lSystem", "-framework", "Security", "-framework", "CoreFoundation", "-framework", "SystemConfiguration"};
  link_job_push(job, job->options->lld);
  link_job_push_all(job, head, MS_COUNT_OF(head));
  link_job_push(job, ms_string_span(&job->scratch));
  link_job_push_text(job, "-dead_strip");
  /* Workaround: remove once lld fixes adrp optimization-hint clobbering (#1748). */
  link_job_push_text(job, "-ignore_optimization_hints");
  if (job->options->strip) link_job_push_text(job, "-x");
  MsString object = absolute(job->request->object), output = absolute(job->request->output);
  const MsSpan obj_dir = ms_path_parent(ms_string_span(&object));
  if (objects_share_dir(job->request, obj_dir)) {
    link_job_push_text(job, "-oso_prefix");
    const bool has_sep = obj_dir.len > 0 && obj_dir.ptr[obj_dir.len - 1] == '/';
    link_job_push(job, obj_dir.len == 0 || has_sep ? obj_dir : ms_span_of(obj_dir.ptr, obj_dir.len + 1));
  }
  link_job_push_text(job, "-o"); link_job_push(job, ms_string_span(&output)); link_job_push(job, ms_string_span(&object));
  for (size_t i = 0; i < job->request->input_count; i++) {
    MsString in = absolute(job->request->inputs[i]); link_job_push(job, ms_string_span(&in)); ms_string_release(&in);
  }
  link_job_push_all(job, tail, MS_COUNT_OF(tail));
  ms_string_release(&object); ms_string_release(&output);
  return true;
}

static bool make_companion(LinkJob *job, MsStrBuild *why) {
  if (!job->has_debug || !ms_process_find(ms_span_of_text("dsymutil"))) return true;
  MsString object = absolute(job->request->object), output = absolute(job->request->output);
  MsString comp = link_suffix(ms_string_span(&output), ".dSYM"), log = link_suffix(ms_string_span(&output), ".dsym.log");
  const MsSpan obj_dir = ms_path_parent(ms_string_span(&object));
  MsSpan argv[] = {ms_span_of_text("dsymutil"), ms_string_span(&output), ms_span_of_text("-o"), ms_string_span(&comp)};
  MsProcessSpec spec = {.argv = argv, .argc = MS_COUNT_OF(argv),
                        .directory = objects_share_dir(job->request, obj_dir) ? obj_dir : ms_span_of_text("/"),
                        .log_path = ms_string_span(&log)};
  const bool ok = ms_process_run_logged(ms_span_of_text("dsymutil"), &spec, why);
  ms_path_remove(ms_string_span(&log));
  ms_string_release(&log); ms_string_release(&comp); ms_string_release(&object); ms_string_release(&output);
  return ok;
}

static bool link_host_finish(LinkJob *job, bool linked, MsStrBuild *why) {
  if (!ms_string_is_empty(&job->scratch)) ms_path_remove_tree(ms_string_span(&job->scratch));
  return !linked || job->request->temporary || make_companion(job, why);
}

static void link_host_advice(bool musl, MsStrBuild *out) { (void)musl; (void)out; }

#else

#include "base/alloc.h"
#include "base/bytes.h"
#include "base/chars.h"
#include "base/intern.h"
#include "base/process.h"

#if defined(__aarch64__)
#define LOADER_NAME "ld-linux-aarch64.so.1"
#define LOADER_PATH "/lib/ld-linux-aarch64.so.1"
#define ELF_MACHINE 183u /* EM_AARCH64 */
#else
#define LOADER_NAME "ld-linux-x86-64.so.2"
#define LOADER_PATH "/lib64/ld-linux-x86-64.so.2"
#define ELF_MACHINE 62u /* EM_X86_64 */
#endif

static const char *const glibc_libraries[] = {"libpthread.so.0", "libc.so.6", "libm.so.6", "libdl.so.2", "librt.so.1", LOADER_NAME};
enum { FIELD_COUNT = 6, FIELD_WITH_SIZE = 4, FIELD_ALIAS = 5 };

typedef struct GlibcExport { MsSpan soname, version, name, alias_of; bool data; uint64_t size; } GlibcExport;
MS_LIST_DEFINE(GlibcExportList, glibc_export_list, GlibcExport)

static size_t split_fields(MsSpan line, MsSpan fields[FIELD_COUNT]) {
  size_t count = 0, i = 0;
  while (i < line.len && count < FIELD_COUNT) {
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) i++;
    const size_t start = i;
    while (i < line.len && line.ptr[i] != ' ' && line.ptr[i] != '\t') i++;
    if (i > start) fields[count++] = ms_span_of(line.ptr + start, i - start);
  }
  return count;
}

static uint64_t parse_hex(MsSpan digits) {
  uint64_t value = 0; uint32_t d = 0;
  const size_t start = digits.len > 2 && digits.ptr[0] == '0' && digits.ptr[1] == 'x' ? 2 : 0;
  for (size_t i = start; i < digits.len && ms_hex_digit_value(digits.ptr[i], &d); i++) value = value * 16 + d;
  return value;
}

static void glibc_table_parse(MsSpan text, GlibcExportList *out) {
  for (size_t at = 0; at < text.len;) {
    size_t end = at;
    while (end < text.len && text.ptr[end] != '\n') end++;
    MsSpan f[FIELD_COUNT];
    const size_t n = split_fields(ms_span_of(text.ptr + at, end - at), f);
    if (n >= FIELD_WITH_SIZE && f[0].ptr[0] != '#') {
      const bool data = f[3].ptr[0] == 'D';
      glibc_export_list_push(out, (GlibcExport){.soname = f[0], .version = f[1], .name = f[2], .data = data,
                                                .size = data && n > FIELD_WITH_SIZE ? parse_hex(f[FIELD_WITH_SIZE]) : 0,
                                                .alias_of = data && n > FIELD_ALIAS ? f[FIELD_ALIAS] : (MsSpan){0}});
    }
    at = end + 1;
  }
}

static MsString path_in(MsSpan dir, MsSpan name, const char *suffix) {
  MsStrBuild p = ms_strbuild_new();
  ms_path_append_joined(&p, dir, name);
  ms_strbuild_append_text(&p, suffix);
  return ms_strbuild_finish(&p);
}

static void elf_u16(MsStrBuild *o, uint16_t v) { const uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)}; ms_strbuild_append(o, ms_span_of(b, 2)); }
static void elf_u32(MsStrBuild *o, uint32_t v) { const uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)}; ms_strbuild_append(o, ms_span_of(b, 4)); }
static void elf_u64(MsStrBuild *o, uint64_t v) { elf_u32(o, (uint32_t)v); elf_u32(o, (uint32_t)(v >> 32)); }
static void elf_pad8(MsStrBuild *o) { static const uint8_t z[8] = {0}; const size_t r = ms_strbuild_length(o) & 7u; if (r) ms_strbuild_append(o, ms_span_of(z, 8u - r)); }
static void elf_shdr(MsStrBuild *o, uint32_t n, uint32_t ty, uint64_t fl, uint64_t off, uint64_t sz, uint32_t lk, uint32_t inf, uint64_t al, uint64_t es) {
  elf_u32(o, n); elf_u32(o, ty); elf_u64(o, fl); elf_u64(o, 0); elf_u64(o, off); elf_u64(o, sz); elf_u32(o, lk); elf_u32(o, inf); elf_u64(o, al); elf_u64(o, es);
}
static void elf_sym(MsStrBuild *o, uint32_t n, uint8_t inf, uint16_t sh, uint64_t val, uint64_t sz) {
  elf_u32(o, n); ms_strbuild_append_byte(o, inf); ms_strbuild_append_byte(o, 0); elf_u16(o, sh); elf_u64(o, val); elf_u64(o, sz);
}

/* Emits a minimal ELF64 relocatable object defining the stub symbols of `soname` for `lld -shared`. */
static void build_stub_elf64(const GlibcExportList *all, MsSpan soname, MsStrBuild *out) {
  static const uint8_t SHSTRTAB[] = "\0.text\0.bss\0.symtab\0.strtab\0.shstrtab";
  static const uint8_t IDENT[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
#if defined(__aarch64__)
  static const uint8_t TEXT[4] = {0xc0, 0x03, 0x5f, 0xd6}; /* ret */
#else
  static const uint8_t TEXT[4] = {0xc3, 0x90, 0x90, 0x90}; /* ret; nop*3 */
#endif
  MsStrBuild strtab = ms_strbuild_new(), symtab = ms_strbuild_new();
  ms_strbuild_append_byte(&strtab, 0);
  elf_sym(&symtab, 0, 0, 0, 0, 0); /* STN_UNDEF */
  uint64_t *offsets = ms_alloc_zeroed((all->len + 1) * sizeof *offsets), bss_size = 0;
  for (size_t i = 0; i < all->len; i++) {
    const GlibcExport *e = &all->ptr[i];
    if (!ms_span_equal(e->soname, soname) || !e->data || e->alias_of.len != 0) continue;
    bss_size = (bss_size + 7u) & ~UINT64_C(7);
    offsets[i] = bss_size;
    bss_size += e->size == 0 ? 1u : e->size;
  }
  for (size_t i = 0; i < all->len; i++) {
    const GlibcExport *e = &all->ptr[i];
    if (!ms_span_equal(e->soname, soname)) continue;
    const uint32_t name_off = (uint32_t)ms_strbuild_length(&strtab);
    ms_strbuild_append(&strtab, e->name); ms_strbuild_append_byte(&strtab, 0);
    if (!e->data) { elf_sym(&symtab, name_off, (1u << 4) | 2u, 1, 0, sizeof TEXT); continue; }
    uint64_t val = offsets[i];
    if (e->alias_of.len != 0) {
      for (size_t j = 0; j < all->len; j++) {
        if (ms_span_equal(all->ptr[j].soname, soname) && all->ptr[j].data && ms_span_equal(all->ptr[j].name, e->alias_of)) { val = offsets[j]; break; }
      }
    }
    elf_sym(&symtab, name_off, (1u << 4) | 1u, 2, val, e->size == 0 ? 1u : e->size);
  }
  ms_free(offsets);
  const uint64_t text_off = 64, sym_off = 72, sym_size = ms_strbuild_length(&symtab), str_off = sym_off + sym_size;
  const uint64_t str_size = ms_strbuild_length(&strtab), shstr_off = str_off + str_size, shstr_size = sizeof SHSTRTAB;
  const uint64_t shoff = (shstr_off + shstr_size + 7u) & ~UINT64_C(7);
  ms_strbuild_append(out, ms_span_of(IDENT, sizeof IDENT));
  elf_u16(out, 1); elf_u16(out, ELF_MACHINE); elf_u32(out, 1); elf_u64(out, 0); elf_u64(out, 0); elf_u64(out, shoff);
  elf_u32(out, 0); elf_u16(out, 64); elf_u16(out, 0); elf_u16(out, 0); elf_u16(out, 64); elf_u16(out, 6); elf_u16(out, 5);
  ms_strbuild_append(out, ms_span_of(TEXT, sizeof TEXT)); elf_pad8(out);
  ms_strbuild_append(out, ms_strbuild_span(&symtab)); ms_strbuild_append(out, ms_strbuild_span(&strtab));
  ms_strbuild_append(out, ms_span_of(SHSTRTAB, sizeof SHSTRTAB)); elf_pad8(out);
  elf_shdr(out, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  elf_shdr(out, 1, 1, 6, text_off, 4, 0, 0, 4, 0);
  elf_shdr(out, 7, 8, 3, text_off + 4, bss_size, 0, 0, 8, 0);
  elf_shdr(out, 12, 2, 0, sym_off, sym_size, 4, 1, 8, 24);
  elf_shdr(out, 20, 3, 0, str_off, str_size, 0, 0, 1, 0);
  elf_shdr(out, 28, 3, 0, shstr_off, shstr_size, 0, 0, 1, 0);
  ms_strbuild_free(&symtab); ms_strbuild_free(&strtab);
}

static void append_script(MsStrBuild *script, const GlibcExportList *all, MsSpan soname) {
  MsSpanList versions = {0};
  for (size_t i = 0; i < all->len; i++) {
    if (ms_span_equal(all->ptr[i].soname, soname) && !ms_span_list_contains(&versions, all->ptr[i].version))
      ms_span_list_push(&versions, all->ptr[i].version);
  }
  for (size_t v = 0; v < versions.len; v++) {
    ms_strbuild_append(script, versions.ptr[v]); ms_strbuild_append_text(script, " { global:");
    for (size_t i = 0; i < all->len; i++) {
      if (ms_span_equal(all->ptr[i].soname, soname) && ms_span_equal(all->ptr[i].version, versions.ptr[v])) {
        ms_strbuild_append_byte(script, ' '); ms_strbuild_append(script, all->ptr[i].name); ms_strbuild_append_byte(script, ';');
      }
    }
    ms_strbuild_append_text(script, " };\n");
  }
  ms_span_list_free(&versions);
}

static bool build_stub(const LinkOptions *o, MsSpan stage, const GlibcExportList *all, MsSpan soname, MsStrBuild *why) {
  MsString obj = path_in(stage, soname, ".o"), map = path_in(stage, soname, ".map"),
           log = path_in(stage, soname, ".log"), lib = path_in(stage, soname, "");
  MsStrBuild object = ms_strbuild_new(), script = ms_strbuild_new();
  build_stub_elf64(all, soname, &object); append_script(&script, all, soname);
  bool ok = ms_file_write(ms_string_span(&map), ms_strbuild_span(&script)) &&
            ms_file_write(ms_string_span(&obj), ms_strbuild_span(&object));
  if (!ok) { ms_strbuild_append_text(why, "cannot write the glibc stub of "); ms_strbuild_append(why, soname); }
  ms_strbuild_free(&object); ms_strbuild_free(&script);
  if (ok) {
    MsSpan lld[] = {o->lld, ms_span_of_text("-flavor"), ms_span_of_text("gnu"), ms_span_of_text("-shared"),
                    ms_span_of_text("-soname"), soname, ms_span_of_text("--version-script"), ms_string_span(&map),
                    ms_span_of_text("-o"), ms_string_span(&lib), ms_string_span(&obj)};
    MsProcessSpec spec = {.argv = lld, .argc = MS_COUNT_OF(lld), .log_path = ms_string_span(&log)};
    ok = ms_process_run_logged(ms_span_of_text("lld (glibc stubs)"), &spec, why);
  }
  ms_path_remove(ms_string_span(&obj)); ms_path_remove(ms_string_span(&map)); ms_path_remove(ms_string_span(&log));
  ms_string_release(&obj); ms_string_release(&map); ms_string_release(&log); ms_string_release(&lib);
  return ok;
}

static bool link_glibc_stubs(const LinkOptions *o, MsString *directory, MsStrBuild *why) {
  *directory = path_in(o->files, ms_span_of_text("glibc"), "");
  MsString done = path_in(ms_string_span(directory), ms_span_of_text(".ok"), "");
  const bool present = ms_file_is_regular(ms_string_span(&done));
  ms_string_release(&done);
  if (present) return true;
  MsString stage = ms_string_empty();
  if (!ms_dir_make_temp(o->files, ms_span_of_text(".glibc-"), &stage)) {
    ms_strbuild_append_text(why, "cannot create the glibc stubs in "); ms_strbuild_append(why, ms_string_span(directory)); return false;
  }
  MsString table_path = path_in(o->files, ms_span_of_text("glibc.symbols"), "");
  MsBytes table = {0};
  bool ok = ms_file_read(ms_string_span(&table_path), &table);
  if (!ok) {
    ms_strbuild_append_text(why, "cannot read the symbol table for the glibc stubs in "); ms_strbuild_append(why, ms_string_span(&table_path));
  } else {
    GlibcExportList exports = {0};
    glibc_table_parse(ms_bytes_span(&table), &exports);
    for (size_t i = 0; ok && i < MS_COUNT_OF(glibc_libraries); i++)
      ok = build_stub(o, ms_string_span(&stage), &exports, ms_span_of_text(glibc_libraries[i]), why);
    glibc_export_list_free(&exports);
  }
  ms_bytes_free(&table); ms_string_release(&table_path);
  MsString stage_done = path_in(ms_string_span(&stage), ms_span_of_text(".ok"), "");
  ok = ok && ms_file_write(ms_string_span(&stage_done), ms_span_of(NULL, 0));
  bool installed = ok && ms_file_rename(ms_string_span(&stage), ms_string_span(directory));
  if (!installed) {
    ms_path_remove_tree(ms_string_span(&stage));
    MsString winner = path_in(ms_string_span(directory), ms_span_of_text(".ok"), "");
    installed = ok && ms_file_is_regular(ms_string_span(&winner));
    ms_string_release(&winner);
    if (ok && !installed) { ms_strbuild_append_text(why, "cannot install the glibc stubs in "); ms_strbuild_append(why, ms_string_span(directory)); }
  }
  ms_string_release(&stage_done); ms_string_release(&stage);
  return installed;
}

static bool link_host_prepare(LinkJob *job, MsStrBuild *why) {
  MsString stubs = ms_string_empty();
  if (!job->options->musl && !link_glibc_stubs(job->options, &stubs, why)) { ms_string_release(&stubs); return false; }
  const LinkOptions *o = job->options;
  const char *const common[] = {"-flavor", "gnu", "--gc-sections", "--eh-frame-hdr", "--build-id=sha1", "-o"};
  link_job_push(job, o->lld);
  link_job_push_all(job, common, MS_COUNT_OF(common));
  link_job_push(job, job->request->output);
  if (o->strip) link_job_push_text(job, "--strip-all");
  if (o->quick) link_job_push_text(job, "-O0");
  if (o->musl) {
    const char *const st[] = {"-static", "--no-dependent-libraries"};
    link_job_push_all(job, st, MS_COUNT_OF(st));
    link_job_push_in(job, o->files, "crt1.o"); link_job_push_in(job, o->files, "crti.o");
  } else {
    const char *const dyn[] = {"--dynamic-linker", LOADER_PATH, "-z", "now", "-z", "relro"};
    link_job_push_all(job, dyn, MS_COUNT_OF(dyn));
  }
  link_job_push(job, job->request->object);
  link_job_push_text(job, "--start-group");
  for (size_t i = 0; i < job->request->input_count; i++) link_job_push(job, job->request->inputs[i]);
  link_job_push_in(job, o->files, "libunwind.a");
#if defined(__aarch64__)
  link_job_push_in(job, o->files, "libgcc.a");
#endif
  if (o->musl) link_job_push_in(job, o->files, "libc.a");
  link_job_push_text(job, "--end-group");
  if (o->musl) { link_job_push_in(job, o->files, "crtn.o"); return true; }
  link_job_push_text(job, "--as-needed");
  for (size_t i = 0; i < MS_COUNT_OF(glibc_libraries); i++) link_job_push_in(job, ms_string_span(&stubs), glibc_libraries[i]);
  ms_string_release(&stubs);
  return true;
}

static bool link_host_finish(LinkJob *job, bool linked, MsStrBuild *why) { (void)job; (void)linked; (void)why; return true; }

static void link_host_advice(bool musl, MsStrBuild *out) {
  if (!musl) ms_strbuild_append_text(out, ". Programs link against glibc 2.28, so an object built against a newer glibc may "
                                          "need symbols it lacks; pass --static to link musl instead");
}

#endif
