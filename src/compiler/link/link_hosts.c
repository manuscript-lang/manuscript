/* Host-specific linking backends: Windows (mingw-w64), macOS (Mach-O symbol scan + SDK .tbd stubs
 * + dsymutil), and Linux (glibc 2.28 stubs from glibc.symbols, or static musl). */
#include "base/file.h"
#include "base/path.h"
#include "compiler/link/link_job.h"

#if defined(_WIN32)

#if defined(__aarch64__)
#define MACHINE "arm64pe"
#else
#define MACHINE "i386pep"
#endif

static const char *const win_libraries[] = {
    "libmingw32.a", "libunwind.a", "libmoldname.a", "libmingwex.a", "libucrt.a", "libadvapi32.a",
    "libbcrypt.a", "libcrypt32.a", "libdbghelp.a", "libntdll.a", "libsecur32.a", "libshell32.a",
    "libuser32.a", "libuserenv.a", "libiphlpapi.a", "libpsapi.a", "libole32.a", "libws2_32.a",
    "libsynchronization.a", "libclang_rt.builtins.a", "libkernel32.a"};

bool link_host_prepare(LinkJob *job, MsStrBuild *why) {
  (void)why;
  const LinkOptions *options = job->options;
  link_job_push(job, options->lld);
  const char *const head[] = {"-flavor", "gnu", "-m", MACHINE, "--gc-sections", "--subsystem", "console",
                              "--no-insert-timestamp", "-o"};
  link_job_push_all(job, head, MS_COUNT_OF(head));
  link_job_push(job, job->request->output);
  if (options->strip) {
    link_job_push_text(job, "--strip-all");
  }
  link_job_push_in(job, options->files, "crt2.o");
  link_job_push(job, job->request->object);
  link_job_push_text(job, "--start-group");
  for (size_t index = 0; index < job->request->input_count; index++) {
    link_job_push(job, job->request->inputs[index]);
  }
  for (size_t index = 0; index < MS_COUNT_OF(win_libraries); index++) {
    link_job_push_in(job, options->files, win_libraries[index]);
  }
  link_job_push_text(job, "--end-group");
  return true;
}

bool link_host_finish(LinkJob *job, bool linked, MsStrBuild *why) {
  MsSpan output = job->request->output;
  if (!linked || ms_file_is_regular(output) || ms_path_ext(ms_path_file_name(output)).len > 0) {
    return true;
  }
  MsString renamed = link_suffix(output, ".exe");
  bool ok = !ms_file_is_regular(ms_string_span(&renamed)) || ms_file_rename(ms_string_span(&renamed), output);
  if (!ok) {
    ms_strbuild_append_text(why, "cannot place the executable ");
    ms_strbuild_append(why, output);
  }
  ms_string_release(&renamed);
  return ok;
}

void link_host_advice(bool musl, MsStrBuild *out) {
  (void)musl;
  (void)out;
}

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
  LC_SEGMENT_64 = 0x19,
  LC_SYMTAB = 0x2,
  N_EXT = 0x01,
  N_PEXT = 0x10,
  N_STAB = 0xe0,
  N_TYPE = 0x0e,
  HEADER_SIZE = 32,
  SEGMENT_SIZE = 72,
  SECTION_SIZE = 80,
  NLIST_SIZE = 16,
  ARCHIVE_HEADER_SIZE = 60,
  ARCHIVE_SIZE_OFFSET = 48,
  ARCHIVE_SIZE_DIGITS = 10
};

typedef struct MachoSymbols {
  MsSpanList defined, undefined;
  bool debug;
} MachoSymbols;

typedef struct SdkLibrary {
  const char *file, *install_name;
  MsNames symbols;
} SdkLibrary;

enum { LIBRARY_SYSTEM, LIBRARY_SECURITY, LIBRARY_CORE, LIBRARY_CONFIGURATION, LIBRARY_COUNT };

MS_LIST_DEFINE(FileList, file_list, MsBytes)

