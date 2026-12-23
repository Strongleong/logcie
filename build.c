/*
 * build.c v2.4.0
 *
 * Bootstrap: cc -o build build.c
 * Run:       ./build [options]
 *
 * Crappy C/C++ build system that I build myself.
 *
 * For better one use https://github.com/tsoding/nob.h
 *
 * Configure targets in main():
 *
 *   build_dir(&options, "src");              // All sources -> one executable named after the project folder
 *   build_dir(&options, "tools", "tool");    // Explicit output name
 *   build_children(&options, "examples");    // Each immediate file/directory -> one target
 *   build_file(&options, "tools/foo.c");     // One source file -> one target
 *
 * Source discovery is recursive for build_dir() and directory children.
 * Supported extensions: .c, .cpp, .cc, .cxx. C and C++ cannot be mixed
 * within one target.
 *
 * Optional arguments:
 *   .flags  Additional compiler arguments.
 *   .suffix Output suffix (build_file and build_children).
 *
 * Per-target flags files:
 *   src/build.flags                  build_dir()
 *   examples/foo/build.flags         build_children() for a directory
 *   examples/foo.flags               build_children() for a file
 *   tools/foo.flags                  build_file("tools/foo.c")
 *
 * Flags files contain additional compiler arguments separated by whitespace.
 * Shell quoting is not supported. Missing files are ignored.
 *
 * For custom build functions, combine sources with:
 *   BuildSources sources = {0};
 *   if (!build_sources_add_dir(&sources, "src/core") ||
 *       !build_sources_add_file(&sources, "generated.c")) return false;
 *   return build_target(&options, "custom" EXE_SUFFIX, &sources, NULL, NULL);
 *
 * Other building blocks for custom steps and commands:
 *   walk_dir(dir, visit, data)                  Sorted recursive walk; visit returns WALK_NEXT/SKIP/STOP
 *   gitignore_load(), gitignore_matches()       Plain-name .gitignore entries, for skipping in walks
 *   is_text_file(path)                          True when the file has no NUL bytes
 *   edit_file_lines(&options, path, edit, data, &changed)
 *                                               Rewrite a file line by line, honours --dry-run
 *   changelog_version(path, version)            First '## vX.Y.Z' heading as uint16_t[3]
 *   version_parse(), version_format()           "vX.Y.Z" <-> uint16_t[3]
 *   command_add_self(&command, &options)        "./build" with the current options, for run_command()
 *   text_printf(&text, format, ...)             Print into a growing Text; text.data is NUL-terminated
 *   save_file(path, data, size)                 Write a whole file
 *
 * Project defaults are near the top of this file. Grep for CHANGEME to find
 * places for project-specific targets, commands and build steps.
 *
 * Run ./build --help for available options.
 * Run ./build test to execute the .tspec test suite.
 *
 * License: MIT or public domain, at your choice.
 */

#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS
#endif

#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

// CHANGEME: Some memory limits and default stuff

#define BUILD_SELF_SOURCE "build.c"
#define BUILD_PATH_MAX    4096
#define BUILD_NAME_MAX    260
#define BUILD_MAX_ENTRIES 256
#define BUILD_MAX_SOURCES 64
#define BUILD_MAX_FLAGS   64
#define BUILD_MAX_ARGS    256
#define BUILD_MAX_TARGETS 256
#define BUILD_MAX_IGNORES 128
#define BUILD_LINE_MAX    4096

#define BUILD_VERSION_TAG_MAX sizeof("v65535.65535.65535")

// NOTE: $CC and $CXX win over these when -c and -x are not given.
#ifdef _WIN32
#define BUILD_DEFAULT_CC  "clang"
#define BUILD_DEFAULT_CXX "clang++"
#else
#define BUILD_DEFAULT_CC  "cc"
#define BUILD_DEFAULT_CXX "c++"
#endif

#define BUILD_DEFAULT_OUTDIR         "out"
#define BUILD_DEFAULT_TSPEC_RUNNER   "strum"
#define BUILD_STRUM_VERSION          "v1.4.0"
#define BUILD_GCC_CLANG_C_STANDARD   "c99"
#define BUILD_GCC_CLANG_CPP_STANDARD "c++11"
#define BUILD_CHANGELOG              "CHANGELOG.md"
#define BUILD_COMPILE_COMMANDS       "compile_commands.json"

static const char *const build_gcc_clang_common_flags[]  = {"-Wall", "-Wextra", NULL};
static const char *const build_gcc_clang_release_flags[] = {"-O3", NULL};
static const char *const build_gcc_clang_debug_flags[]   = {"-O0", "-g3", NULL};
static const char *const build_gcc_clang_include_flags[] = {"-I.", "-I./libs", NULL};

static const char *const build_msvc_common_flags[]  = {"/nologo", "/W4", NULL};
static const char *const build_msvc_release_flags[] = {"/O2", NULL};
static const char *const build_msvc_debug_flags[]   = {"/Od", "/Zi", NULL};
static const char *const build_msvc_include_flags[] = {"/I.", "/I./libs", NULL};

// CHANGEME: Names `release` never touches at any depth, on top of .gitignore. "tests" and "test.tspec" keep it out of the test fixtures.
static const char *const build_release_skip[] = {".git", BUILD_CHANGELOG, "tests", "test.tspec", "libs", "thirdparty", "build.c", NULL};

// start of logging
// Logcie is too much for this

// NOTE: ERROR: an operation failed and the caller decides what happens next. FATAL: the program gives up right there.
typedef enum BuildLogLevel {
  BUILD_LOG_TRACE,
  BUILD_LOG_DEBUG,
  BUILD_LOG_VERBOSE,
  BUILD_LOG_INFO,
  BUILD_LOG_WARN,
  BUILD_LOG_ERROR,
  BUILD_LOG_FATAL
} BuildLogLevel;

// CHANGEME: Colors of logging levels. The lower the level, the darker its color.
static const struct {
  const char *name;
  const char *label;
  const char *color;
} build_log_levels[] = {
  [BUILD_LOG_TRACE]   = {"trace", "TRACE", "\x1b[38;5;239m"},      // dark grey
  [BUILD_LOG_DEBUG]   = {"debug", "DEBUG", "\x1b[38;5;243m"},      // grey
  [BUILD_LOG_VERBOSE] = {"verbose", "VERBOSE", "\x1b[38;5;37m"},   // dark cyan
  [BUILD_LOG_INFO]    = {"info", "INFO", "\x1b[36m"},              // cyan
  [BUILD_LOG_WARN]    = {"warn", "WARN", "\x1b[33m"},              // yellow
  [BUILD_LOG_ERROR]   = {"error", "ERROR", "\x1b[31m"},            // red
  [BUILD_LOG_FATAL]   = {"fatal", "FATAL", "\x1b[1;97;48;5;88m"},  // bold white on dark red
};

typedef enum BuildColor {
  BUILD_COLOR_AUTO,
  BUILD_COLOR_ALWAYS,
  BUILD_COLOR_NEVER
} BuildColor;

static const char *const build_color_names[] = {[BUILD_COLOR_AUTO] = "auto", [BUILD_COLOR_ALWAYS] = "always", [BUILD_COLOR_NEVER] = "never"};

static BuildLogLevel build_log_min_level = BUILD_LOG_INFO;
static BuildColor    build_log_color     = BUILD_COLOR_AUTO;

// NOTE: Returns NULL when the variable is not set or is empty.
// NOTE: No TRACE here: build_log() calls this, so it would recurse.
static const char *get_env(const char *name) {
  const char *value = getenv(name);
  return value != NULL && value[0] != '\0' ? value : NULL;
}