static bool within(size_t length, uint64_t at, uint64_t size) {
  return at <= length && size <= length - at;
}

static uint32_t word32(MsSpan data, size_t at) { return ms_load32(data.ptr + at); }

static void note_debug_sections(MsSpan data, size_t command, uint32_t size, MachoSymbols *out) {
  uint32_t sections = word32(data, command + 64);
  MsSpan wanted = ms_span_of((const uint8_t *)"__debug_info", sizeof "__debug_info");
  for (uint32_t index = 0; index < sections && SEGMENT_SIZE + (size_t)(index + 1) * SECTION_SIZE <= size; index++) {
    size_t at = command + SEGMENT_SIZE + (size_t)index * SECTION_SIZE;
    out->debug = out->debug || ms_span_starts_with(ms_span_of(data.ptr + at, SECTION_SIZE), wanted);
  }
}

static void note_symbol(MsSpan data, size_t entry, size_t strings, uint32_t string_size, MachoSymbols *out) {
  uint32_t name = word32(data, entry);
  uint8_t type = data.ptr[entry + 4];
  if ((type & N_STAB) != 0 || (type & (N_EXT | N_PEXT)) != N_EXT || name >= string_size) {
    return;
  }
  size_t length = 0;
  while (name + length < string_size && data.ptr[strings + name + length] != 0) {
    length++;
  }
  if (length == 0) {
    return;
  }
  MsSpan symbol = ms_span_of(data.ptr + strings + name, length);
  bool undefined = (type & N_TYPE) == 0 && ms_load64(data.ptr + entry + 8) == 0;
  ms_span_list_push(undefined ? &out->undefined : &out->defined, symbol);
}

static void note_symbol_table(MsSpan data, size_t command, MachoSymbols *out) {
  uint32_t symbol_offset = word32(data, command + 8);
  uint32_t symbol_count = word32(data, command + 12);
  uint32_t string_offset = word32(data, command + 16);
  uint32_t string_size = word32(data, command + 20);
  if (!within(data.len, symbol_offset, (uint64_t)symbol_count * NLIST_SIZE) ||
      !within(data.len, string_offset, string_size)) {
    return;
  }
  for (uint32_t index = 0; index < symbol_count; index++) {
    note_symbol(data, symbol_offset + (size_t)index * NLIST_SIZE, string_offset, string_size, out);
  }
}

static void read_object(MsSpan data, MachoSymbols *out) {
  if (data.len < HEADER_SIZE || word32(data, 0) != MACHO_MAGIC_64) {
    return;
  }
  uint32_t commands = word32(data, 16);
  size_t at = HEADER_SIZE;
  for (uint32_t index = 0; index < commands && within(data.len, at, 8); index++) {
    uint32_t command = word32(data, at);
    uint32_t size = word32(data, at + 4);
    if (size < 8 || !within(data.len, at, size)) {
      return;
    }
    if (command == LC_SEGMENT_64 && size >= SEGMENT_SIZE) {
      note_debug_sections(data, at, size, out);
    } else if (command == LC_SYMTAB && size >= 24) {
      note_symbol_table(data, at, out);
    }
    at += size;
  }
}

static size_t decimal(MsSpan field) {
  size_t value = 0;
  for (size_t index = 0; index < field.len && ms_ascii_is_digit(field.ptr[index]); index++) {
    value = value * 10 + (size_t)(field.ptr[index] - '0');
  }
  return value;
}

static void macho_collect(MsSpan data, MachoSymbols *out) {
  MsSpan magic = ms_span_of_text("!<arch>\n");
  if (!ms_span_starts_with(data, magic)) {
    read_object(data, out);
    return;
  }
  size_t at = magic.len;
  while (within(data.len, at, ARCHIVE_HEADER_SIZE)) {
    MsSpan header = ms_span_of(data.ptr + at, ARCHIVE_HEADER_SIZE);
    size_t size = decimal(ms_span_of(header.ptr + ARCHIVE_SIZE_OFFSET, ARCHIVE_SIZE_DIGITS));
    size_t body = at + ARCHIVE_HEADER_SIZE;
    if (!within(data.len, body, size)) {
      return;
    }
    size_t skip = ms_span_starts_with_text(header, "#1/") ? decimal(ms_span_of(header.ptr + 3, 13)) : 0;
    if (skip <= size) {
      read_object(ms_span_of(data.ptr + body + skip, size - skip), out);
    }
    at = body + size + (size & 1);
  }
}

static size_t library_of(MsSpan name) {
  if (ms_span_starts_with_text(name, "_Sec") || ms_span_starts_with_text(name, "_kSec")) {
    return LIBRARY_SECURITY;
  }
  if (ms_span_starts_with_text(name, "_CF") || ms_span_starts_with_text(name, "_kCF")) {
    return LIBRARY_CORE;
  }
  if (ms_span_starts_with_text(name, "_SC") || ms_span_starts_with_text(name, "_kSC")) {
    return LIBRARY_CONFIGURATION;
  }
  return LIBRARY_SYSTEM;
}

static void append_stub(MsStrBuild *out, const SdkLibrary *library) {
  ms_strbuild_append_text(out, "--- !tapi-tbd\ntbd-version: 4\ntargets: [ " ARCH "-macos ]\ninstall-name: '");
  ms_strbuild_append_text(out, library->install_name);
  ms_strbuild_append_text(out, "'\ncurrent-version: 1\nexports:\n  - targets: [ " ARCH "-macos ]\n    symbols: [");
  size_t count = ms_names_count(&library->symbols);
  for (size_t index = 1; index < count; index++) {
    ms_strbuild_append_text(out, index == 1 ? "\n      '" : ",\n      '");
    ms_strbuild_append(out, ms_names_span(&library->symbols, (MsName)index));
    ms_strbuild_append_byte(out, '\'');
  }
  ms_strbuild_append_text(out, " ]\n...\n");
}

static bool write_stub(MsSpan sdk, const SdkLibrary *library, MsStrBuild *why) {
  MsStrBuild path = ms_strbuild_new();
  ms_path_append_joined(&path, sdk, ms_span_of_text(library->file));
  MsSpan full = ms_strbuild_span(&path);
  MsStrBuild text = ms_strbuild_new();
  append_stub(&text, library);
  bool ok = ms_dir_make_all(ms_path_parent(full)) && ms_file_write(full, ms_strbuild_span(&text));
  if (!ok) {
    ms_strbuild_append_text(why, "cannot write the SDK stubs: ");
    ms_strbuild_append(why, full);
  }
  ms_strbuild_free(&path);
  ms_strbuild_free(&text);
  return ok;
}

static bool link_sdk_stubs(MsSpan sdk, const MachoSymbols *symbols, MsStrBuild *why) {
  SdkLibrary libraries[LIBRARY_COUNT] = {
      [LIBRARY_SYSTEM] = {.file = "usr/lib/libSystem.tbd", .install_name = "/usr/lib/libSystem.B.dylib"},
      [LIBRARY_SECURITY] = {.file = "System/Library/Frameworks/Security.framework/Security.tbd",
                            .install_name = "/System/Library/Frameworks/Security.framework/Versions/A/Security"},
      [LIBRARY_CORE] = {.file = "System/Library/Frameworks/CoreFoundation.framework/CoreFoundation.tbd",
                        .install_name = "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"},
      [LIBRARY_CONFIGURATION] = {
          .file = "System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration.tbd",
          .install_name = "/System/Library/Frameworks/SystemConfiguration.framework/Versions/A/SystemConfiguration"}};
  MsNames defined;
  ms_names_init(&defined);
  for (size_t index = 0; index < LIBRARY_COUNT; index++) {
    ms_names_init(&libraries[index].symbols);
  }
  for (size_t index = 0; index < symbols->defined.len; index++) {
    (void)ms_names_intern(&defined, symbols->defined.ptr[index]);
  }
  MsName found = 0;
  for (size_t index = 0; index < symbols->undefined.len; index++) {
    MsSpan name = symbols->undefined.ptr[index];
    if (!ms_names_find(&defined, name, &found)) {
      (void)ms_names_intern(&libraries[library_of(name)].symbols, name);
    }
  }
  (void)ms_names_intern(&libraries[LIBRARY_SYSTEM].symbols, ms_span_of_text("dyld_stub_binder"));
  bool ok = true;
  for (size_t index = 0; index < LIBRARY_COUNT; index++) {
    ok = ok && write_stub(sdk, &libraries[index], why);
    ms_names_free(&libraries[index].symbols);
  }
  ms_names_free(&defined);
  return ok;
}