// NOTE: No TRACE here: build_log() calls this, so it would recurse.
// NOTE: A Windows console shows colors only with virtual terminal processing, so this turns it on.
static bool is_terminal(FILE *stream) {
#ifdef _WIN32
#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
  HANDLE console = (HANDLE)_get_osfhandle(_fileno(stream));
  DWORD  mode    = 0;

  return GetConsoleMode(console, &mode) && SetConsoleMode(console, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#else
  return isatty(fileno(stream)) != 0;
#endif
}

static void build_log(BuildLogLevel level, const char *format, ...) {
  if (level < build_log_min_level) {
    return;
  }

  // NOTE: Labels are padded to the longest one, VERBOSE, plus a space.
  static const char padding[] = "        ";

  FILE       *stream = level >= BUILD_LOG_WARN ? stderr : stdout;
  const char *label  = build_log_levels[level].label;

  bool color = build_log_color == BUILD_COLOR_ALWAYS ||
               (build_log_color == BUILD_COLOR_AUTO && get_env("NO_COLOR") == NULL && is_terminal(stream));

  if (color) {
    fprintf(stream, "\x1b[90m[BUILD]\x1b[0m %s%s\x1b[0m%s", build_log_levels[level].color, label, padding + strlen(label));
  } else {
    fprintf(stream, "[BUILD] %s%s", label, padding + strlen(label));
  }

  va_list args;
  va_start(args, format);
  vfprintf(stream, format, args);
  va_end(args);

  fputc('\n', stream);
  fflush(stream);
}

#define LOG_TRACE(...)   build_log(BUILD_LOG_TRACE, __VA_ARGS__)
#define LOG_DEBUG(...)   build_log(BUILD_LOG_DEBUG, __VA_ARGS__)
#define LOG_VERBOSE(...) build_log(BUILD_LOG_VERBOSE, __VA_ARGS__)
#define LOG_INFO(...)    build_log(BUILD_LOG_INFO, __VA_ARGS__)
#define LOG_WARN(...)    build_log(BUILD_LOG_WARN, __VA_ARGS__)
#define LOG_ERROR(...)   build_log(BUILD_LOG_ERROR, __VA_ARGS__)
#define LOG_FATAL(...)   build_log(BUILD_LOG_FATAL, __VA_ARGS__)

// NOTE: %s must not get NULL; optional strings go through this.
#define LOG_STR(s) ((s) != NULL ? (s) : "(null)")

// end of logging

// start of optly.h v3.4.0 (https://github.com/strongleong/optly)
#define OPTLY_MAX_POSITIONALS    64
#define OPTLY_FLAG_BUFFER_LENGTH 256
#define OPTLY_ENUM_WIDTH         80
#define OPTLY_MAX_ERRORS         32
#define OPTLY_HELP_SHORT_FLAG    'h'
#define OPTLY_LOG(level, ...)    (optly_quiet ? (void)0 : build_log(BUILD_LOG_##level, __VA_ARGS__))

// NOTE: Set while a binary older than build.c parses the arguments before its rebuild: the rebuilt one reports their errors.
static bool optly_quiet = false;

typedef enum OptlyFlagType {
  OPTLY_TYPE_BOOL,
  OPTLY_TYPE_CHAR,
  OPTLY_TYPE_STRING,
  OPTLY_TYPE_INT8,
  OPTLY_TYPE_INT16,
  OPTLY_TYPE_INT32,
  OPTLY_TYPE_INT64,
  OPTLY_TYPE_UINT8,
  OPTLY_TYPE_UINT16,
  OPTLY_TYPE_UINT32,
  OPTLY_TYPE_UINT64,
  OPTLY_TYPE_FLOAT,
  OPTLY_TYPE_DOUBLE,
  OPTLY_TYPE_ENUM,
} OptlyFlagType;

typedef union OptlyFlagValue {
  bool as_bool;

  char   as_char;
  char  *as_string;
  char **as_enum;

  int8_t  as_int8;
  int16_t as_int16;
  int32_t as_int32;
  int64_t as_int64;

  uint8_t  as_uint8;
  uint16_t as_uint16;
  uint32_t as_uint32;
  uint64_t as_uint64;

  float  as_float;
  double as_double;
} OptlyFlagValue;

typedef struct {
  char *fullname;
  char  shortname;
  char *description;

  bool required;
  bool present;
  bool disabled;

  OptlyFlagValue value;
  OptlyFlagType  type;
} OptlyFlag;

typedef struct {
  char *name;
  char *description;

  size_t min;
  size_t max;

  char  *values[OPTLY_MAX_POSITIONALS];
  size_t count;
} OptlyPositional;

typedef struct OptlyCommand OptlyCommand;

struct OptlyCommand {
  char *name;
  char *description;

  OptlyFlag       *flags;
  OptlyCommand    *commands;
  OptlyPositional *positionals;

  OptlyCommand *next_command;
  OptlyCommand *parent;

  char *usage_pre;
  char *usage_post;
};

typedef enum OptlyErrorKind {
  OPTLY_OK = 0,
  OPTLY_ERR_UNKNOWN_FLAG,
  OPTLY_ERR_UNKNOWN_COMMAND,
  OPTLY_ERR_MISSING_VALUE,
  OPTLY_ERR_INVALID_VALUE,
  OPTLY_ERR_MISSING_REQUIRED,
  OPTLY_ERR_POSITIONAL_TOO_FEW,
  OPTLY_ERR_POSITIONAL_TOO_MANY,
  OPTLY_ERR_DUPLICATE_VARIADIC,
  OPTLY_ERR_BATCH_NON_BOOL,
  Count_OptlyError
} OptlyErrorKind;

typedef struct OptlyError {
  OptlyErrorKind kind;
  const char    *arg;
} OptlyError;

typedef struct OptlyErrors {
  OptlyError items[OPTLY_MAX_ERRORS];
  size_t     count;
} OptlyErrors;

#define OPTLY_NULL_FLAG       {.fullname = NULL}
#define OPTLY_NULL_COMMAND    {.name = NULL}
#define OPTLY_NULL_POSITIONAL {.name = NULL}

// NOTE: Forcing designated initializer for automatically zero-initializing missing fields
// NOTE: The name is part of the "...": ISO C99 needs at least one argument there.
#define optly_flag(...)         \
  (OptlyFlag) {                 \
    .fullname = __VA_ARGS__,    \
    .present  = false           \
  }

#define optly_command(...) \
  (OptlyCommand) {         \
    .name = __VA_ARGS__    \
  }

#define optly_flags(...)         \
  (OptlyFlag[]) {                \
    __VA_ARGS__, OPTLY_NULL_FLAG \
  }
#define optly_commands(...)         \
  (OptlyCommand[]) {                \
    __VA_ARGS__, OPTLY_NULL_COMMAND \
  }

#define optly_positional(...) \
  (OptlyPositional) {         \
    .name = __VA_ARGS__       \
  }
#define optly_positionals(...)         \
  (OptlyPositional[]) {                \
    __VA_ARGS__, OPTLY_NULL_POSITIONAL \
  }

#define optly_flag_bool(...)   optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_BOOL)
#define optly_flag_char(...)   optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_CHAR)
#define optly_flag_string(...) optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_STRING)
#define optly_flag_int8(...)   optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_INT8)
#define optly_flag_int16(...)  optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_INT16)
#define optly_flag_int32(...)  optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_INT32)
#define optly_flag_int64(...)  optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_INT64)
#define optly_flag_uint8(...)  optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_UINT8)
#define optly_flag_uint16(...) optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_UINT16)
#define optly_flag_uint32(...) optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_UINT32)
#define optly_flag_uint64(...) optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_UINT64)
#define optly_flag_float(...)  optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_FLOAT)
#define optly_flag_double(...) optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_DOUBLE)
#define optly_flag_enum(...)   optly_flag(__VA_ARGS__, .type = OPTLY_TYPE_ENUM)

#define optly_enum_values(...)  \
  .value.as_enum = (char *[]) { \
    __VA_ARGS__, NULL           \
  }

static inline bool optly_is_flag_null(const OptlyFlag *flag) {
  return flag == NULL || (flag->fullname == NULL && flag->shortname == 0);
}

static inline bool optly_is_command_null(const OptlyCommand *cmd) {
  return cmd == NULL || cmd->name == NULL;
}

static OptlyFlag optly_builtin_flags[] = {
  {
    .fullname    = "help",
    .shortname   = OPTLY_HELP_SHORT_FLAG,
    .description = "Show this message",
    .type        = OPTLY_TYPE_BOOL,
  },
  OPTLY_NULL_FLAG,
};

#define SHIFT_ARG(argv, argc) (++(argv), --(argc))

static const char *optly_error_messages[] = {
  [OPTLY_OK]                      = "No error",
  [OPTLY_ERR_UNKNOWN_FLAG]        = "Unknown flag",
  [OPTLY_ERR_UNKNOWN_COMMAND]     = "Unknown command",
  [OPTLY_ERR_MISSING_VALUE]       = "Flag requires a value",
  [OPTLY_ERR_INVALID_VALUE]       = "Invalid value for flag",
  [OPTLY_ERR_MISSING_REQUIRED]    = "Required flag is not present",
  [OPTLY_ERR_POSITIONAL_TOO_FEW]  = "Not enough positional arguments",
  [OPTLY_ERR_POSITIONAL_TOO_MANY] = "Too many positional arguments",
  [OPTLY_ERR_DUPLICATE_VARIADIC]  = "Duplicate variadic positional",
  [OPTLY_ERR_BATCH_NON_BOOL]      = "Cannot batch non-boolean flags",
};

static inline const char *optly_error_message(OptlyErrorKind err) {
  assert(Count_OptlyError == 10 && "Forgot to update optly_error_message");

  assert(err >= OPTLY_OK && err < Count_OptlyError);
  return optly_error_messages[err];
}

void optly_error_print(const OptlyErrors *errs) {
  for (size_t i = 0; i < errs->count; i++) {
    fprintf(stdout, "ERROR: %s (%s)\n", optly_error_message(errs->items[i].kind), errs->items[i].arg);
  }
}

static void optly_push_error(OptlyErrors *errs, OptlyErrorKind err, const char *arg) {
  if (!errs) {
    return;
  }

  if (errs->count < OPTLY_MAX_ERRORS) {
    errs->items[errs->count++] = (OptlyError){err, arg};
  }
}

size_t optly_errors_count(const OptlyErrors *errs) {
  return errs ? errs->count : 0;
}

OptlyError optly_errors_at(const OptlyErrors *errs, size_t i) {
  return errs->items[i];
}

static bool optly_has_commands(OptlyCommand *cmd) {
  return cmd && cmd->commands && !optly_is_command_null(cmd->commands);
}

static bool optly_has_positionals(OptlyCommand *cmd) {
  return cmd && cmd->positionals && cmd->positionals->name;
}

static void optly_usage_positionals_signature(OptlyPositional *pos) {
  if (!pos) return;

  for (; pos->name; pos++) {
    bool required = pos->min > 0;
    bool variadic = pos->max == 0 || pos->max > 1;

    if (required)
      fprintf(stderr, " <%s%s>", pos->name, variadic ? "..." : "");
    else
      fprintf(stderr, " [%s%s]", pos->name, variadic ? "..." : "");
  }
}

static void optly_usage_path(OptlyCommand *cmd) {
  if (cmd->parent) {
    optly_usage_path(cmd->parent);
    fprintf(stderr, " ");
  }

  fprintf(stderr, "%s", cmd->name);
}

static void optly_usage_signature(OptlyCommand *cmd) {
  fprintf(stderr, "Usage: ");
  optly_usage_path(cmd);

  // NOTE: Every command has --help.
  fprintf(stderr, " [FLAGS]");

  if (optly_has_positionals(cmd))
    optly_usage_positionals_signature(cmd->positionals);

  // NOTE: optly never requires a command, so it is shown as optional.
  if (optly_has_commands(cmd))
    fprintf(stderr, " [COMMAND]");

  fprintf(stderr, "\n");
}

static const char *optly_flag_type_name(OptlyFlagType type) {
  switch (type) {
    case OPTLY_TYPE_BOOL:   return "";
    case OPTLY_TYPE_CHAR:   return "<char>";
    case OPTLY_TYPE_STRING: return "<str>";
    case OPTLY_TYPE_INT8:   return "<i8>";
    case OPTLY_TYPE_INT16:  return "<i16>";
    case OPTLY_TYPE_INT32:  return "<i32>";
    case OPTLY_TYPE_INT64:  return "<i64>";
    case OPTLY_TYPE_UINT8:  return "<u8>";
    case OPTLY_TYPE_UINT16: return "<u16>";
    case OPTLY_TYPE_UINT32: return "<u32>";
    case OPTLY_TYPE_UINT64: return "<u64>";
    case OPTLY_TYPE_FLOAT:  return "<float>";
    case OPTLY_TYPE_DOUBLE: return "<double>";
    case OPTLY_TYPE_ENUM:   return "<enum>";
  }

  return "";
}

// NOTE: Writes the left column of a flag's usage line, e.g. "-l --level <enum>".
static size_t optly_flag_signature(const OptlyFlag *flag, char *buf, size_t cap) {
  const char *type  = optly_flag_type_name(flag->type);
  const char *space = type[0] ? " " : "";

  if (flag->shortname && flag->fullname) {
    snprintf(buf, cap, "-%c --%s%s%s", flag->shortname, flag->fullname, space, type);
  } else if (flag->fullname) {
    snprintf(buf, cap, "--%s%s%s", flag->fullname, space, type);
  } else {
    snprintf(buf, cap, "-%c%s%s", flag->shortname, space, type);
  }

  return strlen(buf);
}

static size_t optly_flag_width(const OptlyFlag *flag) {
  char buf[OPTLY_FLAG_BUFFER_LENGTH + 16];
  return optly_flag_signature(flag, buf, sizeof(buf));
}

static size_t optly_flag_print_width(OptlyFlag *flags) {
  size_t max = 0;

  for (OptlyFlag *flag = optly_builtin_flags; !optly_is_flag_null(flag); flag++) {
    size_t len = optly_flag_width(flag);

    if (len > max) {
      max = len;
    }
  }

  for (OptlyFlag *flag = flags; !optly_is_flag_null(flag); flag++) {
    size_t len = optly_flag_width(flag);

    if (len > max) {
      max = len;
    }
  }

  return max;
}

static void optly_print_default_value(OptlyFlag *flag) {
  if (flag->type == OPTLY_TYPE_BOOL) {
    return;
  }

  fprintf(stderr, " (default: ");

  switch (flag->type) {
    case OPTLY_TYPE_CHAR:   fprintf(stderr, "%c", flag->value.as_char); break;
    case OPTLY_TYPE_STRING: fprintf(stderr, "%s", flag->value.as_string); break;
    case OPTLY_TYPE_INT8:   fprintf(stderr, "%d", flag->value.as_int8); break;
    case OPTLY_TYPE_INT16:  fprintf(stderr, "%d", flag->value.as_int16); break;
    case OPTLY_TYPE_INT32:  fprintf(stderr, "%d", flag->value.as_int32); break;
    case OPTLY_TYPE_INT64:  fprintf(stderr, "%lld", (long long)flag->value.as_int64); break;
    case OPTLY_TYPE_UINT8:  fprintf(stderr, "%u", flag->value.as_uint8); break;
    case OPTLY_TYPE_UINT16: fprintf(stderr, "%u", flag->value.as_uint16); break;
    case OPTLY_TYPE_UINT32: fprintf(stderr, "%u", flag->value.as_uint32); break;
    case OPTLY_TYPE_UINT64: fprintf(stderr, "%llu", (unsigned long long)flag->value.as_uint64); break;
    case OPTLY_TYPE_FLOAT:  fprintf(stderr, "%f", flag->value.as_float); break;
    case OPTLY_TYPE_DOUBLE: fprintf(stderr, "%f", flag->value.as_double); break;
    default:                break;
  }

  fprintf(stderr, ")");
}

static size_t optly_command_print_width(OptlyCommand *commands) {
  size_t max = 0;

  for (OptlyCommand *cmd = commands; !optly_is_command_null(cmd); cmd++) {
    size_t len = strlen(cmd->name);

    if (len > max) {
      max = len;
    }
  }

  return max;
}

static void optly_usage_commands_list(OptlyCommand *commands) {
  if (!commands) return;

  fprintf(stderr, "\nCOMMANDS\n");
  size_t pad = optly_command_print_width(commands);

  for (OptlyCommand *cmd = commands; !optly_is_command_null(cmd); cmd++) {
    fprintf(stderr, "  %-*s  %s\n", (int)pad, cmd->name, cmd->description ? cmd->description : "");
  }
}

static void optly_usage_enum_values(char *const *values) {
  const char   prefix[] = "      [";
  const size_t indent   = sizeof(prefix) - 1;
  size_t       column   = indent;

  fputs(prefix, stderr);

  for (char *const *v = values; *v; v++) {
    // NOTE: Include the following '|' or ']'.
    size_t len = strlen(*v) + 1;

    if (OPTLY_ENUM_WIDTH && v != values && column + len > OPTLY_ENUM_WIDTH) {
      fprintf(stderr, "\n%*s", (int)indent, "");
      column = indent;
    }

    fprintf(stderr, "%s%c", *v, v[1] ? '|' : ']');
    column += len;
  }

  fputc('\n', stderr);
}

static void optly_usage_flag(OptlyFlag *flag, size_t pad) {
  char buf[OPTLY_FLAG_BUFFER_LENGTH + 16];

  optly_flag_signature(flag, buf, sizeof(buf));
  fprintf(stderr, "  %-*s  %s", (int)pad, buf, flag->description ? flag->description : "");

  if (flag->required) {
    fprintf(stderr, " (required)");
  } else if (flag->type == OPTLY_TYPE_ENUM && flag->value.as_enum) {
    if (flag->value.as_enum[0]) {
      fprintf(stderr, " (default: %s)", flag->value.as_enum[0]);
    }
  } else if (flag->value.as_string != NULL) {
    optly_print_default_value(flag);
  }

  fprintf(stderr, "\n");

  if (flag->type == OPTLY_TYPE_ENUM && flag->value.as_enum && flag->value.as_enum[1]) {
    optly_usage_enum_values(flag->value.as_enum + 1);
  }
}

static void optly_usage_flags(OptlyFlag *flags) {
  fprintf(stderr, "\nFLAGS\n");

  size_t pad = optly_flag_print_width(flags);

  for (OptlyFlag *flag = flags; !optly_is_flag_null(flag); flag++) {
    optly_usage_flag(flag, pad);
  }

  if (!optly_is_flag_null(flags)) {
    fprintf(stderr, "\n");
  }

  for (OptlyFlag *flag = optly_builtin_flags; !optly_is_flag_null(flag); flag++) {
    optly_usage_flag(flag, pad);
  }
}

static void optly_usage_positionals(OptlyPositional *pos) {
  if (!pos) return;

  int pad = 0;

  for (OptlyPositional *p = pos; p->name; p++) {
    int len = (int)strlen(p->name);
    pad     = len > pad ? len : pad;
  }

  fprintf(stderr, "\nPOSITIONAL ARGUMENTS\n");

  for (; pos->name; pos++) {
    fprintf(stderr, "  %-*s  ", pad, pos->name);

    if (pos->description) {
      fprintf(stderr, "%s ", pos->description);
    }

    if (pos->max == 0) {
      fprintf(stderr, "(%zu.. values)\n", pos->min);
    } else {
      fprintf(stderr, "(%zu..%zu values)\n", pos->min, pos->max);
    }
  }
}

static void optly_usage(OptlyCommand *command) {
  if (command->description) {
    fprintf(stderr, "%s\n\n", command->description);
  }

  optly_usage_signature(command);

  if (command->usage_pre) {
    fprintf(stderr, "\n%s\n", command->usage_pre);
  }

  optly_usage_commands_list(command->commands);
  optly_usage_positionals(command->positionals);
  optly_usage_flags(command->flags);

  if (command->usage_post) {
    fprintf(stderr, "\n%s\n", command->usage_post);
  }
}

static bool optly_flag_matches(const char *arg, const OptlyFlag *flag) {
  if (!arg || arg[0] != '-' || arg[1] == '\0') {
    return false;
  }

  bool        is_long = arg[1] == '-';
  const char *name    = arg + (is_long ? 2 : 1);

  if (*name == '/') {
    name++;
  }

  if (is_long) {
    return flag->fullname && strcmp(name, flag->fullname) == 0;
  }

  return flag->shortname && *name == flag->shortname;
}

static OptlyFlag *optly_find_flag_in_list(const char *arg, OptlyFlag *flags) {
  for (OptlyFlag *flag = flags; !optly_is_flag_null(flag); flag++) {
    if (optly_flag_matches(arg, flag)) {
      return flag;
    }
  }

  return NULL;
}

static OptlyFlag *optly_find_flag(const char *arg, OptlyCommand *command) {
  // NOTE: Built-ins take precedence over user-defined flags.
  OptlyFlag *flag = optly_find_flag_in_list(arg, optly_builtin_flags);

  if (flag) {
    return flag;
  }

  return optly_find_flag_in_list(arg, command ? command->flags : NULL);
}

static OptlyFlag *optly_log_unknown_flag(const char *arg, OptlyCommand *command) {
  OptlyCommand *child = command;

  for (OptlyCommand *owner = command ? command->parent : NULL; owner; owner = owner->parent) {
    OptlyFlag *flag = optly_find_flag_in_list(arg, owner->flags);

    if (flag) {
      OPTLY_LOG(ERROR, "Unknown flag: %s (a flag of '%s', put it before '%s')", arg, owner->name, child->name);
      return flag;
    }

    child = owner;
  }

  OPTLY_LOG(ERROR, "Unknown flag: %s", arg);
  return NULL;
}

static void optly_flag_set_value(OptlyFlag *flag, char *value, OptlyErrors *errs) {
  assert(flag);

  if (flag->type != OPTLY_TYPE_BOOL && !value) {
    OPTLY_LOG(ERROR, "Flag --%s requires value", flag->fullname);
    optly_push_error(errs, OPTLY_ERR_MISSING_VALUE, flag->fullname);
    return;
  }

  if (flag->type == OPTLY_TYPE_BOOL && value) {
    OPTLY_LOG(ERROR, "Flag --%s takes no value, got '%s'", flag->fullname, value);
    optly_push_error(errs, OPTLY_ERR_INVALID_VALUE, value);
    return;
  }

  OptlyFlagValue parsed = {0};
  char          *end    = NULL;

  switch (flag->type) {
    case OPTLY_TYPE_BOOL:   parsed.as_bool = true; break;
    case OPTLY_TYPE_CHAR:   parsed.as_char = *value; break;
    case OPTLY_TYPE_STRING: parsed.as_string = value; break;
    case OPTLY_TYPE_INT8:   parsed.as_int8 = (int8_t)strtoll(value, &end, 10); break;
    case OPTLY_TYPE_INT16:  parsed.as_int16 = (int16_t)strtoll(value, &end, 10); break;
    case OPTLY_TYPE_INT32:  parsed.as_int32 = (int32_t)strtoll(value, &end, 10); break;
    case OPTLY_TYPE_INT64:  parsed.as_int64 = (int64_t)strtoll(value, &end, 10); break;
    case OPTLY_TYPE_UINT8:  parsed.as_uint8 = (uint8_t)strtoull(value, &end, 10); break;
    case OPTLY_TYPE_UINT16: parsed.as_uint16 = (uint16_t)strtoull(value, &end, 10); break;
    case OPTLY_TYPE_UINT32: parsed.as_uint32 = (uint32_t)strtoull(value, &end, 10); break;
    case OPTLY_TYPE_UINT64: parsed.as_uint64 = (uint64_t)strtoull(value, &end, 10); break;
    case OPTLY_TYPE_FLOAT:  parsed.as_float = strtof(value, &end); break;
    case OPTLY_TYPE_DOUBLE: parsed.as_double = strtod(value, &end); break;
    case OPTLY_TYPE_ENUM:   {
      char **choice = flag->value.as_enum + 1;

      while (*choice && strcmp(*choice, value) != 0) {
        choice++;
      }

      if (!*choice) {
        OPTLY_LOG(ERROR, "Invalid enum value '%s' for --%s", value, flag->fullname);
        optly_push_error(errs, OPTLY_ERR_INVALID_VALUE, value);
        return;
      }

      break;
    }
  }

  if (end && (end == value || *end != '\0')) {
    OPTLY_LOG(ERROR, "Argument '%s' is not a number (%s)", flag->fullname, value);
    optly_push_error(errs, OPTLY_ERR_INVALID_VALUE, value);
    return;
  }

  if (flag->disabled) {
    return;
  }

  flag->present = true;

  if (flag->type == OPTLY_TYPE_ENUM) {
    flag->value.as_enum[0] = value;
  } else {
    flag->value = parsed;
  }
}

static bool optly_parse_batch_flags(char *arg, char *next, OptlyCommand *command, OptlyErrors *errs) {
  char *end = arg + strcspn(arg, "=");

  for (char *c = arg + 1; c < end; c++) {
    bool disabled = *c == '/';

    if (disabled && c + 1 < end) {
      c++;
    }

    char       sarg[] = {'-', *c, '\0'};
    OptlyFlag *flag   = optly_find_flag(sarg, command);

    if (!flag) {
      OPTLY_LOG(ERROR, "Unknown short flag: %s", sarg);
      optly_push_error(errs, OPTLY_ERR_UNKNOWN_FLAG, arg);
      continue;
    }

    flag->disabled = disabled;

    if (c + 1 == end && *end == '=') {
      optly_flag_set_value(flag, end + 1, errs);
      break;
    }

    if (flag->type == OPTLY_TYPE_BOOL) {
      optly_flag_set_value(flag, NULL, errs);
      continue;
    }

    if (c + 1 != end) {
      OPTLY_LOG(ERROR, "Cannot batch non-boolean flag %s in %s", sarg, arg);
      optly_push_error(errs, OPTLY_ERR_BATCH_NON_BOOL, &flag->shortname);
      continue;
    }

    if (!next) {
      OPTLY_LOG(ERROR, "No value for flag %s", sarg);
      optly_push_error(errs, OPTLY_ERR_MISSING_VALUE, flag->fullname);
      break;
    }

    optly_flag_set_value(flag, next, errs);
    return true;
  }

  return false;
}

static bool optly_parse_flags(char *arg, char *next, OptlyCommand *command, OptlyErrors *errs) {
  char *name     = arg + (arg[1] == '-' ? 2 : 1);
  bool  disabled = *name == '/';

  if (disabled) {
    name++;
  }

  if (arg[1] != '-' && *name && name[1] && name[1] != '=') {
    return optly_parse_batch_flags(arg, next, command, errs);
  }

  char *eq = strchr(arg, '=');
  char  tmp[OPTLY_FLAG_BUFFER_LENGTH];

  if (eq) {
    size_t len = (size_t)(eq - arg);

    if (len >= sizeof(tmp)) {
      OPTLY_LOG(ERROR, "Unknown flag: %s", arg);
      optly_push_error(errs, OPTLY_ERR_UNKNOWN_FLAG, arg);
      return false;
    }

    memcpy(tmp, arg, len);
    tmp[len] = '\0';
  }

  const char *key   = eq ? tmp : arg;
  OptlyFlag  *flag  = optly_find_flag(key, command);
  bool        known = flag != NULL;

  if (!known) {
    flag = optly_log_unknown_flag(key, command);
    optly_push_error(errs, OPTLY_ERR_UNKNOWN_FLAG, arg);
  }

  bool consume = flag && flag->type != OPTLY_TYPE_BOOL && !eq && next && next[0] != '-';

  if (known) {
    char *value = eq ? eq + 1 : NULL;

    flag->disabled = disabled;
    optly_flag_set_value(flag, consume ? next : value, errs);
  }

  return consume;
}

static OptlyCommand *optly_parse_command(const char *arg, OptlyCommand *commands) {
  for (OptlyCommand *cmd = commands; !optly_is_command_null(cmd); cmd++) {
    if (strcmp(arg, cmd->name) == 0) {
      return cmd;
    }
  }

  return NULL;
}

static void optly_push_positional(OptlyCommand *cmd, char *value) {
  if (!cmd->positionals) return;
  size_t pos_count = 0;

  for (OptlyPositional *p = cmd->positionals; p->name; p++) {
    pos_count++;

    // Ensure at least 1 arg in optioanl positional
    size_t min = p->min == 0 ? 1 : p->min;

    if (p->count < min) {
      p->values[p->count++] = value;
      return;
    }
  }

  OptlyPositional *last_p         = &cmd->positionals[pos_count - 1];
  last_p->values[last_p->count++] = value;

  for (size_t i = pos_count - 1; i > 0; i--) {
    OptlyPositional *p      = &cmd->positionals[i];
    OptlyPositional *p_prev = &cmd->positionals[i - 1];

    if (p->count > p->max && p->max != 0) {
      p_prev->values[p_prev->count++] = p->values[0];

      for (size_t j = 0; j < p->count - 1; j++) {
        p->values[j] = p->values[j + 1];
      }

      p->count--;
    }
  }
}

static void optly_validate_flags(OptlyCommand *cmd, OptlyErrors *errors) {
  for (OptlyFlag *flag = cmd->flags; !optly_is_flag_null(flag); flag++) {
    if (flag->required && !flag->present) {
      OPTLY_LOG(ERROR, "Required flag '--%s' is not present", flag->fullname);
      optly_push_error(errors, OPTLY_ERR_MISSING_REQUIRED, flag->fullname);
    }
  }
}

static void optly_validate_positionals(OptlyCommand *cmd, OptlyErrors *errors) {
  if (!cmd->positionals) {
    return;
  }

  bool infinite_found = false;

  for (OptlyPositional *pos = cmd->positionals; pos->name; pos++) {
    if (pos->max == 0) {
      if (infinite_found) {
        OPTLY_LOG(FATAL, "Positional '%s' allows infinite values, but another variadic positional already exists", pos->name);
        optly_push_error(errors, OPTLY_ERR_DUPLICATE_VARIADIC, pos->name);
      }

      infinite_found = true;
    }

    if (pos->count < pos->min) {
      OPTLY_LOG(ERROR, "Not enough values for positional '%s'", pos->name);
      optly_push_error(errors, OPTLY_ERR_POSITIONAL_TOO_FEW, pos->name);
    }

    if (pos->max != 0 && pos->count > pos->max) {
      OPTLY_LOG(ERROR, "Too many values for positional '%s'", pos->name);
      optly_push_error(errors, OPTLY_ERR_POSITIONAL_TOO_MANY, pos->name);
    }
  }
}

static bool optly_is_command(OptlyCommand *command, const char *name) {
  return command && strcmp(command->name, name) == 0;
}

static const OptlyFlag *optly_get_flag(const OptlyCommand *command, const char *name) {
  if (!name) {
    return NULL;
  }

  for (const OptlyFlag *flag = optly_builtin_flags; !optly_is_flag_null(flag); flag++) {
    if (strcmp(flag->fullname, name) == 0) {
      return flag;
    }
  }

  if (!command) {
    return NULL;
  }

  for (const OptlyFlag *flag = command->flags; !optly_is_flag_null(flag); flag++) {
    if (strcmp(flag->fullname, name) == 0) {
      return flag;
    }
  }

  return NULL;
}

static bool optly_flag_value_bool(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_bool : false;
}

char optly_flag_value_char(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_char : '\0';
}

static char *optly_flag_value_string(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_string : "";
}

int8_t optly_flag_value_int8(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_int8 : 0;
}

int16_t optly_flag_value_int16(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_int16 : 0;
}

int32_t optly_flag_value_int32(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_int32 : 0;
}

int64_t optly_flag_value_int64(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_int64 : 0;
}

uint8_t optly_flag_value_uint8(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_uint8 : 0;
}

uint16_t optly_flag_value_uint16(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_uint16 : 0;
}

uint32_t optly_flag_value_uint32(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_uint32 : 0;
}

uint64_t optly_flag_value_uint64(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_uint64 : 0;
}

float optly_flag_value_float(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_float : 0;
}

double optly_flag_value_double(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_double : 0;
}

static char *optly_flag_value_enum(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_enum[0] : "";
}

static OptlyPositional *optly_get_positional(OptlyCommand *command, const char *name) {
  for (OptlyPositional *p = command->positionals; p->name; p++) {
    if (strcmp(p->name, name) == 0) {
      return p;
    }
  }

  return NULL;
}

static OptlyErrors optly_parse_args(int argc, char *argv[], OptlyCommand *main_cmd) {
  assert(argc > 0);
  OptlyErrors errors = {0};

  for (OptlyFlag *flag = optly_builtin_flags; !optly_is_flag_null(flag); flag++) {
    flag->present       = false;
    flag->disabled      = false;
    flag->value.as_bool = false;
  }

  if (main_cmd->name == NULL) {
    main_cmd->name = argv[0];
  }

  OptlyCommand *current_cmd     = main_cmd;
  bool          positional_only = false;

  SHIFT_ARG(argv, argc);

  while (argc > 0) {
    char *arg = *argv;

    if (!arg) {
      break;
    }

    if (positional_only) {
      optly_push_positional(current_cmd, arg);
      SHIFT_ARG(argv, argc);
      continue;
    }

    if (strcmp(arg, "--") == 0) {
      positional_only = true;
      SHIFT_ARG(argv, argc);
      continue;
    }

    if (arg[0] == '-') {
      if (optly_parse_flags(arg, argc > 1 ? argv[1] : NULL, current_cmd, &errors)) {
        SHIFT_ARG(argv, argc);
      }

      SHIFT_ARG(argv, argc);
      continue;
    }

    OptlyCommand *cmd = optly_parse_command(arg, current_cmd->commands);

    if (cmd) {
      current_cmd->next_command = cmd;
      cmd->parent               = current_cmd;
      current_cmd               = cmd;
    } else {
      if (current_cmd->positionals) {
        optly_push_positional(current_cmd, arg);
      } else {
        OPTLY_LOG(ERROR, "Unknown command %s", arg);
        optly_push_error(&errors, OPTLY_ERR_UNKNOWN_COMMAND, arg);
      }
    }

    SHIFT_ARG(argv, argc);
  }

  const OptlyFlag *help = optly_get_flag(main_cmd, "help");

  if (!help->present) {
    for (OptlyCommand *cmd = main_cmd; cmd; cmd = cmd->next_command) {
      optly_validate_flags(cmd, &errors);
      optly_validate_positionals(cmd, &errors);
    }
  }

  current_cmd->next_command = NULL;

  return errors;
}

// end of optly.h

// NOTE: Exit codes of ./build, also listed in --help.
typedef enum BuildExit {
  BUILD_EXIT_OK      = 0,
  BUILD_EXIT_FAILED  = 1,
  BUILD_EXIT_USAGE   = 2,
  BUILD_EXIT_NOTHING = 3
} BuildExit;

// NOTE: Grows as text is printed into it; data is NUL-terminated once anything was printed.
typedef struct Text {
  char  *data;
  size_t len;
  size_t cap;
} Text;

// NOTE: Exits when out of memory. No TRACE here: called for every character of a command.
static void text_printf(Text *text, const char *format, ...) {
  va_list args;

  va_start(args, format);
  int len = vsnprintf(NULL, 0, format, args);
  va_end(args);

  if (len < 0) {
    LOG_FATAL("Could not format '%s'", format);
    exit(BUILD_EXIT_FAILED);
  }

  if (text->len + (size_t)len + 1 > text->cap) {
    text->cap  = 2 * (text->len + (size_t)len + 1);
    text->data = realloc(text->data, text->cap);

    if (text->data == NULL) {
      LOG_FATAL("Out of memory");
      exit(BUILD_EXIT_FAILED);
    }
  }

  va_start(args, format);
  vsnprintf(text->data + text->len, text->cap - text->len, format, args);
  va_end(args);

  text->len += (size_t)len;
}

// NOTE: Quoted for a POSIX shell, or on Windows the way the C runtime of the child splits its command line again.
// NOTE: No TRACE here: called for every argument.
static void quote_arg(Text *text, const char *arg) {
#ifdef _WIN32
  if (*arg != '\0' && strpbrk(arg, " \t\"") == NULL) {
    text_printf(text, "%s", arg);
    return;
  }

  text_printf(text, "\"");

  for (const char *p = arg;; p++) {
    size_t slashes = strspn(p, "\\");

    p += slashes;

    // NOTE: Backslashes are doubled only before a quote, the closing one included.
    for (size_t i = 0; i < (*p == '"' || *p == '\0' ? 2 * slashes : slashes); i++) {
      text_printf(text, "\\");
    }

    if (*p == '\0') {
      break;
    }

    text_printf(text, "%s%c", *p == '"' ? "\\" : "", *p);
  }

  text_printf(text, "\"");
#else
  bool quote = strpbrk(arg, " \t\"\\") != NULL;

  text_printf(text, "%s", quote ? "\"" : "");

  for (const char *p = arg; *p != '\0'; p++) {
    text_printf(text, "%s%c", quote && (*p == '"' || *p == '\\') ? "\\" : "", *p);
  }

  text_printf(text, "%s", quote ? "\"" : "");
#endif
}

// start of platform-specific code
#ifdef _WIN32
#define PATH_SEP          "\\"
#define EXE_SUFFIX        ".exe"
#define BUILD_SELF_BINARY ".\\build.exe"
#define NULL_DEVICE       "NUL"
#define getcwd            _getcwd
#define popen             _popen
#define pclose            _pclose
#define fileno            _fileno
#define dup               _dup
#define dup2              _dup2
#define close             _close
#else
#define PATH_SEP          "/"
#define EXE_SUFFIX        ""
#define BUILD_SELF_BINARY "./build"
#define NULL_DEVICE       "/dev/null"
#endif

typedef enum FsType {
  FS_EXISTS,
  FS_FILE,
  FS_DIR
} FsType;

typedef struct DirEntry {
  char name[BUILD_NAME_MAX];
  bool dir;
  bool file;
} DirEntry;

static bool is_fs(const char *path, FsType type) {
  LOG_TRACE("is_fs(\"%s\", %d)", path, type);

#ifdef _WIN32
  DWORD attributes = GetFileAttributesA(path);

  if (attributes == INVALID_FILE_ATTRIBUTES) {
    return false;
  }

  if (type == FS_EXISTS) {
    return true;
  }

  if (type == FS_DIR) {
    return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  }

  return (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
  struct stat st;

  if (stat(path, &st) != 0) {
    return false;
  }

  if (type == FS_EXISTS) {
    return true;
  }

  if (type == FS_DIR) {
    return S_ISDIR(st.st_mode);
  }

  return S_ISREG(st.st_mode);
#endif
}

static int make_dir(const char *path) {
  LOG_TRACE("make_dir(\"%s\")", path);

#ifdef _WIN32
  return _mkdir(path);
#else
  return mkdir(path, 0755);
#endif
}

static bool is_symlink(const char *path) {
  LOG_TRACE("is_symlink(\"%s\")", path);

#ifdef _WIN32
  DWORD attributes = GetFileAttributesA(path);
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
  struct stat st;
  return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
#endif
}

static bool remove_entry(const char *path, bool dir) {
  LOG_TRACE("remove_entry(\"%s\", %s)", path, dir ? "true" : "false");

#ifdef _WIN32
  // NOTE: A symlink to a directory is removed with RemoveDirectoryA, a symlink to a file with DeleteFileA.
  if (!(dir ? RemoveDirectoryA(path) : (DeleteFileA(path) || RemoveDirectoryA(path)))) {
    LOG_ERROR("Could not remove %s (error %lu)", path, GetLastError());
    return false;
  }
#else
  if ((dir ? rmdir(path) : unlink(path)) != 0) {
    LOG_ERROR("Could not remove %s: %s", path, strerror(errno));
    return false;
  }
#endif

  return true;
}

// NOTE: argv[0] may lack ".exe" on Windows.
static bool self_path(char *out, size_t cap, const char *argv0) {
  LOG_TRACE("self_path(%p, %zu, \"%s\")", (void *)out, cap, argv0);

#ifdef _WIN32
  (void)argv0;
  DWORD len = GetModuleFileNameA(NULL, out, (DWORD)cap);
  return len > 0 && len < cap;
#else
  int len = snprintf(out, cap, "%s", argv0);
  return len >= 0 && (size_t)len < cap;
#endif
}

static int process_run(char *const argv[]) {
  LOG_TRACE("process_run(%p)", (void *)argv);

  fflush(stdout);
  fflush(stderr);

#ifdef _WIN32
  // NOTE: _spawnvp joins the arguments with spaces, so each one is quoted the way the child splits them again.
  Text        quoted = {0};
  size_t      starts[BUILD_MAX_ARGS];
  const char *args[BUILD_MAX_ARGS + 1];
  size_t      count = 0;

  for (; argv[count] != NULL && count < BUILD_MAX_ARGS; count++) {
    starts[count] = quoted.len;
    quote_arg(&quoted, argv[count]);
    text_printf(&quoted, "%c", '\0');
  }

  for (size_t i = 0; i < count; i++) {
    args[i] = quoted.data + starts[i];
  }

  args[count]     = NULL;
  intptr_t status = argv[count] == NULL ? _spawnvp(_P_WAIT, argv[0], args) : -1;

  free(quoted.data);
  return status == -1 ? -1 : (int)status;
#else
  pid_t pid = fork();

  if (pid < 0) {
    return -1;
  }

  if (pid == 0) {
    execvp(argv[0], argv);
    _exit(127);
  }

  for (;;) {
    int   status;
    pid_t result = waitpid(pid, &status, 0);

    if (result < 0 && errno == EINTR) {
      continue;
    }

    if (result < 0) {
      return -1;
    }

    if (WIFEXITED(status)) {
      return WEXITSTATUS(status);
    }

    if (WIFSIGNALED(status)) {
      return 128 + WTERMSIG(status);
    }
  }
#endif
}

// NOTE: tmpfile() on Windows tries to write to the root of the drive.
static FILE *process_output_file(void) {
  LOG_TRACE("process_output_file()");

#ifdef _WIN32
  char  dir[MAX_PATH + 1];
  char  path[MAX_PATH + 1];
  DWORD len = GetTempPathA(sizeof(dir), dir);

  if (len == 0 || len >= sizeof(dir) || !GetTempFileNameA(dir, "bld", 0, path)) {
    return NULL;
  }

  FILE *file = fopen(path, "w+bD");

  if (file == NULL) {
    DeleteFileA(path);
  }

  return file;
#else
  return tmpfile();
#endif
}

// NOTE: Keep compiler and test diagnostics when a check fails.
static int process_run_quiet(char *const argv[]) {
  LOG_TRACE("process_run_quiet(%p)", (void *)argv);

  FILE *output = process_output_file();

  if (output == NULL) {
    LOG_ERROR("Could not open a temporary file for %s", argv[0]);
    return -1;
  }

  fflush(stdout);
  fflush(stderr);

  int out    = dup(fileno(stdout));
  int err    = dup(fileno(stderr));
  int status = -1;

  if (out >= 0 && err >= 0 && dup2(fileno(output), fileno(stdout)) >= 0 && dup2(fileno(output), fileno(stderr)) >= 0) {
    status = process_run(argv);
  }

  if (out >= 0) {
    if (dup2(out, fileno(stdout)) < 0) {
      status = -1;
    }

    close(out);
  }

  if (err >= 0) {
    if (dup2(err, fileno(stderr)) < 0) {
      status = -1;
    }

    close(err);
  }

  if (status != 0) {
    char   buffer[BUILD_LINE_MAX];
    size_t size;

    rewind(output);

    while ((size = fread(buffer, 1, sizeof(buffer), output)) > 0) {
      fwrite(buffer, 1, size, stderr);
    }
  }

  fclose(output);
  return status;
}

static double timer_now(void) {
#ifdef _WIN32
  LARGE_INTEGER frequency;
  LARGE_INTEGER counter;

  QueryPerformanceFrequency(&frequency);
  QueryPerformanceCounter(&counter);
  return (double)counter.QuadPart / (double)frequency.QuadPart;
#else
  struct timespec now;

  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
    return (double)clock() / (double)CLOCKS_PER_SEC;
  }

  return (double)now.tv_sec + (double)now.tv_nsec / 1000000000.0;
#endif
}

static int compare_file_times(const char *source, const char *binary) {
  LOG_TRACE("compare_file_times(\"%s\", \"%s\")", source, binary);

#ifdef _WIN32
  WIN32_FILE_ATTRIBUTE_DATA source_data;
  WIN32_FILE_ATTRIBUTE_DATA binary_data;

  if (!GetFileAttributesExA(source, GetFileExInfoStandard, &source_data)) {
    // NOTE: GetFileAttributesExA does not set errno, which the caller prints.
    errno = ENOENT;
    return -2;
  }

  if (!GetFileAttributesExA(binary, GetFileExInfoStandard, &binary_data)) {
    return 1;
  }

  return CompareFileTime(&source_data.ftLastWriteTime, &binary_data.ftLastWriteTime);
#else
  struct stat source_stat;
  struct stat binary_stat;

  if (stat(source, &source_stat) != 0) {
    return -2;
  }

  if (stat(binary, &binary_stat) != 0) {
    return 1;
  }

#if defined(__APPLE__)
  if (source_stat.st_mtime != binary_stat.st_mtime) {
    return source_stat.st_mtime > binary_stat.st_mtime ? 1 : -1;
  }

  if (source_stat.st_mtimensec != binary_stat.st_mtimensec) {
    return source_stat.st_mtimensec > binary_stat.st_mtimensec ? 1 : -1;
  }
#else
  if (source_stat.st_mtim.tv_sec != binary_stat.st_mtim.tv_sec) {
    return source_stat.st_mtim.tv_sec > binary_stat.st_mtim.tv_sec ? 1 : -1;
  }

  if (source_stat.st_mtim.tv_nsec != binary_stat.st_mtim.tv_nsec) {
    return source_stat.st_mtim.tv_nsec > binary_stat.st_mtim.tv_nsec ? 1 : -1;
  }
#endif

  return 0;
#endif
}

static bool copy_file_mtime(const char *source, const char *destination) {
  LOG_TRACE("copy_file_mtime(\"%s\", \"%s\")", source, destination);

#ifdef _WIN32
  WIN32_FILE_ATTRIBUTE_DATA source_data;

  if (!GetFileAttributesExA(source, GetFileExInfoStandard, &source_data)) {
    return false;
  }

  HANDLE file = CreateFileA(destination, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }

  BOOL ok = SetFileTime(file, NULL, NULL, &source_data.ftLastWriteTime);
  CloseHandle(file);
  return ok != 0;
#else
  struct stat     st;
  struct timespec times[2];

  if (stat(source, &st) != 0) {
    return false;
  }

#if defined(__APPLE__)
  times[0].tv_sec  = st.st_atime;
  times[0].tv_nsec = st.st_atimensec;
  times[1].tv_sec  = st.st_mtime;
  times[1].tv_nsec = st.st_mtimensec;
#else
  times[0] = st.st_atim;
  times[1] = st.st_mtim;
#endif

  return utimensat(AT_FDCWD, destination, times, 0) == 0;
#endif
}

static const char *path_basename(const char *path) {
  LOG_TRACE("path_basename(\"%s\")", path);

  const char *slash     = strrchr(path, '/');
  const char *backslash = strrchr(path, '\\');

  if (backslash != NULL && (slash == NULL || backslash > slash)) {
    slash = backslash;
  }

  return slash == NULL ? path : slash + 1;
}

static bool path_join(char *out, size_t cap, const char *left, const char *right) {
  LOG_TRACE("path_join(%p, %zu, \"%s\", \"%s\")", (void *)out, cap, left, right);

  size_t      len       = strlen(left);
  const char *separator = PATH_SEP;

  if (len > 0 && (left[len - 1] == '/' || left[len - 1] == '\\')) {
    separator = "";
  }

  int n = snprintf(out, cap, "%s%s%s", left, separator, right);
  return n >= 0 && (size_t)n < cap;
}

static int list_dir(const char *path, DirEntry *entries) {
  LOG_TRACE("list_dir(\"%s\", %p)", path, (void *)entries);

  int count = 0;

#ifdef _WIN32
  char             pattern[BUILD_PATH_MAX];
  WIN32_FIND_DATAA data;
  HANDLE           find;

  if (!path_join(pattern, sizeof(pattern), path, "*")) {
    LOG_ERROR("Directory path is too long: %s", path);
    return -1;
  }

  find = FindFirstFileA(pattern, &data);

  if (find == INVALID_HANDLE_VALUE) {
    LOG_ERROR("Could not open directory %s (error %lu)", path, GetLastError());
    return -1;
  }

  do {
    if (strcmp(data.cFileName, ".") == 0 || strcmp(data.cFileName, "..") == 0) {
      continue;
    }

    if (count == BUILD_MAX_ENTRIES || strlen(data.cFileName) >= BUILD_NAME_MAX) {
      LOG_ERROR("Too many entries or an entry name is too long in %s", path);
      FindClose(find);
      return -1;
    }

    strcpy(entries[count].name, data.cFileName);
    entries[count].dir  = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0 &&
                          (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    entries[count].file = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0 &&
                          !entries[count].dir;
    count++;
  } while (FindNextFileA(find, &data));

  DWORD error = GetLastError();
  FindClose(find);

  if (error != ERROR_NO_MORE_FILES) {
    LOG_ERROR("Could not finish reading directory %s (error %lu)", path, error);
    return -1;
  }
#else
  DIR *dir = opendir(path);

  if (dir == NULL) {
    LOG_ERROR("Could not open directory %s: %s", path, strerror(errno));
    return -1;
  }

  struct dirent *entry;

  while ((entry = readdir(dir)) != NULL) {
    char        full_path[BUILD_PATH_MAX];
    struct stat st;

    if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
      continue;
    }

    if (count == BUILD_MAX_ENTRIES || strlen(entry->d_name) >= BUILD_NAME_MAX) {
      LOG_ERROR("Too many entries or an entry name is too long in %s", path);
      closedir(dir);
      return -1;
    }

    if (!path_join(full_path, sizeof(full_path), path, entry->d_name)) {
      continue;
    }

    if (lstat(full_path, &st) != 0) {
      continue;
    }

    strcpy(entries[count].name, entry->d_name);
    entries[count].dir  = S_ISDIR(st.st_mode);
    entries[count].file = S_ISREG(st.st_mode);
    count++;
  }

  closedir(dir);
#endif

  return count;
}
// end of platform-specific code

// start of business logic

typedef enum BuildLanguage {
  BUILD_C,
  BUILD_CPP
} BuildLanguage;

typedef struct BuildDirParams {
  const char        *source_dir;
  const char        *output_name;
  const char *const *flags;
} BuildDirParams;

typedef struct BuildFileParams {
  const char        *source_file;
  const char        *suffix;
  const char *const *flags;
} BuildFileParams;

typedef struct BuildChildrenParams {
  const char        *source_dir;
  const char        *suffix;
  const char *const *flags;
} BuildChildrenParams;

// NOTE: The first field takes all the arguments: in ISO C99 "..." needs at least one, so a call without options could not use it.
#define build_dir(options_, ...)      build_dir_impl((options_), (BuildDirParams){.source_dir = __VA_ARGS__})
#define build_file(options_, ...)     build_file_impl((options_), (BuildFileParams){.source_file = __VA_ARGS__})
#define build_children(options_, ...) build_children_impl((options_), (BuildChildrenParams){.source_dir = __VA_ARGS__})

typedef struct BuildSources {
  char        paths[BUILD_MAX_SOURCES][BUILD_PATH_MAX];
  const char *items[BUILD_MAX_SOURCES];
  size_t      count;
  bool        has_c;
  bool        has_cpp;
} BuildSources;

typedef struct BuildOptions {
  const char *cc;
  const char *cxx;
  const char *outdir;
  bool        debug;
  bool        dry_run;
  const char *sanitizer;
} BuildOptions;

typedef struct BuildCommand {
  char  *args[BUILD_MAX_ARGS];
  size_t count;
} BuildCommand;

typedef enum WalkAction {
  WALK_NEXT,
  WALK_SKIP,
  WALK_STOP
} WalkAction;

// NOTE: WALK_SKIP keeps walk_dir() out of a directory; WALK_STOP aborts the walk and makes it return false.
typedef WalkAction WalkFn(void *data, const char *path, const DirEntry *entry);

// NOTE: Edits one whole line in place (line ending included, BUILD_LINE_MAX bytes) and returns whether it changed.
typedef bool LineEditFn(void *data, const char *path, size_t line_no, char *line);

typedef struct Gitignore {
  char   names[BUILD_MAX_IGNORES][BUILD_NAME_MAX];
  size_t count;
} Gitignore;

typedef struct Release {
  const BuildOptions *options;
  Gitignore           ignore;
  uint16_t            version[3];
  char                old_tag[BUILD_VERSION_TAG_MAX];
  char                new_tag[BUILD_VERSION_TAG_MAX];
  bool                force;
  bool                show_output;
  size_t              updated;
} Release;

static char   built_names[BUILD_MAX_TARGETS][BUILD_NAME_MAX];
static size_t built_count;

// NOTE: Entries for compile_commands.json, collected while compile_commands_dir is set and written when the build succeeds.
static Text   compile_commands;
static size_t compile_commands_count;
static char   compile_commands_dir[BUILD_PATH_MAX];

static bool command_add(BuildCommand *command, const char *arg) {
  LOG_TRACE("command_add(%p, \"%s\")", (void *)command, LOG_STR(arg));

  if (command->count >= BUILD_MAX_ARGS - 1) {
    LOG_ERROR("Too many command arguments");
    return false;
  }

  command->args[command->count++] = (char *)arg;
  command->args[command->count]   = NULL;
  return true;
}

static bool command_add_many(BuildCommand *command, const char *const *args) {
  LOG_TRACE("command_add_many(%p, %p)", (void *)command, (void *)args);

  for (const char *const *arg = args; *arg != NULL; arg++) {
    if (!command_add(command, *arg)) {
      return false;
    }
  }

  return true;
}

static bool compiler_uses_msvc_options(const char *compiler) {
  LOG_TRACE("compiler_uses_msvc_options(\"%s\")", compiler);

  const char *name = path_basename(compiler);

  return strcmp(name, "cl") == 0 ||
         strcmp(name, "cl.exe") == 0 ||
         strcmp(name, "clang-cl") == 0 ||
         strcmp(name, "clang-cl.exe") == 0;
}

// NOTE: Windows has no thread sanitizer, MinGW gcc has no sanitizers and cl has only address.
static const char *debug_sanitizer(const char *compiler, const char *sanitizer, bool msvc) {
  LOG_TRACE("debug_sanitizer(\"%s\", \"%s\", %s)", compiler, sanitizer, msvc ? "true" : "false");

  static bool warned = false;
  const char *name   = path_basename(compiler);
  const char *flag   = NULL;

  if (strcmp(sanitizer, "none") == 0) {
    return NULL;
  }

  if (msvc) {
    flag = strcmp(sanitizer, "address") == 0 ? "/fsanitize=address" : NULL;
  } else if (strcmp(sanitizer, "address") == 0) {
    flag = "-fsanitize=address";
  } else if (strcmp(sanitizer, "thread") == 0) {
    flag = "-fsanitize=thread";
  } else if (strcmp(sanitizer, "undefined") == 0) {
    flag = "-fsanitize=undefined";
  }

#ifdef _WIN32
  bool gcc = strncmp(name, "gcc", 3) == 0 || strncmp(name, "g++", 3) == 0 || strstr(name, "-gcc") != NULL || strstr(name, "-g++") != NULL;

  if (!msvc && (gcc || strcmp(sanitizer, "thread") == 0)) {
    flag = NULL;
  }
#endif

  if (flag == NULL && !warned) {
    LOG_WARN("No %s sanitizer for %s, building without one", sanitizer, name);
    warned = true;
  }

  return flag;
}

static bool build_command_gcc_clang(BuildCommand *command, const char *compiler, BuildLanguage language, const BuildOptions *options, const char *output, const char *const sources[]) {
  LOG_TRACE("build_command_gcc_clang(%p, \"%s\", %d, %p, \"%s\", %p)", (void *)command, compiler, language, (void *)options, output, (void *)sources);

  const char *standard_flag =
    language == BUILD_CPP
      ? "-std=" BUILD_GCC_CLANG_CPP_STANDARD
      : "-std=" BUILD_GCC_CLANG_C_STANDARD;

  if (
    !command_add(command, compiler) ||
    !command_add(command, standard_flag) ||
    !command_add_many(command, build_gcc_clang_common_flags)
  ) {
    return false;
  }

  if (options->debug) {
    if (!command_add_many(command, build_gcc_clang_debug_flags)) {
      return false;
    }

    const char *sanitizer = debug_sanitizer(compiler, options->sanitizer, false);

    if (sanitizer != NULL && (!command_add(command, sanitizer) || !command_add(command, "-fno-omit-frame-pointer"))) {
      return false;
    }
  } else if (!command_add_many(command, build_gcc_clang_release_flags)) {
    return false;
  }

  return command_add_many(command, build_gcc_clang_include_flags) &&
         command_add_many(command, sources) &&
         command_add(command, "-o") &&
         command_add(command, output);
}

static bool build_command_msvc(BuildCommand *command, const char *compiler, BuildLanguage language, const BuildOptions *options, const char *output, const char *const sources[]) {
  LOG_TRACE("build_command_msvc(%p, \"%s\", %d, %p, \"%s\", %p)", (void *)command, compiler, language, (void *)options, output, (void *)sources);

  const char *standard_flag = language == BUILD_CPP ? "/std:c++14" : "/std:c11";

  const char *const *optimization_flags =
    options->debug
      ? build_msvc_debug_flags
      : build_msvc_release_flags;

  const char *sanitizer = options->debug ? debug_sanitizer(compiler, options->sanitizer, true) : NULL;

  return command_add(command, compiler) &&
         command_add(command, standard_flag) &&
         command_add_many(command, build_msvc_common_flags) &&
         command_add_many(command, optimization_flags) &&
         (sanitizer == NULL || command_add(command, sanitizer)) &&
         command_add_many(command, build_msvc_include_flags) &&
         command_add_many(command, sources) &&
         command_add(command, "/Fe:") &&
         command_add(command, output);
}

static bool build_command(BuildCommand *command, const char *compiler, BuildLanguage language, const BuildOptions *options, const char *output, const char *const sources[]) {
  LOG_TRACE("build_command(%p, \"%s\", %d, %p, \"%s\", %p)", (void *)command, compiler, language, (void *)options, output, (void *)sources);

  if (compiler_uses_msvc_options(compiler)) {
    return build_command_msvc(command, compiler, language, options, output, sources);
  }

  return build_command_gcc_clang(command, compiler, language, options, output, sources);
}

static void format_command(Text *text, char *const argv[]) {
  LOG_TRACE("format_command(%p, %p)", (void *)text, (void *)argv);

  for (size_t i = 0; argv[i] != NULL; i++) {
    text_printf(text, "%s", i > 0 ? " " : "");
    quote_arg(text, argv[i]);
  }
}

static int run_command(char *const argv[], bool dry_run) {
  LOG_TRACE("run_command(%p, %s)", (void *)argv, dry_run ? "true" : "false");

  Text text   = {0};
  int  status = 0;

  format_command(&text, argv);
  LOG_INFO("+ %s", text.data);

  if (!dry_run) {
    status = process_run(argv);
    LOG_DEBUG("%s exited with status %d", argv[0], status);
  }

  if (status != 0) {
    LOG_ERROR("Command failed (%d): %s", status, text.data);
  }

  free(text.data);
  return status;
}

static bool save_file(const char *path, const char *data, size_t size) {
  LOG_TRACE("save_file(\"%s\", %p, %zu)", path, (void *)data, size);

  FILE *file = fopen(path, "wb");
  bool  ok   = file != NULL && fwrite(data, 1, size, file) == size;

  if (file != NULL && fclose(file) != 0) {
    ok = false;
  }

  if (!ok) {
    LOG_ERROR("Could not write %s: %s", path, strerror(errno));
  }

  return ok;
}

// NOTE: No TRACE here: called for every argument.
static void json_write_string(Text *json, const char *text) {
  text_printf(json, "\"");

  for (const char *p = text; *p != '\0'; p++) {
    unsigned char c = (unsigned char)*p;

    if (c == '"' || c == '\\') {
      text_printf(json, "\\%c", c);
    } else if (c < 0x20) {
      text_printf(json, "\\u%04x", c);
    } else {
      text_printf(json, "%c", c);
    }
  }

  text_printf(json, "\"");
}

static bool compile_commands_open(void) {
  LOG_TRACE("compile_commands_open()");

  compile_commands.len   = 0;
  compile_commands_count = 0;

  if (getcwd(compile_commands_dir, sizeof(compile_commands_dir)) == NULL) {
    LOG_ERROR("Could not get the current directory: %s", strerror(errno));
    compile_commands_dir[0] = '\0';
    return false;
  }

  text_printf(&compile_commands, "[");
  return true;
}

// NOTE: One entry per source file: the command of its target without the other sources, since tools expect one input.
static void compile_commands_add(char *const argv[], const char *const sources[], const char *output) {
  LOG_TRACE("compile_commands_add(%p, %p, \"%s\")", (void *)argv, (void *)sources, output);

  if (compile_commands_dir[0] == '\0') {
    return;
  }

  for (size_t i = 0; sources[i] != NULL; i++) {
    text_printf(&compile_commands, "%s\n  {\n    \"directory\": ", compile_commands_count++ == 0 ? "" : ",");
    json_write_string(&compile_commands, compile_commands_dir);
    text_printf(&compile_commands, ",\n    \"file\": ");
    json_write_string(&compile_commands, sources[i]);
    text_printf(&compile_commands, ",\n    \"output\": ");
    json_write_string(&compile_commands, output);
    text_printf(&compile_commands, ",\n    \"arguments\": [");

    for (size_t j = 0, written = 0; argv[j] != NULL; j++) {
      bool other_source = false;

      for (size_t k = 0; sources[k] != NULL && !other_source; k++) {
        other_source = k != i && strcmp(argv[j], sources[k]) == 0;
      }

      if (other_source) {
        continue;
      }

      text_printf(&compile_commands, "%s", written++ > 0 ? ", " : "");
      json_write_string(&compile_commands, argv[j]);
    }

    text_printf(&compile_commands, "]\n  }");
  }
}

static bool compile_commands_write(const BuildOptions *options) {
  LOG_TRACE("compile_commands_write(%p)", (void *)options);

  if (compile_commands_dir[0] == '\0') {
    return true;
  }

  compile_commands_dir[0] = '\0';

  if (options->dry_run) {
    LOG_VERBOSE("Would write %s", BUILD_COMPILE_COMMANDS);
    return true;
  }

  text_printf(&compile_commands, "\n]\n");

  if (!save_file(BUILD_COMPILE_COMMANDS, compile_commands.data, compile_commands.len)) {
    return false;
  }

  LOG_VERBOSE("Wrote %s (%zu entr%s)", BUILD_COMPILE_COMMANDS, compile_commands_count, compile_commands_count == 1 ? "y" : "ies");
  return true;
}

static bool ensure_dir(const BuildOptions *options, const char *path) {
  LOG_TRACE("ensure_dir(%p, \"%s\")", (void *)options, path);

  if (is_fs(path, FS_DIR)) {
    return true;
  }

  if (is_fs(path, FS_EXISTS)) {
    LOG_ERROR("Path exists but is not a directory: %s", path);
    return false;
  }

  if (options->dry_run) {
    LOG_INFO("Would create directory: %s", path);
    return true;
  }

  if (make_dir(path) != 0 && !is_fs(path, FS_DIR)) {
    LOG_ERROR("Could not create directory %s: %s", path, strerror(errno));
    return false;
  }

  LOG_INFO("Created directory: %s", path);
  return true;
}

static bool register_target(const char *name) {
  LOG_TRACE("register_target(\"%s\")", name);

  for (size_t i = 0; i < built_count; i++) {
    if (strcmp(built_names[i], name) == 0) {
      LOG_ERROR("Duplicate target name '%s'", name);
      return false;
    }
  }

  if (built_count >= BUILD_MAX_TARGETS || strlen(name) >= BUILD_NAME_MAX) {
    LOG_ERROR("Too many targets or target name is too long: %s", name);
    return false;
  }

  strcpy(built_names[built_count], name);
  built_count++;
  LOG_DEBUG("Registered target %s", name);
  return true;
}

static int read_flags(const char *path, char *storage, size_t cap, char **flags) {
  LOG_TRACE("read_flags(\"%s\", %p, %zu, %p)", path, (void *)storage, cap, (void *)flags);

  FILE *file = fopen(path, "rb");

  if (file == NULL) {
    if (errno == ENOENT) {
      LOG_DEBUG("No flags file %s", path);
      return 0;
    }

    LOG_ERROR("Could not open flags file %s: %s", path, strerror(errno));
    return -1;
  }

  size_t len = fread(storage, 1, cap - 1, file);

  if (ferror(file) || (len == cap - 1 && fgetc(file) != EOF)) {
    LOG_ERROR("Could not read flags file or it is too large: %s", path);
    fclose(file);
    return -1;
  }

  fclose(file);
  storage[len] = '\0';

  int   count = 0;
  char *token = strtok(storage, " \t\r\n");

  while (token != NULL) {
    if (count == BUILD_MAX_FLAGS) {
      LOG_ERROR("Too many flags in %s", path);
      return -1;
    }

    flags[count++] = token;
    token          = strtok(NULL, " \t\r\n");
  }

  LOG_VERBOSE("Read %d flag(s) from %s", count, path);
  return count;
}

static bool compile_sources(const BuildOptions *options, const char *output_name, BuildLanguage language, const char *const sources[], const char *const flags[], const char *flags_file) {
  LOG_TRACE("compile_sources(%p, \"%s\", %d, %p, %p, \"%s\")", (void *)options, output_name, language, (void *)sources, (void *)flags, LOG_STR(flags_file));

  if (!register_target(output_name)) {
    return false;
  }

  LOG_VERBOSE("Building %s (%s)", output_name, language == BUILD_CPP ? "C++" : "C");

  char output[BUILD_PATH_MAX];

  if (!path_join(output, sizeof(output), options->outdir, output_name)) {
    LOG_ERROR("Output path is too long for target %s", output_name);
    return false;
  }

  char  flags_storage[BUILD_PATH_MAX];
  char *file_flags[BUILD_MAX_FLAGS];
  int   file_flag_count = 0;

  if (flags_file != NULL) {
    file_flag_count = read_flags(flags_file, flags_storage, sizeof(flags_storage), file_flags);

    if (file_flag_count < 0) {
      return false;
    }
  }

  const char  *compiler = language == BUILD_CPP ? options->cxx : options->cc;
  BuildCommand command  = {0};

  if (!build_command(&command, compiler, language, options, output, sources)) {
    return false;
  }

  if (flags != NULL && !command_add_many(&command, flags)) {
    return false;
  }

  for (int i = 0; i < file_flag_count; i++) {
    if (!command_add(&command, file_flags[i])) {
      return false;
    }
  }

  compile_commands_add(command.args, sources, output);
  return run_command(command.args, options->dry_run) == 0;
}

static bool source_language(const char *name, BuildLanguage *language) {
  LOG_TRACE("source_language(\"%s\", %p)", name, (void *)language);

  const char *extension = strrchr(name, '.');

  if (extension == NULL) {
    return false;
  }

  if (strcmp(extension, ".c") == 0) {
    *language = BUILD_C;
    return true;
  }

  if (strcmp(extension, ".cpp") == 0 || strcmp(extension, ".cc") == 0 || strcmp(extension, ".cxx") == 0) {
    *language = BUILD_CPP;
    return true;
  }

  return false;
}

static int compare_dir_entries(const void *left, const void *right) {
  const DirEntry *a = left;
  const DirEntry *b = right;

  return strcmp(a->name, b->name);
}

/* Generic building blocks for custom steps and commands. */

static bool is_digit(char c) {
  return c >= '0' && c <= '9';
}

static bool is_word_char(char c) {
  return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool is_blank(const char *text) {
  return text[strspn(text, " \t\r\n")] == '\0';
}

static bool starts_with(const char *text, const char *prefix) {
  return strncmp(text, prefix, strlen(prefix)) == 0;
}

// NOTE: Compares a line read by fgets() with `text`, ignoring trailing whitespace and the line ending.
static bool line_is(const char *line, const char *text) {
  size_t len = strlen(text);
  return strncmp(line, text, len) == 0 && is_blank(line + len);
}

// NOTE: fgets() hands lines longer than its buffer over in pieces; this tells whether `line` ends one.
static bool line_complete(FILE *file, const char *line) {
  size_t len = strlen(line);
  return (len > 0 && line[len - 1] == '\n') || feof(file);
}

static bool walk_dir(const char *dir, WalkFn *visit, void *data) {
  LOG_TRACE("walk_dir(\"%s\", <visit>, %p)", dir, data);

  DirEntry  entries[BUILD_MAX_ENTRIES];
  ptrdiff_t listed = list_dir(dir, entries);

  if (listed < 0) {
    return false;
  }

  size_t count = (size_t)listed;

  LOG_DEBUG("Walking %s (%zu entries)", dir, count);
  qsort(entries, count, sizeof(entries[0]), compare_dir_entries);

  for (size_t i = 0; i < count; i++) {
    char path[BUILD_PATH_MAX];

    if (!path_join(path, sizeof(path), dir, entries[i].name)) {
      LOG_ERROR("Path is too long: %s/%s", dir, entries[i].name);
      return false;
    }

    WalkAction action = visit(data, path, &entries[i]);

    if (action == WALK_STOP) {
      return false;
    }

    if (action == WALK_NEXT && entries[i].dir && !walk_dir(path, visit, data)) {
      return false;
    }
  }

  return true;
}

static void gitignore_add(Gitignore *ignore, char *line) {
  LOG_TRACE("gitignore_add(%p, %p)", (void *)ignore, (void *)line);

  size_t len = strcspn(line, "\r\n");

  while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t')) {
    len--;
  }

  line[len] = '\0';

  if (len == 0 || line[0] == '#' || line[0] == '!') {
    return;
  }

  char *name = line;

  if (starts_with(name, "**/")) {
    name += 3;
  } else if (name[0] == '/') {
    name += 1;
  }

  // NOTE: Stripping trailing '/' and '*' turns "dir/", "dir/*", "dir/**" and "dir/**/*" into "dir".
  len = strlen(name);

  while (len > 0 && (name[len - 1] == '/' || name[len - 1] == '*')) {
    len--;
  }

  name[len] = '\0';

  if (len == 0 || len >= BUILD_NAME_MAX || strpbrk(name, "/*?[") != NULL) {
    LOG_DEBUG("Skipping .gitignore pattern '%s': only plain names are supported", line);
    return;
  }

  if (ignore->count == BUILD_MAX_IGNORES) {
    LOG_WARN("Too many .gitignore entries, ignoring '%s'", name);
    return;
  }

  strcpy(ignore->names[ignore->count], name);
  ignore->count++;
  LOG_DEBUG("Ignoring '%s'", name);
}

// NOTE: Keeps only plain-name entries; patterns with a path or a glob in the middle are dropped. A missing file is fine.
static bool gitignore_load(Gitignore *ignore, const char *path) {
  LOG_TRACE("gitignore_load(%p, \"%s\")", (void *)ignore, path);

  FILE *file = fopen(path, "rb");
  char  line[BUILD_LINE_MAX];

  ignore->count = 0;

  if (file == NULL) {
    if (errno == ENOENT) {
      LOG_DEBUG("No %s", path);
      return true;
    }

    LOG_ERROR("Could not open %s: %s", path, strerror(errno));
    return false;
  }

  while (fgets(line, sizeof(line), file) != NULL) {
    gitignore_add(ignore, line);
  }

  fclose(file);
  LOG_VERBOSE("Loaded %zu entries from %s", ignore->count, path);
  return true;
}

static bool gitignore_matches(const Gitignore *ignore, const char *name) {
  LOG_TRACE("gitignore_matches(%p, \"%s\")", (void *)ignore, name);

  for (size_t i = 0; i < ignore->count; i++) {
    if (strcmp(name, ignore->names[i]) == 0) {
      return true;
    }
  }

  return false;
}

static bool is_text_file(const char *path) {
  LOG_TRACE("is_text_file(\"%s\")", path);

  FILE *file = fopen(path, "rb");

  if (file == NULL) {
    LOG_WARN("Could not open %s: %s", path, strerror(errno));
    return false;
  }

  char chunk[BUILD_LINE_MAX];
  bool text = true;

  for (size_t n = fread(chunk, 1, sizeof(chunk), file); n > 0 && text; n = fread(chunk, 1, sizeof(chunk), file)) {
    text = memchr(chunk, '\0', n) == NULL;
  }

  fclose(file);

  if (!text) {
    LOG_DEBUG("%s has NUL bytes, treating it as binary", path);
  }

  return text;
}

// NOTE: Lines longer than BUILD_LINE_MAX are copied untouched. The file is rewritten in place only when something changed.
static bool edit_file_lines(const BuildOptions *options, const char *path, LineEditFn *edit, void *data, bool *changed) {
  LOG_TRACE("edit_file_lines(%p, \"%s\", <edit>, %p, %p)", (void *)options, path, data, (void *)changed);

  FILE *in = fopen(path, "rb");

  if (in == NULL) {
    LOG_ERROR("Could not open %s: %s", path, strerror(errno));
    return false;
  }

  Text   out = {0};
  char   line[BUILD_LINE_MAX];
  size_t line_no = 0;
  bool   whole   = true;

  *changed = false;

  while (fgets(line, sizeof(line), in) != NULL) {
    bool starts = whole;

    whole = line_complete(in, line);

    if (starts) {
      line_no++;
    }

    if (starts && whole && edit(data, path, line_no, line)) {
      *changed = true;
    }

    text_printf(&out, "%s", line);
  }

  bool ok = !ferror(in);

  fclose(in);

  if (ok && *changed && options->dry_run) {
    LOG_INFO("Would update %s", path);
  }

  if (ok && *changed && !options->dry_run) {
    ok = save_file(path, out.data, out.len);
    LOG_VERBOSE("Updated %s", path);
  }

  free(out.data);
  return ok;
}

// NOTE: Accepts "X.Y.Z" or "vX.Y.Z" followed only by whitespace.
static bool version_parse(const char *text, uint16_t version[3]) {
  LOG_TRACE("version_parse(%p, %p)", (void *)text, (void *)version);

  uint16_t    parsed[3];
  const char *p = text[0] == 'v' ? text + 1 : text;

  for (size_t i = 0; i < 3; i++) {
    const char *start = p;
    uint32_t    value = 0;

    for (; is_digit(*p) && value <= UINT16_MAX; p++) {
      value = value * 10 + (*p - '0');
    }

    if (p == start || value > UINT16_MAX) {
      return false;
    }

    parsed[i] = (uint16_t)value;

    if (i < 2 && *p++ != '.') {
      return false;
    }
  }

  if (!is_blank(p)) {
    return false;
  }

  memcpy(version, parsed, sizeof(parsed));
  return true;
}

static void version_format(char *out, const uint16_t version[3]) {
  LOG_TRACE("version_format(%p, %u.%u.%u)", (void *)out, version[0], version[1], version[2]);

  snprintf(out, BUILD_VERSION_TAG_MAX, "v%u.%u.%u", version[0], version[1], version[2]);
}

// NOTE: Finds the first '## vX.Y.Z' heading; `version` is left untouched when there is none.
static bool changelog_version(const char *path, uint16_t version[3]) {
  LOG_TRACE("changelog_version(\"%s\", %p)", path, (void *)version);

  FILE *file = fopen(path, "rb");

  if (file == NULL) {
    return false;
  }

  char line[BUILD_LINE_MAX];
  bool whole = true;
  bool found = false;

  while (!found && fgets(line, sizeof(line), file) != NULL) {
    bool starts = whole;

    whole = line_complete(file, line);
    found = starts && whole && starts_with(line, "## v") && version_parse(line + 3, version);
  }

  fclose(file);

  if (found) {
    LOG_DEBUG("First version heading in %s is v%u.%u.%u", path, version[0], version[1], version[2]);
  }

  return found;
}

// NOTE: -l and --color when they are not the defaults. build.c and strum take the same ones.
static bool command_add_log_flags(BuildCommand *command) {
  LOG_TRACE("command_add_log_flags(%p)", (void *)command);

  if (build_log_min_level != BUILD_LOG_INFO && (!command_add(command, "-l") || !command_add(command, build_log_levels[build_log_min_level].name))) {
    return false;
  }

  return build_log_color == BUILD_COLOR_AUTO || (command_add(command, "--color") && command_add(command, build_color_names[build_log_color]));
}

// NOTE: Adds "./build" with the compiler, outdir, debug, log level, color and sanitizer options; --dry-run is up to run_command().
static bool command_add_self(BuildCommand *command, const BuildOptions *options) {
  LOG_TRACE("command_add_self(%p, %p)", (void *)command, (void *)options);

  if (
    !command_add(command, BUILD_SELF_BINARY) ||
    !command_add(command, "-c") ||
    !command_add(command, options->cc) ||
    !command_add(command, "-x") ||
    !command_add(command, options->cxx) ||
    !command_add(command, "-o") ||
    !command_add(command, options->outdir)
  ) {
    return false;
  }

  if (options->debug && !command_add(command, "-d")) {
    return false;
  }

  if (!command_add_log_flags(command)) {
    return false;
  }

  if (options->debug && strcmp(options->sanitizer, "address") != 0 && (!command_add(command, "--sanitizer") || !command_add(command, options->sanitizer))) {
    return false;
  }

  return true;
}

/* Basic building blocks for custom build functions. */
bool build_sources_add_file(BuildSources *sources, const char *source_file) {
  LOG_TRACE("build_sources_add_file(%p, \"%s\")", (void *)sources, source_file);

  BuildLanguage language;

  if (!is_fs(source_file, FS_FILE) || !source_language(source_file, &language)) {
    LOG_ERROR("Not a supported source file: %s", source_file);
    return false;
  }

  if (sources->count >= BUILD_MAX_SOURCES - 1 || strlen(source_file) >= BUILD_PATH_MAX) {
    LOG_ERROR("Too many source files or source path is too long: %s", source_file);
    return false;
  }

  strcpy(sources->paths[sources->count], source_file);
  sources->items[sources->count] = sources->paths[sources->count];
  sources->count++;
  sources->items[sources->count] = NULL;
  sources->has_c                 = sources->has_c || language == BUILD_C;
  sources->has_cpp               = sources->has_cpp || language == BUILD_CPP;
  LOG_DEBUG("Found source %s", source_file);
  return true;
}

static WalkAction build_sources_visit(void *data, const char *path, const DirEntry *entry) {
  LOG_TRACE("build_sources_visit(%p, \"%s\", %p)", data, path, (void *)entry);

  BuildLanguage language;

  if (entry->file && source_language(entry->name, &language) && !build_sources_add_file(data, path)) {
    return WALK_STOP;
  }

  return WALK_NEXT;
}

bool build_sources_add_dir(BuildSources *sources, const char *source_dir) {
  LOG_TRACE("build_sources_add_dir(%p, \"%s\")", (void *)sources, source_dir);

  return walk_dir(source_dir, build_sources_visit, sources);
}
bool build_target(const BuildOptions *options, const char *output_name, const BuildSources *sources, const char *const flags[], const char *flags_file) {
  LOG_TRACE("build_target(%p, \"%s\", %p, %p, \"%s\")", (void *)options, output_name, (void *)sources, (void *)flags, LOG_STR(flags_file));

  if (sources == NULL || sources->count == 0) {
    LOG_ERROR("No source files for target %s", output_name);
    return false;
  }

  if (sources->has_c && sources->has_cpp) {
    LOG_ERROR("Mixed C and C++ sources in %s; split them into separate targets", output_name);
    return false;
  }

  return compile_sources(options, output_name, sources->has_cpp ? BUILD_CPP : BUILD_C, sources->items, flags, flags_file);
}

static bool strip_extension(char *out, size_t cap, const char *name) {
  LOG_TRACE("strip_extension(%p, %zu, \"%s\")", (void *)out, cap, name);

  const char *dot = strrchr(name, '.');

  if (dot == NULL || dot == name) {
    return false;
  }

  size_t len = (size_t)(dot - name);

  if (len >= cap) {
    return false;
  }

  memcpy(out, name, len);
  out[len] = '\0';
  return true;
}

static bool make_output_name(char *out, size_t cap, const char *name, const char *suffix) {
  LOG_TRACE("make_output_name(%p, %zu, \"%s\", \"%s\")", (void *)out, cap, name, LOG_STR(suffix));

  int n = snprintf(out, cap, "%s%s", name, suffix == NULL ? EXE_SUFFIX : suffix);
  return n >= 0 && (size_t)n < cap;
}

static bool make_source_flags_file(char *out, size_t cap, const char *source_file) {
  LOG_TRACE("make_source_flags_file(%p, %zu, \"%s\")", (void *)out, cap, source_file);

  const char *dot = strrchr(source_file, '.');

  if (dot == NULL) {
    return false;
  }

  int n = snprintf(out, cap, "%.*s.flags", (int)(dot - source_file), source_file);
  return n >= 0 && (size_t)n < cap;
}

static const char *project_folder(char cwd[BUILD_PATH_MAX]) {
  LOG_TRACE("project_folder(%p)", (void *)cwd);

  if (getcwd(cwd, BUILD_PATH_MAX) == NULL) {
    LOG_ERROR("Could not get the current directory: %s", strerror(errno));
    return NULL;
  }

  const char *name = path_basename(cwd);

  if (*name == '\0') {
    LOG_ERROR("Could not get the project name from %s", cwd);
    return NULL;
  }

  if (strlen(name) >= BUILD_NAME_MAX) {
    LOG_ERROR("Project folder name is too long: %s", name);
    return NULL;
  }

  return name;
}

bool build_dir_impl(const BuildOptions *options, const BuildDirParams params) {
  LOG_TRACE("build_dir_impl(%p, {\"%s\", \"%s\", %p})", (void *)options, params.source_dir, LOG_STR(params.output_name), (void *)params.flags);

  if (!is_fs(params.source_dir, FS_DIR)) {
    LOG_ERROR("Source directory does not exist: %s", params.source_dir);
    return false;
  }

  BuildSources sources = {0};

  if (!build_sources_add_dir(&sources, params.source_dir)) {
    return false;
  }

  if (sources.count == 0) {
    LOG_ERROR("No source files found under %s", params.source_dir);
    return false;
  }

  char        cwd[BUILD_PATH_MAX];
  const char *name = params.output_name != NULL ? params.output_name : project_folder(cwd);

  if (name == NULL) {
    return false;
  }

  char output_name[BUILD_NAME_MAX];
  char flags_file[BUILD_PATH_MAX];

  // NOTE: Only an explicit output name can override EXE_SUFFIX. Project folders can have dots in them.
  if (!make_output_name(output_name, sizeof(output_name), name, params.output_name != NULL && strchr(name, '.') != NULL ? "" : NULL)) {
    LOG_ERROR("Output name is too long: %s", name);
    return false;
  }

  if (!path_join(flags_file, sizeof(flags_file), params.source_dir, "build.flags")) {
    LOG_ERROR("Flags path is too long in %s", params.source_dir);
    return false;
  }

  return build_target(options, output_name, &sources, params.flags, flags_file);
}

bool build_file_impl(const BuildOptions *options, const BuildFileParams params) {
  LOG_TRACE("build_file_impl(%p, {\"%s\", \"%s\", %p})", (void *)options, params.source_file, LOG_STR(params.suffix), (void *)params.flags);

  BuildSources sources = {0};

  if (!build_sources_add_file(&sources, params.source_file)) {
    return false;
  }

  const char *basename = path_basename(params.source_file);
  char        name[BUILD_NAME_MAX];
  char        output_name[BUILD_NAME_MAX];
  char        flags_file[BUILD_PATH_MAX];

  if (!strip_extension(name, sizeof(name), basename)) {
    LOG_ERROR("Could not derive target name from %s", params.source_file);
    return false;
  }

  if (!make_output_name(output_name, sizeof(output_name), name, params.suffix) || !make_source_flags_file(flags_file, sizeof(flags_file), params.source_file)) {
    LOG_ERROR("Output or flags path is too long for %s", params.source_file);
    return false;
  }

  return build_target(options, output_name, &sources, params.flags, flags_file);
}

bool build_children_impl(const BuildOptions *options, const BuildChildrenParams params) {
  LOG_TRACE("build_children_impl(%p, {\"%s\", \"%s\", %p})", (void *)options, params.source_dir, LOG_STR(params.suffix), (void *)params.flags);

  if (!is_fs(params.source_dir, FS_DIR)) {
    return true;
  }

  DirEntry entries[BUILD_MAX_ENTRIES];
  int      count = list_dir(params.source_dir, entries);

  if (count < 0) {
    return false;
  }

  qsort(entries, (size_t)count, sizeof(entries[0]), compare_dir_entries);

  bool ok = true;

  for (int i = 0; i < count; i++) {
    char path[BUILD_PATH_MAX];

    if (!entries[i].file && !entries[i].dir) {
      continue;
    }

    if (!path_join(path, sizeof(path), params.source_dir, entries[i].name)) {
      LOG_ERROR("Path is too long: %s/%s", params.source_dir, entries[i].name);
      ok = false;
      continue;
    }

    if (entries[i].dir) {
      BuildSources sources = {0};

      if (!build_sources_add_dir(&sources, path)) {
        ok = false;
        continue;
      }

      if (sources.count == 0) {
        continue;
      }

      char output_name[BUILD_NAME_MAX];
      char flags_file[BUILD_PATH_MAX];

      if (!make_output_name(output_name, sizeof(output_name), entries[i].name, params.suffix) || !path_join(flags_file, sizeof(flags_file), path, "build.flags")) {
        LOG_ERROR("Output or flags path is too long for %s", path);
        ok = false;
        continue;
      }

      if (!build_target(options, output_name, &sources, params.flags, flags_file)) {
        ok = false;
      }
    } else {
      BuildLanguage language;

      if (!source_language(entries[i].name, &language)) {
        LOG_DEBUG("Skipping %s: not a source file", path);
        continue;
      }

      if (!build_file_impl(options, (BuildFileParams){.source_file = path, .suffix = params.suffix, .flags = params.flags})) {
        ok = false;
      }
    }
  }

  return ok;
}

static bool run_tests(const BuildOptions *options, OptlyCommand *tests_command) {
  LOG_TRACE("run_tests(%p, %p)", (void *)options, (void *)tests_command);

  const char      *runner  = optly_flag_value_string(tests_command, "tspec-runner");
  OptlyPositional *args    = optly_get_positional(tests_command, "args");
  BuildCommand     command = {0};

  if (!command_add(&command, runner) || !command_add_log_flags(&command)) {
    return false;
  }

  if (args != NULL && args->count > 0) {
    for (size_t i = 0; i < args->count; i++) {
      if (!command_add(&command, args->values[i])) {
        return false;
      }
    }
  } else if (!is_fs("tests", FS_DIR)) {
    LOG_WARN("No tests/ directory, nothing to test");
    return true;
  } else if (!command_add(&command, "tests")) {
    return false;
  }

  LOG_VERBOSE("Running tests with %s", runner);

  return run_command(command.args, options->dry_run) == 0;
}

static bool write_file(const BuildOptions *options, const char *filename, const char *text) {
  LOG_TRACE("write_file(%p, \"%s\", %p)", (void *)options, filename, (void *)text);

  if (is_fs(filename, FS_FILE)) {
    LOG_INFO("Skipping existing file: %s", filename);
    return true;
  }

  if (options->dry_run) {
    LOG_INFO("Would create file: %s", filename);
    return true;
  }

  if (!save_file(filename, text, strlen(text))) {
    return false;
  }

  LOG_INFO("Created %s", filename);
  return true;
}

// Markdown headings outside fenced code blocks. Only the list under
// "## Table of Contents" belongs to us. Leave the rest of the README alone.
static void readme_toc(Text *out, const char *readme) {
  LOG_TRACE("readme_toc(%p, %p)", (void *)out, (void *)readme);

  const char *eol   = strstr(readme, "\r\n") ? "\r\n" : "\n";
  const char *start = NULL;
  const char *end   = NULL;
  Text        list  = {0};
  size_t      skip  = 0;
  char        fence = 0;
  size_t      ticks = 0;

  for (const char *line = readme; *line;) {
    const char *p = line;
    size_t      n = strcspn(line, "\n");

    line += n + (line[n] == '\n');

    size_t indent = strspn(p, " ");

    if (indent > 3) {
      continue;
    }

    p += indent;

    if (*p == '`' || *p == '~') {
      size_t      count = strspn(p, *p == '`' ? "`" : "~");
      const char *tail  = p + count + strspn(p + count, " \t\r");

      if (!fence && count >= 3) {
        fence = *p;
        ticks = count;
      } else if (*p == fence && count >= ticks && (*tail == '\n' || !*tail)) {
        fence = 0;
      }

      continue;
    }

    if (fence || !starts_with(p, "##")) {
      continue;
    }

    size_t level = strspn(p, "#");

    if (level > 6 || (p[level] != ' ' && p[level] != '\t')) {
      continue;
    }

    const char *title = p + level + strspn(p + level, " \t");
    size_t      len   = strcspn(title, "\r\n");

    while (len && (title[len - 1] == ' ' || title[len - 1] == '\t')) {
      len--;
    }

    if (level == 2 && len == strlen("Table of Contents") && starts_with(title, "Table of Contents")) {
      start = p - indent;
      end   = line + strspn(line, "\r\n");
      skip  = list.len; // Earlier headings still count for duplicate anchors.

      while (starts_with(end + strspn(end, " "), "- [")) {
        const char *next = end + strcspn(end, "\r\n");
        const char *link = strstr(end, "](#");

        if (!link || link >= next || next[-1] != ')') {
          break;
        }

        end = next + (*next == '\r');
        end += *end == '\n';
      }

      end += strspn(end, "\r\n");
      continue;
    }

    if (!len || len >= BUILD_LINE_MAX) {
      continue;
    }

    if (!start) {
      start = end = p - indent;
    }

    // Match a whole fragment so "foo-bar" doesn't count as a duplicate of "foo".
    char   anchor[BUILD_LINE_MAX + 32] = "](#";
    size_t pos                         = 3;

    for (size_t i = 0; i < len; i++) {
      char c = title[i];

      if (c == ' ') {
        anchor[pos++] = '-';
      } else if (is_word_char(c) || c == '-' || (unsigned char)c >= 128) {
        anchor[pos++] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
      }
    }

    strcpy(anchor + pos, ")");

    for (size_t i = 1; list.len && strstr(list.data, anchor); i++) {
      snprintf(anchor + pos, sizeof(anchor) - pos, "-%zu)", i);
    }

    text_printf(&list, "%*s- [%.*s%s%s", (int)(level - 2) * 2, "", (int)len, title, anchor, eol);
  }

  if (start) {
    text_printf(out, "%.*s## Table of Contents%s%s", (int)(start - readme), readme, eol, eol);

    if (list.len > skip) {
      text_printf(out, "%s%s", list.data + skip, eol);
    }

    text_printf(out, "%s", end);
  } else {
    text_printf(out, "%s", readme);
  }

  free(list.data);
}

static bool write_readme(const BuildOptions *options, const char *readme) {
  LOG_TRACE("write_readme(%p, %p)", (void *)options, (void *)readme);

  Text doc = {0};
  readme_toc(&doc, readme);

  bool ok = write_file(options, "README.md", doc.data);
  free(doc.data);
  return ok;
}

static bool update_toc(const BuildOptions *options) {
  LOG_TRACE("update_toc(%p)", (void *)options);

  FILE *file = fopen("README.md", "rb");

  if (!file) {
    LOG_ERROR("Could not open README.md: %s", strerror(errno));
    return false;
  }

  Text in = {0}, out = {0};
  char buf[BUILD_LINE_MAX];

  for (size_t n = fread(buf, 1, sizeof(buf), file); n; n = fread(buf, 1, sizeof(buf), file)) {
    if (memchr(buf, 0, n)) {
      LOG_ERROR("README.md contains NUL bytes");
      fclose(file);
      free(in.data);
      return false;
    }

    text_printf(&in, "%.*s", (int)n, buf);
  }

  bool ok = !ferror(file);
  fclose(file);

  if (!ok) {
    LOG_ERROR("Could not read README.md");
  } else if (in.len) {
    readme_toc(&out, in.data);

    if (strcmp(in.data, out.data) == 0) {
      LOG_INFO("README.md is up to date");
    } else if (options->dry_run) {
      LOG_INFO("Would update README.md");
    } else {
      ok = save_file("README.md", out.data, out.len);

      if (ok) {
        LOG_INFO("Updated README.md");
      }
    }
  }

  free(in.data);
  free(out.data);
  return ok;
}

static bool bootstrap(const BuildOptions *options, const char *proj_name, const char *github, bool is_stb) {
  LOG_TRACE("bootstrap(%p, \"%s\", \"%s\", %s)", (void *)options, LOG_STR(proj_name), LOG_STR(github), is_stb ? "true" : "false");

  char        cwd[BUILD_PATH_MAX];
  const char *folder = project_folder(cwd);

  if (folder == NULL) {
    return false;
  }

  if (proj_name == NULL) {
    proj_name = folder;
    LOG_INFO("Project name is '%s' (the folder name), pass --name <name> if that is wrong", proj_name);
  }

  static const char license[] =
    "------------------------------------------------------------------------------\n"
    "This software is available under 2 licenses -- choose whichever you prefer.\n"
    "------------------------------------------------------------------------------\n"
    "ALTERNATIVE A - MIT License\n"
    "Copyright (c) %s %s\n"
    "Permission is hereby granted, free of charge, to any person obtaining a copy of\n"
    "this software and associated documentation files (the \"Software\"), to deal in\n"
    "the Software without restriction, including without limitation the rights to\n"
    "use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies\n"
    "of the Software, and to permit persons to whom the Software is furnished to do\n"
    "so, subject to the following conditions:\n"
    "The above copyright notice and this permission notice shall be included in all\n"
    "copies or substantial portions of the Software.\n"
    "THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR\n"
    "IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,\n"
    "FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE\n"
    "AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER\n"
    "LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,\n"
    "OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE\n"
    "SOFTWARE.\n"
    "------------------------------------------------------------------------------\n"
    "ALTERNATIVE B - Public Domain (www.unlicense.org)\n"
    "This is free and unencumbered software released into the public domain.\n"
    "Anyone is free to copy, modify, publish, use, compile, sell, or distribute this\n"
    "software, either in source code form or as a compiled binary, for any purpose,\n"
    "commercial or non-commercial, and by any means.\n"
    "In jurisdictions that recognize copyright laws, the author or authors of this\n"
    "software dedicate any and all copyright interest in the software to the public\n"
    "domain. We make this dedication for the benefit of the public at large and to\n"
    "the detriment of our heirs and successors. We intend this dedication to be an\n"
    "overt act of relinquishment in perpetuity of all present and future rights to\n"
    "this software under copyright law.\n"
    "THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR\n"
    "IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,\n"
    "FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE\n"
    "AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN\n"
    "ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION\n"
    "WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.\n"
    "------------------------------------------------------------------------------\n";

  static const char readme[] =
    "# %s\n"
    "\n"
    "[![CI](https://github.com/%s/%s/actions/workflows/ci.yml/badge.svg)](https://github.com/%s/%s/actions/workflows/ci.yml) "
    "[![CD](https://github.com/%s/%s/actions/workflows/cd.yml/badge.svg)](https://github.com/%s/%s/actions/workflows/cd.yml)\n"
    "\n"
    "%s"
    "## Building\n"
    "\n"
    "Compile [build.c](https://github.com/Strongleong/build.c) once. Run `./build` after that.\n"
    "\n"
    "```console\n"
    "cc -o build build.c\n"
    "./build\n"
    "./out/%s\n"
    "```\n"
    "\n"
    "## Tests\n"
    "\n"
    "`./build test` runs the `.tspec` suite with [Strum](https://github.com/Strongleong/Strum) from `PATH`.\n"
    "To use another runner, pass `./build test --tspec-runner /path/to/runner` (or `-t`).\n"
    "\n"
    "## License\n"
    "\n"
    "MIT or public domain. See [LICENSE](LICENSE).\n";

  static const char usage_lib[] =
    "## Usage\n"
    "\n"
    "[stb](https://github.com/nothings/stb)-style single header. Copy [%s](%s) and define\n"
    "`%s_IMPLEMENTATION` before including it in one translation unit.\n"
    "\n";

  static const char test[] =
    ":version 2\n"
    "\n"
    ":test hello_world\n"
    ":command compile\n"
    ":blob executable 2\n"
    "cc\n"
    ":blob args 56\n"
    "-std=c99 -I../.. ../../src/main.c -o .side_effects/hello\n"
    ":blob args@windows 60\n"
    "-std=c99 -I../.. ../../src/main.c -o .side_effects/hello.exe\n"
    ":int return 0\n"
    ":command run\n"
    ":blob executable 19\n"
    ".side_effects/hello\n"
    ":int return 0\n"
    ":text stdout 14\n"
    "Hello, World!\n"
    "\n";

  static const char changelog[] =
    "# Changelog\n"
    "\n"
    "## Upcoming\n";

  static const char ci[] =
    "name: CI\n"
    "\n"
    "on:\n"
    "  push:\n"
    "    branches: [ master ]\n"
    "  pull_request:\n"
    "    branches: [ master ]\n"
    "  workflow_dispatch:\n"
    "  workflow_call:\n"
    "    inputs:\n"
    "      tag:\n"
    "        required: true\n"
    "        type: string\n"
    "      source:\n"
    "        type: string\n"
    "    outputs:\n"
    "      source:\n"
    "        value: ${{ inputs.source }}\n"
    "      commit:\n"
    "        value: ${{ jobs.prepare.outputs.commit }}\n"
    "\n"
    "permissions:\n"
    "  contents: read\n"
    "\n"
    "concurrency:\n"
    "  group: ci-${{ inputs.tag || github.ref }}\n"
    "  cancel-in-progress: true\n"
    "\n"
    "jobs:\n"
    "  prepare:\n"
    "    runs-on: ubuntu-latest\n"
    "    outputs:\n"
    "      commit: ${{ steps.ref.outputs.commit }}\n"
    "      skip: ${{ steps.ref.outputs.skip }}\n"
    "    steps:\n"
    "      - uses: actions/checkout@v6\n"
    "        with:\n"
    "          ref: ${{ inputs.tag && format('refs/tags/{0}', inputs.tag) || github.sha }}\n"
    "          fetch-depth: 0\n"
    "\n"
    "      - id: ref\n"
    "        env:\n"
    "          TAG: ${{ inputs.tag }}\n"
    "        run: |\n"
    "          commit=$(git rev-parse HEAD)\n"
    "          echo \"commit=$commit\" >> \"$GITHUB_OUTPUT\"\n"
    "          if [[ -n \"$TAG\" ]]; then\n"
    "            [[ \"$TAG\" =~ ^v[0-9]+[.][0-9]+[.][0-9]+$ ]]\n"
    "            [[ \"$(git rev-parse \"refs/tags/$TAG^{commit}\")\" == \"$commit\" ]]\n"
    "          elif [[ \"$GITHUB_EVENT_NAME\" == push ]] && git tag --points-at HEAD | grep -Ex 'v[0-9]+[.][0-9]+[.][0-9]+'; then\n"
    "            echo \"CD runs CI for this tag\"\n"
    "            echo \"skip=true\" >> \"$GITHUB_OUTPUT\"\n"
    "          fi\n"
    "\n"
    "  tests:\n"
    "    needs: prepare\n"
    "    if: needs.prepare.outputs.skip != 'true'\n"
    "    name: tests (${{ matrix.os }})\n"
    "    runs-on: ${{ matrix.os }}\n"
    "    strategy:\n"
    "      fail-fast: false\n"
    "      matrix:\n"
    "        os: [ubuntu-latest, macos-latest]\n"
    "\n"
    "    steps:\n"
    "      - uses: actions/checkout@v6\n"
    "        with:\n"
    "          ref: ${{ needs.prepare.outputs.commit }}\n"
    "\n"
    "      - name: Build Strum\n"
    "        run: |\n"
    "          git clone --depth 1 --branch " BUILD_STRUM_VERSION
    " https://github.com/Strongleong/Strum strum\n"
    "          cd strum\n"
    "          cc build.c -o build\n"
    "          ./build -c cc\n"
    "          echo \"$PWD/out\" >> \"$GITHUB_PATH\"\n"
    "\n"
    "      - name: Build and test\n"
    "        run: |\n"
    "          cc build.c -o build\n"
    "          ./build && ./build test\n"
    "\n"
    "      - uses: actions/upload-artifact@v7\n"
    "        if: inputs.tag && !inputs.source\n"
    "        with:\n"
    "          name: binary-${{ runner.os }}-${{ runner.arch }}\n"
    "          path: out/${{ github.event.repository.name }}\n"
    "          if-no-files-found: error\n"
    "\n";

  static const char ci_windows[] =
    "  windows-mingw:\n"
    "    needs: prepare\n"
    "    if: needs.prepare.outputs.skip != 'true'\n"
    "    name: windows (mingw)\n"
    "    runs-on: windows-latest\n"
    "    defaults:\n"
    "      run:\n"
    "        shell: bash\n"
    "\n"
    "    steps:\n"
    "      # NOTE: Git for Windows checks symlinks out as plain files unless told not to.\n"
    "      - name: Keep symlinks\n"
    "        run: git config --global core.symlinks true\n"
    "\n"
    "      - uses: actions/checkout@v6\n"
    "        with:\n"
    "          ref: ${{ needs.prepare.outputs.commit }}\n"
    "\n"
    "      # NOTE: Tests may call cc, which MinGW does not have. The copy stays next to gcc, which finds its tools from there.\n"
    "      - name: Add cc\n"
    "        run: cp \"$(command -v gcc)\" \"$(dirname \"$(command -v gcc)\")/cc.exe\"\n"
    "\n"
    "      - name: Build Strum\n"
    "        run: |\n"
    "          git clone --depth 1 --branch " BUILD_STRUM_VERSION
    " https://github.com/Strongleong/Strum strum\n"
    "          cd strum\n"
    "          gcc build.c -o build.exe\n"
    "          ./build.exe -c gcc\n"
    "          cygpath -w \"$PWD/out\" >> \"$GITHUB_PATH\"\n"
    "\n"
    "      - name: Build the build tool\n"
    "        run: gcc -Wall -Wextra -Werror build.c -o build.exe\n"
    "\n"
    "      - name: Build project\n"
    "        run: ./build.exe -c gcc -x g++\n"
    "\n"
    "      # NOTE: With winsymlinks, ln -s in tests makes real Windows links instead of copies.\n"
    "      - name: Test\n"
    "        env:\n"
    "          MSYS: winsymlinks:nativestrict\n"
    "        run: ./build.exe test\n"
    "\n"
    "  windows-msvc:\n"
    "    needs: prepare\n"
    "    if: needs.prepare.outputs.skip != 'true'\n"
    "    name: windows (msvc)\n"
    "    runs-on: windows-latest\n"
    "\n"
    "    steps:\n"
    "      - name: Keep symlinks\n"
    "        shell: bash\n"
    "        run: git config --global core.symlinks true\n"
    "\n"
    "      - uses: actions/checkout@v6\n"
    "        with:\n"
    "          ref: ${{ needs.prepare.outputs.commit }}\n"
    "\n"
    "      - uses: step-security/msvc-dev-cmd@v1\n"
    "\n"
    "      - name: Build the build tool\n"
    "        shell: cmd\n"
    "        run: cl /nologo /W4 /WX /std:c11 /TC build.c /Fe:build.exe\n"
    "\n"
    "      - name: Build project\n"
    "        shell: cmd\n"
    "        run: build.exe -c cl -x cl\n"
    "\n"
    "      # NOTE: Tests may call cc and c++ with gcc-style flags. Clang takes those and builds with the MSVC headers, runtime\n"
    "      # and linker. It must be the clang that comes with Visual Studio: the MSVC C++ headers refuse an older one, like the\n"
    "      # one in C:\\Program Files\\LLVM. The copies stay next to clang, which finds its own headers from there.\n"
    "      - name: Add cc and c++\n"
    "        shell: bash\n"
    "        run: |\n"
    "          llvm=\"$(cygpath -u \"$VCINSTALLDIR\")Tools/Llvm/x64/bin\"\n"
    "          cp \"$llvm/clang.exe\" \"$llvm/cc.exe\"\n"
    "          cp \"$llvm/clang.exe\" \"$llvm/c++.exe\"\n"
    "          cygpath -w \"$llvm\" >> \"$GITHUB_PATH\"\n"
    "\n"
    "      - name: Build Strum\n"
    "        shell: cmd\n"
    "        run: |\n"
    "          git clone --depth 1 --branch " BUILD_STRUM_VERSION
    " https://github.com/Strongleong/Strum strum || exit /b 1\n"
    "          cd strum\n"
    "          cl /nologo /W4 /WX /std:c11 /TC build.c /Fe:build.exe || exit /b 1\n"
    "          build.exe -c cl -x cl || exit /b 1\n"
    "          echo %CD%\\out>> %GITHUB_PATH%\n"
    "\n"
    "      - name: Test\n"
    "        shell: bash\n"
    "        env:\n"
    "          MSYS: winsymlinks:nativestrict\n"
    "        run: ./build.exe test\n"
    "\n"
    "      - uses: actions/upload-artifact@v7\n"
    "        if: inputs.tag && !inputs.source\n"
    "        with:\n"
    "          name: binary-${{ runner.os }}-${{ runner.arch }}\n"
    "          path: out/${{ github.event.repository.name }}.exe\n"
    "          if-no-files-found: error\n";

  static const char cd[] =
    "name: CD\n"
    "\n"
    "on:\n"
    "  push:\n"
    "    tags: [ 'v[0-9]+.[0-9]+.[0-9]+' ]\n"
    "  workflow_dispatch:\n"
    "    inputs:\n"
    "      tag:\n"
    "        description: Existing tag to release (vX.Y.Z)\n"
    "        required: true\n"
    "        type: string\n"
    "\n"
    "permissions:\n"
    "  contents: read\n"
    "\n"
    "concurrency:\n"
    "  group: cd-${{ inputs.tag || github.ref_name }}\n"
    "\n"
    "jobs:\n"
    "  ci:\n"
    "    if: github.event.deleted != true\n"
    "    uses: ./.github/workflows/ci.yml\n"
    "    with:\n"
    "      tag: ${{ inputs.tag || github.ref_name }}\n"
    "      source: '%s'\n"
    "\n"
    "  release:\n"
    "    needs: ci\n"
    "    runs-on: ubuntu-latest\n"
    "    permissions:\n"
    "      contents: write\n"
    "    env:\n"
    "      TAG: ${{ inputs.tag || github.ref_name }}\n"
    "      SOURCE: ${{ needs.ci.outputs.source }}\n"
    "\n"
    "    steps:\n"
    "      - uses: actions/checkout@v6\n"
    "        with:\n"
    "          ref: refs/tags/${{ env.TAG }}\n"
    "\n"
    "      - name: Prepare release notes\n"
    "        env:\n"
    "          TESTED: ${{ needs.ci.outputs.commit }}\n"
    "        run: |\n"
    "          [[ \"$(git rev-parse HEAD)\" == \"$TESTED\" ]]\n"
    "          awk -v heading=\"## $TAG\" '\n"
    "            $0 == heading { found=1; next }\n"
    "            found && /^## / { exit }\n"
    "            found { print }\n"
    "          ' CHANGELOG.md > release-notes.md\n"
    "\n"
    "          if ! grep -q '[^[:space:]]' release-notes.md; then\n"
    "            echo \"::error::Missing or empty CHANGELOG.md entry for $TAG\"\n"
    "            exit 1\n"
    "          fi\n"
    "\n"
    "      - uses: actions/download-artifact@v8\n"
    "        if: env.SOURCE == ''\n"
    "        with:\n"
    "          pattern: binary-*\n"
    "          path: dist\n"
    "\n"
    "      - name: Create GitHub release\n"
    "        env:\n"
    "          GH_TOKEN: ${{ github.token }}\n"
    "        run: |\n"
    "          repo=\"${GITHUB_REPOSITORY#*/}\"\n"
    "          name=\"$repo-$TAG\"\n"
    "          if [[ -n \"$SOURCE\" ]]; then\n"
    "            files=(\"$SOURCE\" README.md LICENSE CHANGELOG.md)\n"
    "            if [[ -d examples ]]; then\n"
    "              files+=(examples)\n"
    "            elif [[ -f src/main.c ]]; then\n"
    "              files+=(src/main.c)\n"
    "            fi\n"
    "\n"
    "            git archive --prefix=\"$name/\" -o \"$name.tar.gz\" HEAD -- \"${files[@]}\"\n"
    "            assets=(\"$SOURCE\" \"$name.tar.gz\")\n"
    "          else\n"
    "            assets=()\n"
    "            for dir in dist/binary-*; do\n"
    "              platform=\"${dir#dist/binary-}\"\n"
    "              ext=\"\"\n"
    "              if [[ \"$platform\" == Windows-* ]]; then\n"
    "                ext=\".exe\"\n"
    "              fi\n"
    "\n"
    "              asset=\"$name-$platform$ext\"\n"
    "              cp \"$dir/$repo$ext\" \"$asset\"\n"
    "              assets+=(\"$asset\")\n"
    "            done\n"
    "            [[ ${#assets[@]} == 3 ]]\n"
    "          fi\n"
    "\n"
    "          sha256sum \"${assets[@]}\" > SHA256SUMS\n"
    "          gh release create \"$TAG\" --verify-tag --title \"$TAG\" --notes-file release-notes.md \"${assets[@]}\" SHA256SUMS\n";

  static const char clang_format[] =
    "BasedOnStyle: Google\n"
    "IndentWidth: 2\n"
    "ContinuationIndentWidth: 2\n"
    "UseTab: Never\n"
    "ColumnLimit: 0\n"
    "BreakBeforeBraces: Attach\n"
    "AllowAllParametersOfDeclarationOnNextLine: true\n"
    "BinPackArguments: false\n"
    "BinPackParameters: false\n"
    "AllowShortFunctionsOnASingleLine: None\n"
    "PointerAlignment: Right\n"
    "SpaceBeforeParens: ControlStatements\n"
    "AllowShortCaseLabelsOnASingleLine: true\n"
    "AlignConsecutiveShortCaseStatements:\n"
    "  Enabled: true\n"
    "  AcrossEmptyLines: true\n"
    "  AcrossComments: true\n"
    "  AlignCaseColons: false\n"
    "AlignConsecutiveAssignments:\n"
    "  Enabled: true\n"
    "  AcrossEmptyLines: false\n"
    "  AcrossComments: true\n"
    "AlignConsecutiveMacros:\n"
    "  Enabled: true\n"
    "  AcrossEmptyLines: false\n"
    "  AcrossComments: true\n"
    "AlignConsecutiveDeclarations:\n"
    "  Enabled: true\n"
    "  AcrossEmptyLines: false\n"
    "  AcrossComments: true\n"
    "AllowAllArgumentsOnNextLine: false\n"
    "PenaltyBreakBeforeFirstCallParameter: 1\n"
    "PenaltyBreakOpenParenthesis: 0\n"
    "AlignAfterOpenBracket: BlockIndent\n"
    "AllowShortBlocksOnASingleLine: Always\n"
    "AllowShortEnumsOnASingleLine: true\n"
    "Cpp11BracedListStyle: true\n";

  static const char clangd[] =
    "If:\n"
    "  PathMatch: .*\\.[ch]\n"
    "CompileFlags:\n"
    "  Add: [-I., -std=c99]\n";

  static const char clangd_lib[] =
    "---\n"
    "If:\n"
    "  PathMatch: %s\\.h\n"
    "CompileFlags:\n"
    "  Add: [-D%s_IMPLEMENTATION]\n";

  static const char main_lib[] =
    "#define %s_IMPLEMENTATION\n"
    "#include \"%s.h\"\n"
    "\n"
    "int main(void) {\n"
    "  %s_hello();\n"
    "  return 0;\n"
    "}\n";

  static const char main[] =
    "#include <stdio.h>\n"
    "\n"
    "int main(void) {\n"
    "  printf(\"Hello, World!\\n\");\n"
    "  return 0;\n"
    "}\n";

  static const char gitattributes[] =
    "# Keep byte counts in .tspec files and their fixtures intact on checkout.\n"
    "tests/** -text\n";

  static const char gitignore[] =
    "/out\n"
    "/build\n"
    "/build.exe\n"
    "/build.exe.old\n"
    "/compile_commands.json\n"
    "**/.side_effects/\n";

  // NOTE: '$' becomes the library name in upper case, '@' as is.
  static const char lib_h[] =
    "/*\n"
    " * @ v0.0.0\n"
    " * License: MIT or public domain, at your choice.\n"
    " */\n"
    "\n"
    "#ifndef $_H\n"
    "#define $_H\n"
    "\n"
    "#ifndef $_DEF\n"
    "#define $_DEF extern\n"
    "#endif\n"
    "\n"
    "#define $_VERSION_MAJOR    0\n"
    "#define $_VERSION_MINOR    0\n"
    "#define $_VERSION_RELEASE  0\n"
    "#define $_VERSION_NUMBER ($_VERSION_MAJOR *100*100 + $_VERSION_MINOR *100 + $_VERSION_RELEASE)\n"
    "\n"
    "#define $_VERSION_FULL $_VERSION_MAJOR.$_VERSION_MINOR.$_VERSION_RELEASE\n"
    "#define $_QUOTE(str) #str\n"
    "#define $_EXPAND_AND_QUOTE(str) $_QUOTE(str)\n"
    "#define $_VERSION_STRING $_EXPAND_AND_QUOTE($_VERSION_FULL)\n"
    "\n"
    "#ifdef __cplusplus\n"
    "extern \"C\" {\n"
    "#endif\n"
    "\n"
    "$_DEF void @_hello(void);\n"
    "\n"
    "#ifdef __cplusplus\n"
    "} /* extern \"C\" */\n"
    "#endif\n"
    "\n"
    "#endif /* end of include guard: $_H */\n"
    "\n"
    "#ifdef $_IMPLEMENTATION\n"
    "\n"
    "#include <stdio.h>\n"
    "\n"
    "$_DEF void @_hello(void) {\n"
    "  printf(\"Hello, World!\\n\");\n"
    "}\n"
    "\n"
    "#endif /* end of include guard: $_IMPLEMENTATION */\n"
    "\n"
    "/*\n";

  const char *user                   = get_env("USER") != NULL ? get_env("USER") : get_env("USERNAME");
  const char *github_from            = github != NULL ? NULL : "git remote 'origin'";
  char        remote[BUILD_NAME_MAX] = "";

  char   upper[BUILD_NAME_MAX] = "";
  char   year[8];
  char   license_text[sizeof(license) + BUILD_NAME_MAX];
  char   main_text[sizeof(main_lib) + 3 * BUILD_NAME_MAX];
  char   clangd_text[sizeof(clangd) + sizeof(clangd_lib) + 2 * BUILD_NAME_MAX];
  char   usage[sizeof(usage_lib) + 3 * BUILD_NAME_MAX] = "";
  char   readme_text[sizeof(readme) + 10 * BUILD_NAME_MAX + sizeof(usage)];
  char   lib_path[BUILD_NAME_MAX + 2] = "";
  char   ci_text[sizeof(ci) + sizeof(ci_windows)];
  char   cd_text[sizeof(cd) + sizeof(lib_path)];
  char   lib_text[sizeof(lib_h) + 32 * BUILD_NAME_MAX + sizeof(license_text) + 4];
  size_t lib_len        = 0;
  size_t copyright_line = 1;
  size_t lib_h_lines    = 0;

  time_t now = time(NULL);

  if (strlen(proj_name) >= BUILD_NAME_MAX) {
    LOG_ERROR("Project name is too long: %s", proj_name);
    return false;
  }

  if (is_stb && (proj_name[0] == '\0' || is_digit(proj_name[0]) || proj_name[strspn(proj_name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")] != '\0')) {
    LOG_ERROR("Library name must be a valid C identifier: %s", proj_name);
    return false;
  }

  user = user != NULL ? user : "unknown";

  if (github == NULL) {
    FILE       *git  = popen("git remote get-url origin 2>" NULL_DEVICE, "r");
    const char *host = git != NULL && fgets(remote, sizeof(remote), git) != NULL ? strstr(remote, "github.com") : NULL;

    if (git != NULL) {
      pclose(git);
    }

    // NOTE: The owner follows "github.com/" (https, ssh://) or "github.com:" (scp-like git@ URLs).
    if (host != NULL && (host[10] == '/' || host[10] == ':')) {
      memmove(remote, host + 11, strlen(host + 11) + 1);
      remote[strcspn(remote, "/\r\n")] = '\0';
      github                           = remote;
    }
  }

  if (github == NULL || github[0] == '\0') {
    github      = user;
    github_from = "your system user name";
  }

  strftime(year, sizeof(year), "%Y", localtime(&now));
  snprintf(license_text, sizeof(license_text), license, year, user);
  snprintf(main_text, sizeof(main_text), "%s", main);
  snprintf(clangd_text, sizeof(clangd_text), "%s", clangd);

  for (size_t i = 0; proj_name[i] != '\0' && i < sizeof(upper) - 1; i++) {
    upper[i] = proj_name[i] >= 'a' && proj_name[i] <= 'z' ? (char)(proj_name[i] - 'a' + 'A') : proj_name[i];
  }

  for (const char *p = lib_h; *p != '\0'; p++) {
    const char *piece = *p == '$' ? upper : *p == '@' ? proj_name
                                                      : p;
    size_t      len   = piece == p ? 1 : strlen(piece);

    memcpy(lib_text + lib_len, piece, len);
    lib_len += len;
  }

  if (is_stb) {
    snprintf(lib_path, sizeof(lib_path), "%s.h", proj_name);
    snprintf(lib_text + lib_len, sizeof(lib_text) - lib_len, "%s*/\n", license_text);
    snprintf(main_text, sizeof(main_text), main_lib, upper, proj_name, proj_name);
    snprintf(usage, sizeof(usage), usage_lib, lib_path, lib_path, upper);
    snprintf(clangd_text + strlen(clangd_text), sizeof(clangd_text) - strlen(clangd_text), clangd_lib, proj_name, upper);
  }

  snprintf(ci_text, sizeof(ci_text), "%s%s", ci, ci_windows);
  snprintf(cd_text, sizeof(cd_text), cd, lib_path);
  snprintf(readme_text, sizeof(readme_text), readme, proj_name, github, proj_name, github, proj_name, github, proj_name, github, proj_name, usage, folder);

  for (const char *p = license; !starts_with(p, "Copyright"); p++) {
    if (*p == '\n') {
      copyright_line++;
    }
  }

  for (const char *p = lib_h; *p != '\0'; p++) {
    if (*p == '\n') {
      lib_h_lines++;
    }
  }

  if (!is_fs("LICENSE", FS_EXISTS)) {
    LOG_INFO("Copyright holder is '%s' (your system user name), fix LICENSE:%zu if that is wrong", user, copyright_line);
  }

  if (github_from != NULL && !is_fs("README.md", FS_EXISTS)) {
    LOG_INFO("GitHub user in README.md badges is '%s' (from %s), pass --github <user> if that is wrong", github, github_from);
  }

  if (is_stb && !is_fs(lib_path, FS_EXISTS)) {
    LOG_INFO("Same copyright line is in %s:%zu", lib_path, lib_h_lines + copyright_line);
  }

  // Only test for "Hello, World!" when we supply src/main.c.
  if (!is_fs("src/main.c", FS_FILE)) {
    if (!ensure_dir(options, "tests") || !ensure_dir(options, "tests/hello") || !write_file(options, "tests/hello/test.tspec", test)) {
      return false;
    }
  }

  return ensure_dir(options, "src") &&
         ensure_dir(options, ".github") &&
         ensure_dir(options, ".github/workflows") &&

         write_file(options, "LICENSE", license_text) &&
         write_readme(options, readme_text) &&
         write_file(options, "src/main.c", main_text) &&
         (!is_stb || write_file(options, lib_path, lib_text)) &&
         write_file(options, ".github/workflows/ci.yml", ci_text) &&
         write_file(options, ".github/workflows/cd.yml", cd_text) &&
         write_file(options, ".clang-format", clang_format) &&
         write_file(options, ".clangd", clangd_text) &&
         write_file(options, ".gitattributes", gitattributes) &&
         write_file(options, ".gitignore", gitignore) &&
         write_file(options, "CHANGELOG.md", changelog);
}

static bool release_is_newer(const uint16_t a[3], const uint16_t b[3]) {
  LOG_TRACE("release_is_newer(%u.%u.%u, %u.%u.%u)", a[0], a[1], a[2], b[0], b[1], b[2]);

  for (size_t i = 0; i < 3; i++) {
    if (a[i] != b[i]) {
      return a[i] > b[i];
    }
  }

  return false;
}

static bool release_bump(uint16_t version[3], const char *bump) {
  LOG_TRACE("release_bump(%u.%u.%u, \"%s\")", version[0], version[1], version[2], LOG_STR(bump));

  const char *const parts[] = {"major", "minor", "patch"};

  for (size_t i = 0; i < 3; i++) {
    if (bump == NULL || strcmp(bump, parts[i]) != 0) {
      continue;
    }

    version[i]++;

    for (size_t j = i + 1; j < 3; j++) {
      version[j] = 0;
    }

    return true;
  }

  return false;
}

static bool release_next_version(const uint16_t current[3], const char *bump, const char *version, uint16_t next[3]) {
  LOG_TRACE("release_next_version(%u.%u.%u, \"%s\", \"%s\", %p)", current[0], current[1], current[2], LOG_STR(bump), LOG_STR(version), (void *)next);

  memcpy(next, current, 3 * sizeof(next[0]));

  if (version != NULL && version[0] != '\0') {
    if (!version_parse(version, next)) {
      LOG_ERROR("Invalid --version '%s', expected X.Y.Z", version);
      return false;
    }
  } else if (!release_bump(next, bump)) {
    LOG_ERROR("Specify --bump <major|minor|patch> or --version X.Y.Z");
    return false;
  }

  if (release_is_newer(next, current)) {
    return true;
  }

  char current_tag[BUILD_VERSION_TAG_MAX];
  char next_tag[BUILD_VERSION_TAG_MAX];

  version_format(current_tag, current);
  version_format(next_tag, next);
  LOG_ERROR("New version %s is not greater than current %s", next_tag, current_tag);
  return false;
}

static bool release_check_changelog(void) {
  LOG_TRACE("release_check_changelog()");

  FILE *file = fopen(BUILD_CHANGELOG, "rb");

  if (file == NULL) {
    LOG_ERROR("Could not open " BUILD_CHANGELOG ": %s", strerror(errno));
    return false;
  }

  char   line[BUILD_LINE_MAX];
  bool   whole       = true;
  bool   titled      = false;
  bool   upcoming    = false;
  bool   in_upcoming = false;
  size_t headings    = 0;
  size_t items       = 0;
  size_t empty       = 0;

  while (fgets(line, sizeof(line), file) != NULL) {
    bool starts = whole;

    whole = line_complete(file, line);

    if (!starts || !whole || (!titled && is_blank(line))) {
      continue;
    }

    if (!titled && !line_is(line, "# Changelog")) {
      break;
    }

    titled = true;

    if (!upcoming && line_is(line, "## Upcoming")) {
      upcoming    = true;
      in_upcoming = true;
    } else if (starts_with(line, "## ")) {
      in_upcoming = false;
    } else if (in_upcoming && starts_with(line, "### ")) {
      if (headings > 0 && items == 0) {
        empty++;
      }

      headings++;
      items = 0;
    } else if (in_upcoming && starts_with(line, "- ")) {
      items++;
    }
  }

  fclose(file);

  if (!titled) {
    LOG_ERROR(BUILD_CHANGELOG " must start with '# Changelog'");
    return false;
  }

  if (!upcoming) {
    LOG_ERROR(BUILD_CHANGELOG " has no '## Upcoming' heading");
    return false;
  }

  if (headings == 0) {
    LOG_ERROR(BUILD_CHANGELOG ": '## Upcoming' has no '### ' sections");
    return false;
  }

  if (empty > 0 || items == 0) {
    LOG_ERROR(BUILD_CHANGELOG ": every '### ' section under '## Upcoming' needs a '- ' list item");
    return false;
  }

  LOG_INFO(BUILD_CHANGELOG " '## Upcoming' is well-formed");
  return true;
}

static bool release_insert_heading(void *data, const char *path, size_t line_no, char *line) {
  LOG_TRACE("release_insert_heading(%p, \"%s\", %zu, %p)", data, path, line_no, (void *)line);

  const Release *ctx = data;

  (void)path;
  (void)line_no;

  if (!line_is(line, "## Upcoming")) {
    return false;
  }

  size_t len = strlen(line);

  snprintf(line + len, BUILD_LINE_MAX - len, "\n## %s\n", ctx->new_tag);
  return true;
}

// NOTE: Rewrites `#define <IDENT>_VERSION_{MAJOR,MINOR,PATCH,RELEASE} <digits>`; RELEASE receives the patch number.
static bool release_apply_define(char *line, const uint16_t version[3]) {
  LOG_TRACE("release_apply_define(%p, %u.%u.%u)", (void *)line, version[0], version[1], version[2]);

  const char *const suffixes[] = {"_VERSION_MAJOR", "_VERSION_MINOR", "_VERSION_PATCH", "_VERSION_RELEASE"};

  size_t pos = strspn(line, " \t");

  if (line[pos] != '#') {
    return false;
  }

  pos += 1 + strspn(line + pos + 1, " \t");

  if (!starts_with(line + pos, "define") || strspn(line + pos + 6, " \t") == 0) {
    return false;
  }

  size_t name       = pos + 6 + strspn(line + pos + 6, " \t");
  size_t name_end   = name;
  size_t digits     = 0;
  size_t digits_end = 0;

  while (is_word_char(line[name_end])) {
    name_end++;
  }

  digits     = name_end + strspn(line + name_end, " \t");
  digits_end = digits + strspn(line + digits, "0123456789");

  if (digits == name_end || digits_end == digits) {
    return false;
  }

  for (size_t i = 0; i < 4; i++) {
    size_t suffix_len = strlen(suffixes[i]);

    if (name_end - name <= suffix_len || strncmp(line + name_end - suffix_len, suffixes[i], suffix_len) != 0) {
      continue;
    }

    char   number[8];
    size_t len = strlen(line);

    snprintf(number, sizeof(number), "%u", version[i < 3 ? i : 2]);

    size_t number_len = strlen(number);

    if (len - (digits_end - digits) + number_len >= BUILD_LINE_MAX) {
      return false;
    }

    memmove(line + digits + number_len, line + digits_end, len - digits_end + 1);
    memcpy(line + digits, number, number_len);
    return true;
  }

  return false;
}

static bool release_tag_at(const char *line, size_t pos, const char *tag) {
  size_t len = strlen(tag);

  if (strncmp(line + pos, tag, len) != 0) {
    return false;
  }

  const char *rest = line + pos + len;

  if (pos > 0 && is_word_char(line[pos - 1])) {
    return false;
  }

  return !is_digit(rest[0]) && !(rest[0] == '.' && is_digit(rest[1]));
}

static bool release_replace_tag(const Release *ctx, const char *line, char *out) {
  LOG_TRACE("release_replace_tag(%p, %p, %p)", (void *)ctx, (void *)line, (void *)out);

  size_t written  = 0;
  size_t pos      = 0;
  bool   replaced = false;

  while (line[pos] != '\0') {
    const char *piece = line + pos;
    size_t      len   = 1;

    if (release_tag_at(line, pos, ctx->old_tag)) {
      piece = ctx->new_tag;
      len   = strlen(ctx->new_tag);
      pos += strlen(ctx->old_tag);
      replaced = true;
    } else {
      pos++;
    }

    if (written + len >= BUILD_LINE_MAX) {
      return false;
    }

    memcpy(out + written, piece, len);
    written += len;
  }

  out[written] = '\0';
  return replaced;
}

static bool release_answer(void) {
  LOG_TRACE("release_answer()");

  char answer[64];

  if (fgets(answer, sizeof(answer), stdin) == NULL) {
    LOG_WARN("No answer on stdin, assuming no");
    return false;
  }

  if (!line_complete(stdin, answer)) {
    while (fgets(answer, sizeof(answer), stdin) != NULL && !line_complete(stdin, answer)) {
    }

    return false;
  }

  return is_blank(answer) || line_is(answer, "y") || line_is(answer, "Y");
}

static bool release_confirm(const Release *ctx, const char *path, size_t line_no, const char *before, const char *after) {
  LOG_TRACE("release_confirm(%p, \"%s\", %zu, %p, %p)", (void *)ctx, path, line_no, (void *)before, (void *)after);

  if (ctx->force) {
    return true;
  }

  // Never wait for input with the question hidden by --silent.
  BuildLogLevel saved = build_log_min_level;

  if (!ctx->options->dry_run) {
    build_log_min_level = BUILD_LOG_INFO;
  }

  LOG_INFO("%s:%zu", path, line_no);
  LOG_INFO("- %.*s", (int)strcspn(before, "\r\n"), before);
  LOG_INFO("+ %.*s", (int)strcspn(after, "\r\n"), after);

  if (ctx->options->dry_run) {
    return true;
  }

  LOG_INFO("Apply? [Y/n]");
  build_log_min_level = saved;
  return release_answer();
}

static bool release_update_line(void *data, const char *path, size_t line_no, char *line) {
  LOG_TRACE("release_update_line(%p, \"%s\", %zu, %p)", data, path, line_no, (void *)line);

  const Release *ctx = data;
  char           replaced[BUILD_LINE_MAX];
  bool           changed = release_apply_define(line, ctx->version);

  if (changed) {
    LOG_VERBOSE("%s:%zu: updated a version #define", path, line_no);
  }

  if (release_replace_tag(ctx, line, replaced) && release_confirm(ctx, path, line_no, line, replaced)) {
    strcpy(line, replaced);
    return true;
  }

  return changed;
}

static WalkAction release_visit(void *data, const char *path, const DirEntry *entry) {
  LOG_TRACE("release_visit(%p, \"%s\", %p)", data, path, (void *)entry);

  Release *ctx     = data;
  bool     changed = false;

  for (const char *const *skip = build_release_skip; *skip != NULL; skip++) {
    if (strcmp(entry->name, *skip) == 0) {
      LOG_DEBUG("Skipping %s (build_release_skip)", path);
      return WALK_SKIP;
    }
  }

  if (gitignore_matches(&ctx->ignore, entry->name)) {
    LOG_DEBUG("Skipping %s (.gitignore)", path);
    return WALK_SKIP;
  }

  if (!entry->file || !is_text_file(path)) {
    return WALK_NEXT;
  }

  if (!edit_file_lines(ctx->options, path, release_update_line, ctx, &changed)) {
    return WALK_STOP;
  }

  if (changed) {
    ctx->updated++;
  }

  return WALK_NEXT;
}

static bool release_run_check(const Release *ctx, const char *arg) {
  LOG_TRACE("release_run_check(%p, \"%s\")", (void *)ctx, LOG_STR(arg));

  BuildOptions build   = *ctx->options;
  BuildCommand command = {0};

  build.debug = arg != NULL && strcmp(arg, "-d") == 0;

  if (!command_add_self(&command, &build) || (arg != NULL && !build.debug && !command_add(&command, arg))) {
    return false;
  }

  if (build.dry_run) {
    return run_command(command.args, true) == 0;
  }

  int status = ctx->show_output ? run_command(command.args, false) : process_run_quiet(command.args);

  if (status != 0) {
    LOG_ERROR(BUILD_SELF_BINARY "%s%s failed (%d)", arg ? " " : "", arg ? arg : "", status);
    return false;
  }

  LOG_INFO(BUILD_SELF_BINARY "%s%s succeeded", arg ? " " : "", arg ? arg : "");
  return true;
}

static bool release_git(Release *ctx) {
  LOG_TRACE("release_git(%p)", (void *)ctx);

  bool dry_run = ctx->options->dry_run;

  if (!dry_run && !ctx->force) {
    BuildLogLevel saved = build_log_min_level;

    build_log_min_level = BUILD_LOG_INFO;
    LOG_INFO("Commit all changes, tag %s and push master and the new tag to origin? [Y/n]", ctx->new_tag);
    build_log_min_level = saved;

    if (!release_answer()) {
      LOG_INFO("Skipping Git, leaving changes in the working tree");
      return true;
    }
  }

  char message[sizeof("chore: version bumped to ") + BUILD_VERSION_TAG_MAX];
  char annotation[sizeof("Release version ") + BUILD_VERSION_TAG_MAX];

  snprintf(message, sizeof(message), "chore: version bumped to %s", ctx->new_tag);
  snprintf(annotation, sizeof(annotation), "Release version %s", ctx->new_tag);

  return run_command((char *[]){"git", "add", ".", NULL}, dry_run) == 0 &&
         run_command((char *[]){"git", "commit", "-am", message, NULL}, dry_run) == 0 &&
         run_command((char *[]){"git", "tag", "-a", ctx->new_tag, "-m", annotation, NULL}, dry_run) == 0 &&
         run_command((char *[]){"git", "push", "--atomic", "origin", "master", "tag", ctx->new_tag, NULL}, dry_run) == 0;
}

static bool release(const BuildOptions *options, OptlyCommand *command) {
  LOG_TRACE("release(%p, %p)", (void *)options, (void *)command);

  const char *bump    = optly_flag_value_enum(command, "bump");
  const char *version = optly_flag_value_string(command, "version");

  Release ctx = {
    .options     = options,
    .force       = optly_flag_value_bool(command, "force"),
    .show_output = optly_flag_value_bool(command, "show-output")
  };

  uint16_t current[3] = {0};
  bool     changed    = false;

  if (!changelog_version(BUILD_CHANGELOG, current)) {
    LOG_WARN("No '## vX.Y.Z' heading in " BUILD_CHANGELOG ", assuming v0.0.0");
  }

  if (!release_next_version(current, bump, version, ctx.version) || !release_check_changelog()) {
    return false;
  }

  version_format(ctx.old_tag, current);
  version_format(ctx.new_tag, ctx.version);
  LOG_INFO("Releasing %s -> %s", ctx.old_tag, ctx.new_tag);

  if (!edit_file_lines(options, BUILD_CHANGELOG, release_insert_heading, &ctx, &changed)) {
    return false;
  }

  if (!options->dry_run) {
    LOG_INFO("Bumped " BUILD_CHANGELOG " to %s", ctx.new_tag);
  }

  if (!gitignore_load(&ctx.ignore, ".gitignore") || !walk_dir(".", release_visit, &ctx)) {
    return false;
  }

  if (ctx.updated == 0) {
    LOG_INFO("No version references to update");
  } else if (!options->dry_run) {
    LOG_INFO("Updated version references in %zu file%s", ctx.updated, ctx.updated == 1 ? "" : "s");
  }

  if (!release_run_check(&ctx, NULL) || !release_run_check(&ctx, "-d") || !release_run_check(&ctx, "test")) {
    return false;
  }

  if (!options->dry_run) {
    LOG_INFO("All checks passed for %s", ctx.new_tag);
  }

  return release_git(&ctx);
}

static bool path_is_inside(const char *path) {
  LOG_TRACE("path_is_inside(\"%s\")", path);

  if (path[0] == '/' || path[0] == '\\' || (path[0] != '\0' && path[1] == ':')) {
    return false;
  }

  bool named = false;

  for (const char *p = path; *p != '\0';) {
    size_t len = strcspn(p, "/\\");

    if (len == 2 && strncmp(p, "..", 2) == 0) {
      return false;
    }

    named = named || (len > 0 && !(len == 1 && p[0] == '.'));
    p += len + (p[len] != '\0');
  }

  return named;
}

// NOTE: Does not follow symlinks but remove them
static bool remove_tree(const char *dir) {
  LOG_TRACE("remove_tree(\"%s\")", dir);

  DirEntry entries[BUILD_MAX_ENTRIES];
  int      listed = list_dir(dir, entries);

  if (listed < 0) {
    return false;
  }

  for (int i = 0; i < listed; i++) {
    char path[BUILD_PATH_MAX];

    if (!path_join(path, sizeof(path), dir, entries[i].name)) {
      LOG_ERROR("Path is too long: %s/%s", dir, entries[i].name);
      return false;
    }

    if (entries[i].dir ? !remove_tree(path) : !remove_entry(path, false)) {
      return false;
    }
  }

  return remove_entry(dir, true);
}

static bool clean(const BuildOptions *options) {
  LOG_TRACE("clean(%p)", (void *)options);

  if (!path_is_inside(options->outdir)) {
    LOG_ERROR("Refusing to clean '%s': --outdir must be a folder inside the project", options->outdir);
    return false;
  }

  const char *const paths[] = {options->outdir, BUILD_COMPILE_COMMANDS};

  bool cleaned = false;

  for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
    bool link = is_symlink(paths[i]);

    if (!link && !is_fs(paths[i], FS_EXISTS)) {
      continue;
    }

    cleaned = true;

    if (options->dry_run) {
      LOG_INFO("Would remove %s", paths[i]);
      continue;
    }

    if (!link && is_fs(paths[i], FS_DIR) ? !remove_tree(paths[i]) : !remove_entry(paths[i], false)) {
      return false;
    }

    LOG_INFO("Removed %s", paths[i]);
  }

  if (!cleaned) {
    LOG_INFO("Nothing to clean");
  }

  return true;
}

// NOTE: Also applies the log level and color, so logging is set up once this returns.
static BuildOptions build_options(OptlyCommand *command) {
  LOG_TRACE("build_options(%p)", (void *)command);

  BuildOptions options = {
    .cc        = optly_flag_value_string(command, "c-compiler"),
    .cxx       = optly_flag_value_string(command, "cpp-compiler"),
    .outdir    = optly_flag_value_string(command, "outdir"),
    .debug     = optly_flag_value_bool(command, "debug"),
    .dry_run   = optly_flag_value_bool(command, "dry-run"),
    .sanitizer = optly_flag_value_enum(command, "sanitizer"),
  };

  const char *env_cc  = get_env("CC");
  const char *env_cxx = get_env("CXX");
  const char *color   = optly_flag_value_enum(command, "color");
  const char *level   = optly_flag_value_enum(command, "log-level");

  if (!optly_get_flag(command, "c-compiler")->present && env_cc != NULL) {
    options.cc = env_cc;
  }

  if (!optly_get_flag(command, "cpp-compiler")->present && env_cxx != NULL) {
    options.cxx = env_cxx;
  }

  for (size_t i = 0; i < sizeof(build_color_names) / sizeof(build_color_names[0]); i++) {
    if (strcmp(color, build_color_names[i]) == 0) {
      build_log_color = (BuildColor)i;
    }
  }

  for (size_t i = 0; i < sizeof(build_log_levels) / sizeof(build_log_levels[0]); i++) {
    if (strcmp(level, build_log_levels[i].name) == 0) {
      build_log_min_level = (BuildLogLevel)i;
    }
  }

  if (optly_flag_value_bool(command, "verbose")) {
    build_log_min_level = BUILD_LOG_VERBOSE;
  }

  if (optly_flag_value_bool(command, "silent")) {
    build_log_min_level = BUILD_LOG_WARN;
  }

  LOG_DEBUG("Options: cc=%s cxx=%s outdir=%s debug=%s dry_run=%s sanitizer=%s log_level=%s color=%s", options.cc, options.cxx, options.outdir, options.debug ? "yes" : "no", options.dry_run ? "yes" : "no", options.sanitizer, build_log_levels[build_log_min_level].name, build_color_names[build_log_color]);

  if (optly_get_flag(command, "sanitizer")->present && !options.debug && !optly_is_command(command->next_command, "release")) {
    LOG_WARN("--sanitizer only applies to debug builds (-d)");
  }

  return options;
}

// NOTE: Runs before the arguments are checked, since a binary older than build.c may not know a flag or command added to it.
// NOTE: Windows cannot overwrite a running binary but can rename it, so the old one is moved aside for the rebuild.
static bool rebuild_if_needed(OptlyCommand *cli, int argc, char **argv) {
  LOG_TRACE("rebuild_if_needed(%p, %d, %p)", (void *)cli, argc, (void *)argv);

  char binary[BUILD_PATH_MAX];
  char old[BUILD_PATH_MAX];
  int  old_len = self_path(binary, sizeof(binary), argv[0]) ? snprintf(old, sizeof(old), "%s.old", binary) : -1;

  if (old_len < 0 || (size_t)old_len >= sizeof(old)) {
    LOG_FATAL("Path of %s is too long", argv[0]);
    return false;
  }

  int comparison = compare_file_times(BUILD_SELF_SOURCE, binary);

  if (comparison == -2) {
    LOG_FATAL("Could not stat %s: %s", BUILD_SELF_SOURCE, strerror(errno));
    return false;
  }

  if (comparison <= 0) {
    return true;
  }

  // NOTE: Only for the compiler and output options.
  optly_quiet = true;
  optly_parse_args(argc, argv, cli);
  optly_quiet = false;

  const char  *compiler  = build_options(cli).cc;
  BuildOptions options   = {0};
  BuildCommand command   = {0};
  const char  *sources[] = {BUILD_SELF_SOURCE, NULL};

  LOG_VERBOSE("%s changed, rebuilding %s", BUILD_SELF_SOURCE, binary);

  remove(old);

  if (rename(binary, old) != 0) {
    LOG_FATAL("Could not move %s out of the way: %s", binary, strerror(errno));
    return false;
  }

  bool quiet = optly_is_command(cli->next_command, "release") && !optly_flag_value_bool(cli->next_command, "show-output");

  if (
    !build_command(&command, compiler, BUILD_C, &options, binary, sources) ||
    (quiet ? process_run_quiet(command.args) : run_command(command.args, false)) != 0
  ) {
    remove(binary);
    rename(old, binary);
    LOG_FATAL("Could not rebuild %s", binary);
    return false;
  }

  // NOTE: Fails on Windows while the old binary still runs; the next rebuild removes it.
  remove(old);

  if (compare_file_times(BUILD_SELF_SOURCE, binary) > 0 && !copy_file_mtime(BUILD_SELF_SOURCE, binary)) {
    LOG_FATAL("Could not update timestamp for %s: %s", binary, strerror(errno));
    return false;
  }

  LOG_VERBOSE("Restarting as %s", binary);
  argv[0] = binary;

  int status = process_run(argv);

  if (status < 0) {
    LOG_FATAL("Could not restart %s: %s", binary, strerror(errno));
    return false;
  }

  exit(status);
}

static BuildExit build_exit(bool ok) {
  return ok ? BUILD_EXIT_OK : BUILD_EXIT_FAILED;
}

// NOTE: Usage of the last command on the command line, e.g. ./build release --help.
static void print_help(OptlyCommand *command) {
  LOG_TRACE("print_help(%p)", (void *)command);

  while (command->next_command) {
    command = command->next_command;
  }

  optly_usage(command);
}

static void coffee(void) {
  LOG_TRACE("coffee()");

  printf("         {\n");
  printf("      {   }\n");
  printf("       }_{ __{\n");
  printf("    .-{   }   }-.\n");
  printf("   (   }     {   )\n");
  printf("   |`-.._____..-'|\n");
  printf("   |             ;--.\n");
  printf("   |            (__  \\\n");
  printf("   |             | )  )\n");
  printf("   |             |/  /\n");
  printf("   |             /  /\n");
  printf("   |            (  /\n");
  printf("    \\             y'\n");
  printf("     `-.._____..-'\n");
}

static double build_started;

static bool build_begin(const BuildOptions *options) {
  LOG_TRACE("build_begin(%p)", (void *)options);

  build_started = timer_now();
  built_count   = 0;

  if (!compile_commands_open()) {
    LOG_WARN("%s will not be updated", BUILD_COMPILE_COMMANDS);
  }

  return ensure_dir(options, options->outdir);
}

static BuildExit build_end(const BuildOptions *options, bool ok) {
  LOG_TRACE("build_end(%p, %s)", (void *)options, ok ? "true" : "false");

  if (ok && built_count == 0) {
    LOG_WARN("No targets found; add targets in main() or source files to a configured directory");
    LOG_WARN("Nothing to build");
    return BUILD_EXIT_NOTHING;
  }

  if (ok && compile_commands_write(options)) {
    LOG_INFO("Build completed (%lu target%s) in %.2fs", (unsigned long)built_count, built_count == 1 ? "" : "s", timer_now() - build_started);
    return BUILD_EXIT_OK;
  }

  LOG_ERROR("Build failed in %.2fs", timer_now() - build_started);
  return BUILD_EXIT_FAILED;
}

// end of business logic

int main(int argc, char **argv) {
  OptlyCommand command = optly_command(
    "build",
    .description = "Build project targets",
    .flags       = optly_flags(
      optly_flag_bool("debug", .shortname = 'd', .description = "Compile with debug flags"),
      optly_flag_enum("log-level", .shortname = 'l', .description = "Minimum log level", optly_enum_values("info", "trace", "debug", "verbose", "info", "warn", "error", "fatal")),
      optly_flag_bool("verbose", .shortname = 'v', .description = "Shorthand for --log-level verbose"),
      optly_flag_bool("silent", .shortname = 's', .description = "Shorthand for --log-level warn"),
      optly_flag_enum("color", .description = "Color log output (auto: on a terminal, unless NO_COLOR is set)", optly_enum_values("auto", "auto", "always", "never")),
      optly_flag_string("outdir", .shortname = 'o', .description = "Set output directory", .value.as_string = BUILD_DEFAULT_OUTDIR),
      optly_flag_string("c-compiler", .shortname = 'c', .description = "Set C compiler (or $CC)", .value.as_string = BUILD_DEFAULT_CC),
      optly_flag_string("cpp-compiler", .shortname = 'x', .description = "Set C++ compiler (or $CXX)", .value.as_string = BUILD_DEFAULT_CXX),
      optly_flag_bool("dry-run", .shortname = 'r', .description = "Show commands without running them"),
      optly_flag_enum("sanitizer", .description = "Sanitizer for debug builds", optly_enum_values("address", "address", "thread", "undefined", "none"))
    ),
    .commands = optly_commands(
      optly_command(
        "test",
        .description = "Run the .tspec test suite",
        .flags       = optly_flags(
          optly_flag_string("tspec-runner", .shortname = 't', .description = "Executable used to run .tspec files", .value.as_string = BUILD_DEFAULT_TSPEC_RUNNER)
        ),
        .positionals = optly_positionals(
          optly_positional("args", .description = "Passed to the runner as is, in place of tests (put -- before flags)", .min = 0, .max = 0)
        )
      ),
      optly_command(
        "bootstrap",
        .description = "Create a C project with a starter test and GitHub workflows",
        .flags       = optly_flags(
          optly_flag_string("name", 'n', "Name of your project (default: the folder name)", .value.as_string = NULL),
          optly_flag_string("github", 'g', "GitHub user for the README badges (default: owner of git remote 'origin', then your system user name)", .value.as_string = NULL),
          optly_flag_bool("stblib", 'l', "Generate a single-header library and an example that uses it")
        )
      ),
      optly_command(
        "release",
        .description = "Bump the version, build, test and ask before committing, tagging and pushing",
        .flags       = optly_flags(
          optly_flag_enum("bump", .shortname = 'b', .description = "Bump type", optly_enum_values(NULL, "major", "minor", "patch")),
          optly_flag_string("version", .shortname = 'v', .description = "Exact new version X.Y.Z (wins over --bump)"),
          optly_flag_bool("show-output", .description = "Show build and test output"),
          optly_flag_bool("force", .shortname = 'f', .description = "Apply version changes, commit, tag and push without asking")
        ),
        .usage_pre  = "Files and directories in .gitignore or build_release_skip (top of build.c) are skipped.",
        .usage_post = "After both builds and tests pass, commit all changes, tag the version and push master and the new tag to origin."
      ),
      optly_command("toc", "Update the table of contents in README.md"),
      optly_command("clean", "Remove the build output (--outdir) and compile_commands.json"),
      optly_command("coffee", "Brew some coffee")

      /* CHANGEME: Add another command here, e.g.:
      , optly_command(
          "nginx",
          .description = "Control nginx",
          .flags = optly_flags(
            optly_flag_string("action",
              .shortname = 'a',
              .description = "start, stop, reload or status"
            )
          )
        )
      */
    ),
    .usage_post =
      "Exit codes:\n"
      "  0  success\n"
      "  1  a build, test or command failed\n"
      "  2  wrong command line\n"
      "  3  nothing to build",
  );

  if (!rebuild_if_needed(&command, argc, argv)) {
    return BUILD_EXIT_FAILED;
  }

  if (optly_parse_args(argc, argv, &command).count > 0) {
    return BUILD_EXIT_USAGE;
  }

  BuildOptions options = build_options(&command);
  LOG_TRACE("main(%d, %p)", argc, (void *)argv);

  if (optly_flag_value_bool(&command, "help")) {
    print_help(&command);
    return BUILD_EXIT_OK;
  }

  OptlyCommand *subcommand = command.next_command;

  if (subcommand != NULL) {
    if (optly_is_command(subcommand, "test")) {
      return build_exit(run_tests(&options, subcommand));
    }

    if (optly_is_command(subcommand, "bootstrap")) {
      const char *name   = optly_flag_value_string(subcommand, "name");
      const char *github = optly_flag_value_string(subcommand, "github");
      return build_exit(bootstrap(&options, name, github, optly_flag_value_bool(subcommand, "stblib")));
    }

    if (optly_is_command(subcommand, "release")) {
      return build_exit(release(&options, subcommand));
    }

    if (optly_is_command(subcommand, "toc")) {
      return build_exit(update_toc(&options));
    }

    if (optly_is_command(subcommand, "clean")) {
      return build_exit(clean(&options));
    }

    if (optly_is_command(subcommand, "coffee")) {
      coffee();
      return BUILD_EXIT_OK;
    }

    /* CHANGEME: handle project-specific commands declared in command.commands.
     * Example after adding the nginx command above:
     *
     * if (optly_is_command(subcommand, "nginx")) {
     *   char *args[] = {"systemctl", (char *)optly_flag_value_string(subcommand, "action"), "nginx", NULL};
     *   return build_exit(run_command(args, options.dry_run) == 0);
     * }
     */

    LOG_FATAL("Unhandled command: %s", subcommand->name);
    return BUILD_EXIT_FAILED;
  }

  if (!build_begin(&options)) {
    return build_end(&options, false);
  }

  // CHANGEME: your targets.
  bool ok = true;

  if (is_fs("src", FS_DIR)) {
    ok &= build_dir(&options, "src");
  }

  ok &= build_children(&options, "examples");

  // Other recipes:
  // ok &= build_dir(&options, "src", "app", .flags = (const char *const[]){"-lm", NULL});
  // ok &= build_file(&options, "app.c");

  if (ok) {
    /* CHANGEME: add project-specific steps after a successful build. */
  }

  return build_end(&options, ok);
}

/*
License: build.c:
   ------------------------------------------------------------------------------
   This software is available under 2 licenses -- choose whichever you prefer.
   ------------------------------------------------------------------------------
   ALTERNATIVE A - MIT License
   Copyright (c) 2026 Nikita Chulkov nikita_chul@mail.ru
   Permission is hereby granted, free of charge, to any person obtaining a copy of
   this software and associated documentation files (the "Software"), to deal in
   the Software without restriction, including without limitation the rights to
   use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
   of the Software, and to permit persons to whom the Software is furnished to do
   so, subject to the following conditions:
   The above copyright notice and this permission notice shall be included in all
   copies or substantial portions of the Software.
   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
   SOFTWARE.
   ------------------------------------------------------------------------------
   ALTERNATIVE B - Public Domain (www.unlicense.org)
   This is free and unencumbered software released into the public domain.
   Anyone is free to copy, modify, publish, use, compile, sell, or distribute this
   software, either in source code form or as a compiled binary, for any purpose,
   commercial or non-commercial, and by any means.
   In jurisdictions that recognize copyright laws, the author or authors of this
   software dedicate any and all copyright interest in the software to the public
   domain. We make this dedication for the benefit of the public at large and to
   the detriment of our heirs and successors. We intend this dedication to be an
   overt act of relinquishment in perpetuity of all present and future rights to
   this software under copyright law.
   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
   AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
   ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
   WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
   ------------------------------------------------------------------------------

License: optly:
   ------------------------------------------------------------------------------
   This software is available under 2 licenses -- choose whichever you prefer.
   ------------------------------------------------------------------------------
   ALTERNATIVE A - MIT License
   Copyright (c) 2026 Nikita Chulkov nikita_chul@mail.ru
   Permission is hereby granted, free of charge, to any person obtaining a copy of
   this software and associated documentation files (the "Software"), to deal in
   the Software without restriction, including without limitation the rights to
   use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
   of the Software, and to permit persons to whom the Software is furnished to do
   so, subject to the following conditions:
   The above copyright notice and this permission notice shall be included in all
   copies or substantial portions of the Software.
   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
   SOFTWARE.
   ------------------------------------------------------------------------------
   ALTERNATIVE B - Public Domain (www.unlicense.org)
   This is free and unencumbered software released into the public domain.
   Anyone is free to copy, modify, publish, use, compile, sell, or distribute this
   software, either in source code form or as a compiled binary, for any purpose,
   commercial or non-commercial, and by any means.
   In jurisdictions that recognize copyright laws, the author or authors of this
   software dedicate any and all copyright interest in the software to the public
   domain. We make this dedication for the benefit of the public at large and to
   the detriment of our heirs and successors. We intend this dedication to be an
   overt act of relinquishment in perpetuity of all present and future rights to
   this software under copyright law.
   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
   AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
   ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
   WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
   ------------------------------------------------------------------------------
*/