static void files_free(FileList *files) {
  for (size_t index = 0; index < files->len; index++) {
    ms_bytes_free(&files->ptr[index]);
  }
  file_list_free(files);
}

static bool collect_symbols(const LinkJob *job, FileList *files, MachoSymbols *symbols, MsStrBuild *why) {
  const LinkRequest *request = job->request;
  for (size_t index = 0; index <= request->input_count; index++) {
    MsSpan path = index == 0 ? request->object : request->inputs[index - 1];
    MsBytes bytes = {0};
    if (!ms_file_read(path, &bytes)) {
      ms_strbuild_append_text(why, "cannot read ");
      ms_strbuild_append(why, path);
      return false;
    }
    file_list_push(files, bytes);
    macho_collect(ms_bytes_span(&files->ptr[files->len - 1]), symbols);
  }
  return true;
}

static MsString absolute(MsSpan path) {
  if (path.len > 0 && path.ptr[0] == '/') {
    return ms_string_from_span(path);
  }
  MsString current = ms_string_empty();
  if (!ms_dir_current(&current)) {
    return ms_string_from_span(path);
  }
  MsStrBuild joined = ms_strbuild_new();
  ms_path_append_joined(&joined, ms_string_span(&current), path);
  ms_string_release(&current);
  return ms_strbuild_finish(&joined);
}

static bool stage_stubs(LinkJob *job, MsStrBuild *why) {
  if (!ms_dir_make_temp(job->options->files, ms_span_of_text(".sdk-"), &job->scratch)) {
    ms_strbuild_append_text(why, "cannot stage the SDK stubs in ");
    ms_strbuild_append(why, job->options->files);
    return false;
  }
  FileList files = {0};
  MachoSymbols symbols = {0};
  bool ok = collect_symbols(job, &files, &symbols, why) &&
            link_sdk_stubs(ms_string_span(&job->scratch), &symbols, why);
  job->has_debug = symbols.debug;
  ms_span_list_free(&symbols.defined);
  ms_span_list_free(&symbols.undefined);
  files_free(&files);
  return ok;
}

static MsSpan directory_with_separator(MsSpan path) {
  MsSpan parent = ms_path_parent(path);
  return parent.len == 0 ? parent : ms_span_of(parent.ptr, parent.len + 1);
}

static bool objects_share_dir(const LinkRequest *request, MsSpan dir) {
  for (size_t index = 0; index < request->input_count; index++) {
    if (!ms_span_is_text(ms_path_ext(request->inputs[index]), ".o")) continue;
    MsString abs = absolute(request->inputs[index]);
    const bool same = ms_span_equal(ms_path_parent(ms_string_span(&abs)), dir);
    ms_string_release(&abs);
    if (!same) return false;
  }
  return true;
}

bool link_host_prepare(LinkJob *job, MsStrBuild *why) {
  if (!stage_stubs(job, why)) {
    return false;
  }
  link_job_push(job, job->options->lld);
  const char *const head[] = {"-flavor", "darwin", "-arch", ARCH, "-platform_version", "macos", "12.0", "12.0",
                              "-syslibroot"};
  link_job_push_all(job, head, MS_COUNT_OF(head));
  link_job_push(job, ms_string_span(&job->scratch));
  link_job_push_text(job, "-dead_strip");
  /* Workaround: remove once lld fixes adrp optimization-hint clobbering (#1748). */
  link_job_push_text(job, "-ignore_optimization_hints");
  if (job->options->strip) {
    link_job_push_text(job, "-x");
  }
  MsString object = absolute(job->request->object);
  MsString output = absolute(job->request->output);
  if (objects_share_dir(job->request, ms_path_parent(ms_string_span(&object)))) {
    link_job_push_text(job, "-oso_prefix");
    link_job_push(job, directory_with_separator(ms_string_span(&object)));
  }
  link_job_push_text(job, "-o");
  link_job_push(job, ms_string_span(&output));
  link_job_push(job, ms_string_span(&object));
  for (size_t index = 0; index < job->request->input_count; index++) {
    MsString input = absolute(job->request->inputs[index]);
    link_job_push(job, ms_string_span(&input));
    ms_string_release(&input);
  }
  const char *const tail[] = {"-lSystem", "-framework", "Security", "-framework", "CoreFoundation",
                              "-framework", "SystemConfiguration"};
  link_job_push_all(job, tail, MS_COUNT_OF(tail));
  ms_string_release(&object);
  ms_string_release(&output);
  return true;
}

static bool make_companion(LinkJob *job, MsStrBuild *why) {
  if (!job->has_debug || !ms_process_find(ms_span_of_text("dsymutil"))) {
    return true;
  }
  MsString object = absolute(job->request->object);
  MsString output = absolute(job->request->output);
  MsString companion_path = link_suffix(ms_string_span(&output), ".dSYM");
  MsString log_path = link_suffix(ms_string_span(&output), ".dsym.log");
  const MsSpan obj_dir = ms_path_parent(ms_string_span(&object));
  const MsSpan cwd = objects_share_dir(job->request, obj_dir) ? obj_dir : ms_span_of_text("/");
  MsSpan argv[] = {ms_span_of_text("dsymutil"), ms_string_span(&output), ms_span_of_text("-o"),
                   ms_string_span(&companion_path)};
  MsProcessSpec spec = {.argv = argv, .argc = MS_COUNT_OF(argv), .directory = cwd,
                        .log_path = ms_string_span(&log_path)};
  bool ok = ms_process_run_logged(ms_span_of_text("dsymutil"), &spec, why);
  ms_path_remove(ms_string_span(&log_path));
  ms_string_release(&log_path);
  ms_string_release(&companion_path);
  ms_string_release(&object);
  ms_string_release(&output);
  return ok;
}

bool link_host_finish(LinkJob *job, bool linked, MsStrBuild *why) {
  if (!ms_string_is_empty(&job->scratch)) {
    ms_path_remove_tree(ms_string_span(&job->scratch));
  }
  return !linked || job->request->temporary || make_companion(job, why);
}

void link_host_advice(bool musl, MsStrBuild *out) {
  (void)musl;
  (void)out;
}

#else

#include "base/bytes.h"
#include "base/chars.h"
#include "base/intern.h"
#include "base/process.h"
#include "compiler/llvm/llvm_inproc.h"

#if defined(__aarch64__)
#define LOADER_NAME "ld-linux-aarch64.so.1"
#define LOADER_PATH "/lib/ld-linux-aarch64.so.1"
#define STUB_TRIPLE "aarch64-unknown-linux-gnu"
#else
#define LOADER_NAME "ld-linux-x86-64.so.2"
#define LOADER_PATH "/lib64/ld-linux-x86-64.so.2"
#define STUB_TRIPLE "x86_64-unknown-linux-gnu"
#endif

static const char *const glibc_libraries[] = {"libpthread.so.0", "libc.so.6", "libm.so.6", "libdl.so.2",
                                              "librt.so.1", LOADER_NAME};

enum { FIELD_COUNT = 6, FIELD_WITH_SIZE = 4, FIELD_ALIAS = 5 };

typedef struct GlibcExport {
  MsSpan soname, version, name, alias_of;
  bool data;
  uint64_t size;
} GlibcExport;

MS_LIST_DEFINE(GlibcExportList, glibc_export_list, GlibcExport)

static size_t split_fields(MsSpan line, MsSpan fields[FIELD_COUNT]) {
  size_t count = 0, index = 0;
  while (index < line.len && count < FIELD_COUNT) {
    while (index < line.len && (line.ptr[index] == ' ' || line.ptr[index] == '\t')) index++;
    size_t start = index;
    while (index < line.len && line.ptr[index] != ' ' && line.ptr[index] != '\t') index++;
    if (index > start) fields[count++] = ms_span_of(line.ptr + start, index - start);
  }
  return count;
}

static uint64_t parse_hex(MsSpan digits) {
  bool prefixed = digits.len > 2 && digits.ptr[0] == '0' && digits.ptr[1] == 'x';
  uint64_t value = 0;
  uint32_t digit = 0;
  for (size_t index = prefixed ? 2 : 0; index < digits.len && ms_hex_digit_value(digits.ptr[index], &digit); index++) {
    value = value * 16 + digit;
  }
  return value;
}

static void glibc_table_parse(MsSpan text, GlibcExportList *out) {
  size_t at = 0;
  while (at < text.len) {
    size_t end = at;
    while (end < text.len && text.ptr[end] != '\n') end++;
    MsSpan fields[FIELD_COUNT];
    size_t count = split_fields(ms_span_of(text.ptr + at, end - at), fields);
    if (count >= FIELD_WITH_SIZE && fields[0].ptr[0] != '#') {
      GlibcExport entry = {.soname = fields[0], .version = fields[1], .name = fields[2],
                           .data = fields[3].ptr[0] == 'D'};
      if (entry.data && count > FIELD_WITH_SIZE) entry.size = parse_hex(fields[FIELD_WITH_SIZE]);
      if (entry.data && count > FIELD_ALIAS) entry.alias_of = fields[FIELD_ALIAS];
      glibc_export_list_push(out, entry);
    }
    at = end + 1;
  }
}

typedef struct StubFiles {
  MsString object, script, log, library;
} StubFiles;

static MsString path_in(MsSpan directory, MsSpan name, const char *suffix) {
  MsStrBuild path = ms_strbuild_new();
  ms_path_append_joined(&path, directory, name);
  ms_strbuild_append_text(&path, suffix);
  return ms_strbuild_finish(&path);
}

static void append_definition(MsStrBuild *ir, const GlibcExport *entry) {
  if (entry->data) {
    ms_strbuild_append_text(ir, "@\"");
    ms_strbuild_append(ir, entry->name);
    ms_strbuild_append_text(ir, entry->alias_of.len != 0 ? "\" = alias [" : "\" = global [");
    ms_strbuild_append_u64(ir, entry->size == 0 ? 1 : entry->size);
    if (entry->alias_of.len != 0) {
      ms_strbuild_append_text(ir, " x i8], ptr @\"");
      ms_strbuild_append(ir, entry->alias_of);
      ms_strbuild_append_text(ir, "\"\n");
    } else {
      ms_strbuild_append_text(ir, " x i8] zeroinitializer, align 8\n");
    }
    return;
  }
  ms_strbuild_append_text(ir, "define void @\"");
  ms_strbuild_append(ir, entry->name);
  ms_strbuild_append_text(ir, "\"() {\n  ret void\n}\n");
}

static void append_script(MsStrBuild *script, const GlibcExportList *all, MsSpan soname) {
  MsSpanList versions = {0};
  for (size_t index = 0; index < all->len; index++) {
    const GlibcExport *entry = &all->ptr[index];
    if (ms_span_equal(entry->soname, soname) && !ms_span_list_contains(&versions, entry->version)) {
      ms_span_list_push(&versions, entry->version);
    }
  }
  for (size_t v = 0; v < versions.len; v++) {
    ms_strbuild_append(script, versions.ptr[v]);
    ms_strbuild_append_text(script, " { global:");
    for (size_t index = 0; index < all->len; index++) {
      const GlibcExport *entry = &all->ptr[index];
      if (ms_span_equal(entry->soname, soname) && ms_span_equal(entry->version, versions.ptr[v])) {
        ms_strbuild_append_byte(script, ' ');
        ms_strbuild_append(script, entry->name);
        ms_strbuild_append_byte(script, ';');
      }
    }
    ms_strbuild_append_text(script, " };\n");
  }
  ms_span_list_free(&versions);
}

static bool build_stub(const LinkOptions *options, MsSpan stage, const GlibcExportList *all, MsSpan soname,
                       MsStrBuild *why) {
  StubFiles files = {
      .object = path_in(stage, soname, ".o"), .script = path_in(stage, soname, ".map"),
      .log = path_in(stage, soname, ".log"), .library = path_in(stage, soname, "")};
  MsStrBuild ir = ms_strbuild_new();
  MsStrBuild script = ms_strbuild_new();
  for (size_t index = 0; index < all->len; index++) {
    if (ms_span_equal(all->ptr[index].soname, soname)) {
      append_definition(&ir, &all->ptr[index]);
    }
  }
  append_script(&script, all, soname);
  const LlvmSettings settings = {.library = options->llvm, .triple = ms_span_of_text(STUB_TRIPLE), .codegen_level = 2};
  LlvmBuffer object = {0};
  bool ok = ms_file_write(ms_string_span(&files.script), ms_strbuild_span(&script));
  if (!ok) {
    ms_strbuild_append_text(why, "cannot write the glibc stub of ");
    ms_strbuild_append(why, soname);
  }
  ok = ok && llvm_compile(&settings, ms_strbuild_span(&ir), &object, why) &&
       ms_file_write(ms_string_span(&files.object), ms_span_of((const uint8_t *)object.data, object.size));
  llvm_buffer_free(&object);
  ms_strbuild_free(&ir);
  ms_strbuild_free(&script);
  if (ok) {
    MsSpan lld[] = {options->lld, ms_span_of_text("-flavor"), ms_span_of_text("gnu"), ms_span_of_text("-shared"),
                    ms_span_of_text("-soname"), soname, ms_span_of_text("--version-script"),
                    ms_string_span(&files.script), ms_span_of_text("-o"), ms_string_span(&files.library),
                    ms_string_span(&files.object)};
    MsProcessSpec lld_spec = {.argv = lld, .argc = MS_COUNT_OF(lld), .directory = ms_span_of(NULL, 0),
                              .log_path = ms_string_span(&files.log)};
    ok = ms_process_run_logged(ms_span_of_text("lld (glibc stubs)"), &lld_spec, why);
  }
  ms_path_remove(ms_string_span(&files.object));
  ms_path_remove(ms_string_span(&files.script));
  ms_path_remove(ms_string_span(&files.log));
  ms_string_release(&files.object);
  ms_string_release(&files.script);
  ms_string_release(&files.log);
  ms_string_release(&files.library);
  return ok;
}

static bool link_glibc_stubs(const LinkOptions *options, MsString *directory, MsStrBuild *why) {
  *directory = path_in(options->files, ms_span_of_text("glibc"), "");
  MsString done = path_in(ms_string_span(directory), ms_span_of_text(".ok"), "");
  bool present = ms_file_is_regular(ms_string_span(&done));
  ms_string_release(&done);
  if (present) {
    return true;
  }
  MsString stage = ms_string_empty();
  if (!ms_dir_make_temp(options->files, ms_span_of_text(".glibc-"), &stage)) {
    ms_strbuild_append_text(why, "cannot create the glibc stubs in ");
    ms_strbuild_append(why, ms_string_span(directory));
    return false;
  }
  MsString table_path = path_in(options->files, ms_span_of_text("glibc.symbols"), "");
  MsBytes table = {0};
  bool ok = ms_file_read(ms_string_span(&table_path), &table);
  if (!ok) {
    ms_strbuild_append_text(why, "cannot read the symbol table for the glibc stubs in ");
    ms_strbuild_append(why, ms_string_span(&table_path));
  } else {
    GlibcExportList exports = {0};
    glibc_table_parse(ms_bytes_span(&table), &exports);
    for (size_t index = 0; ok && index < MS_COUNT_OF(glibc_libraries); index++) {
      ok = build_stub(options, ms_string_span(&stage), &exports, ms_span_of_text(glibc_libraries[index]), why);
    }
    glibc_export_list_free(&exports);
  }
  ms_bytes_free(&table);
  ms_string_release(&table_path);
  MsString stage_done = path_in(ms_string_span(&stage), ms_span_of_text(".ok"), "");
  ok = ok && ms_file_write(ms_string_span(&stage_done), ms_span_of(NULL, 0));
  bool installed = ok && ms_file_rename(ms_string_span(&stage), ms_string_span(directory));
  if (!installed) {
    ms_path_remove_tree(ms_string_span(&stage));
    MsString winner = path_in(ms_string_span(directory), ms_span_of_text(".ok"), "");
    installed = ok && ms_file_is_regular(ms_string_span(&winner));
    ms_string_release(&winner);
    if (ok && !installed) {
      ms_strbuild_append_text(why, "cannot install the glibc stubs in ");
      ms_strbuild_append(why, ms_string_span(directory));
    }
  }
  ms_string_release(&stage_done);
  ms_string_release(&stage);
  return installed;
}

bool link_host_prepare(LinkJob *job, MsStrBuild *why) {
  MsString stubs = ms_string_empty();
  if (!job->options->musl && !link_glibc_stubs(job->options, &stubs, why)) {
    ms_string_release(&stubs);
    return false;
  }
  const LinkOptions *options = job->options;
  link_job_push(job, options->lld);
  const char *const common[] = {"-flavor", "gnu", "--gc-sections", "--eh-frame-hdr", "--build-id=sha1", "-o"};
  link_job_push_all(job, common, MS_COUNT_OF(common));
  link_job_push(job, job->request->output);
  if (options->strip) link_job_push_text(job, "--strip-all");
  if (options->quick) link_job_push_text(job, "-O0");
  if (options->musl) {
    link_job_push_text(job, "-static");
    link_job_push_text(job, "--no-dependent-libraries");
    link_job_push_in(job, options->files, "crt1.o");
    link_job_push_in(job, options->files, "crti.o");
  } else {
    const char *const dynamic[] = {"--dynamic-linker", LOADER_PATH, "-z", "now", "-z", "relro"};
    link_job_push_all(job, dynamic, MS_COUNT_OF(dynamic));
  }
  link_job_push(job, job->request->object);
  link_job_push_text(job, "--start-group");
  for (size_t index = 0; index < job->request->input_count; index++) {
    link_job_push(job, job->request->inputs[index]);
  }
  link_job_push_in(job, options->files, "libunwind.a");
#if defined(__aarch64__)
  link_job_push_in(job, options->files, "libgcc.a");
#endif
  if (options->musl) link_job_push_in(job, options->files, "libc.a");
  link_job_push_text(job, "--end-group");
  if (options->musl) {
    link_job_push_in(job, options->files, "crtn.o");
    return true;
  }
  link_job_push_text(job, "--as-needed");
  for (size_t index = 0; index < MS_COUNT_OF(glibc_libraries); index++) {
    link_job_push_in(job, ms_string_span(&stubs), glibc_libraries[index]);
  }
  ms_string_release(&stubs);
  return true;
}

bool link_host_finish(LinkJob *job, bool linked, MsStrBuild *why) {
  (void)job;
  (void)linked;
  (void)why;
  return true;
}

void link_host_advice(bool musl, MsStrBuild *out) {
  if (!musl) {
    ms_strbuild_append_text(out, ". Programs link against glibc 2.28, so an object built against a newer glibc may "
                                "need symbols it lacks; pass --static to link musl instead");
  }
}

#endif
