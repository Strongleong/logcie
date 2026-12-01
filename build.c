/*
 * build.c
 *
 * Bootstrap: cc -o build build.c
 * Run:       ./build [options]
 *
 * Crappy C/C++ build system that I build myself.
 *
 * Configure targets in main():
 *
 *   build_dir(&options, "src", "app");       // All sources -> one target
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
#define BUILD_COMMAND_MAX 8192
#define BUILD_MAX_ENTRIES 256
#define BUILD_MAX_SOURCES 64
#define BUILD_MAX_FLAGS   64
#define BUILD_MAX_ARGS    256
#define BUILD_MAX_TARGETS 256

#define BUILD_DEFAULT_CC             "clang"
#define BUILD_DEFAULT_CXX            "clang++"
#define BUILD_DEFAULT_OUTDIR         "out"
#define BUILD_DEFAULT_TSPEC_RUNNER   "strum"
#define BUILD_GCC_CLANG_C_STANDARD   "c99"
#define BUILD_GCC_CLANG_CPP_STANDARD "c++11"

static const char *const build_gcc_clang_common_flags[]  = {"-Wall", "-Wextra", NULL};
static const char *const build_gcc_clang_release_flags[] = {"-O3", NULL};
static const char *const build_gcc_clang_debug_flags[]   = {"-O0", "-g3", NULL};
static const char *const build_gcc_clang_include_flags[] = {"-I.", "-I./libs", NULL};

static const char *const build_msvc_common_flags[]  = {"/nologo", "/W4", NULL};
static const char *const build_msvc_release_flags[] = {"/O2", NULL};
static const char *const build_msvc_debug_flags[]   = {"/Od", "/Zi", NULL};
static const char *const build_msvc_include_flags[] = {"/I.", "/I./libs", NULL};

typedef enum BuildLogLevel {
  BUILD_LOG_TRACE,
  BUILD_LOG_DEBUG,
  BUILD_LOG_VERBOSE,
  BUILD_LOG_INFO,
  BUILD_LOG_WARN,
  BUILD_LOG_ERROR,
  BUILD_LOG_FATAL
} BuildLogLevel;

// CHANGEME: Colors of logging levels

static const char *const build_log_levels[] = {
  "\x1b[90;20mTRACE\x1b[0m",
  "\x1b[90;20mDEBUG\x1b[0m",
  "\x1b[90;20mVERBOSE\x1b[0m",
  "\x1b[36;20mINFO\x1b[0m",
  "\x1b[33;20mWARN\x1b[0m",
  "\x1b[31;20mERROR\x1b[0m",
  "\x1b[31;1mFATA\x1b[0mL"
};

static void build_log(BuildLogLevel level, const char *format, ...) {
  FILE *stream = level >= BUILD_LOG_WARN ? stderr : stdout;

  fprintf(stream, "\x1b[90;20m[BUILD]\x1b[0m %-18s", build_log_levels[level]);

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

// start of optly.h (https://github.com/strongleong/optly)
#define OPTLY_MAX_POSITIONALS    64
#define OPTLY_FLAG_BUFFER_LENGTH 256
#define OPTLY_MAX_ERRORS         32
#define OPTLY_HELP_SHORT_FLAG    'h'
#define OPTLY_NO_EXIT
#define OPTLY_GEN_HELP_FLAG
#define OPTLY_NO_AUTO_HELP
#define OPTLY_LOG(level, ...) build_log(BUILD_LOG_##level, __VA_ARGS__)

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

#define OPTLY_NULL_FLAG       {.fullname = NULL, .shortname = 0, .value = {.as_int64 = 0}, .type = 0}
#define OPTLY_NULL_COMMAND    {.name = NULL, .flags = NULL}
#define OPTLY_NULL_POSITIONAL {.name = NULL}
// NOTE: Forcing designated initializer for automatically zero-initializing missing fields
#define optly_flag(name, ...) \
  {                           \
    .fullname = (name),       \
    __VA_ARGS__,              \
    .present = false          \
  }

#define optly_command(namme, ...) \
  {                               \
    .name = (namme),              \
    __VA_ARGS__                   \
  }

#define optly_flags(...)         \
  (OptlyFlag[]) {                \
    __VA_ARGS__, OPTLY_NULL_FLAG \
  }
#define optly_commands(...)         \
  (OptlyCommand[]) {                \
    __VA_ARGS__, OPTLY_NULL_COMMAND \
  }

#define optly_positional(namme, ...) \
  {                                  \
    .name = (namme),                 \
    __VA_ARGS__                      \
  }
#define optly_positionals(...)         \
  (OptlyPositional[]) {                \
    __VA_ARGS__, OPTLY_NULL_POSITIONAL \
  }

#define optly_flag_bool(name, ...)   optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_BOOL)
#define optly_flag_char(name, ...)   optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_CHAR)
#define optly_flag_string(name, ...) optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_STRING)
#define optly_flag_int8(name, ...)   optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_INT8)
#define optly_flag_int16(name, ...)  optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_INT16)
#define optly_flag_int32(name, ...)  optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_INT32)
#define optly_flag_int64(name, ...)  optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_INT64)
#define optly_flag_uint8(name, ...)  optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_UINT8)
#define optly_flag_uint16(name, ...) optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_UINT16)
#define optly_flag_uint32(name, ...) optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_UINT32)
#define optly_flag_uint64(name, ...) optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_UINT64)
#define optly_flag_float(name, ...)  optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_FLOAT)
#define optly_flag_double(name, ...) optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_DOUBLE)
#define optly_flag_enum(name, ...)   optly_flag(name, __VA_ARGS__, .type = OPTLY_TYPE_ENUM)

#define optly_enum_values(default, ...) \
  .value.as_enum = (char *[]) {         \
    default, __VA_ARGS__, NULL          \
  }
static inline bool optly_is_flag_null(const OptlyFlag *flag) {
  return flag == NULL || (flag->fullname == NULL && flag->shortname == 0);
}

static inline bool optly_is_command_null(const OptlyCommand *cmd) {
  return cmd == NULL || cmd->name == NULL;
}

static OptlyFlag optly_builtin_flags[] = {
#ifdef OPTLY_GEN_HELP_FLAG
  {
    .fullname    = "help",
    .shortname   = OPTLY_HELP_SHORT_FLAG,
    .description = "Show this message",
    .type        = OPTLY_TYPE_BOOL,
  },
#endif
#ifdef OPTLY_GEN_VERSION_FLAG
  {
    .fullname    = "version",
    .shortname   = OPTLY_VERSION_SHORT_FLAG,
    .description = "Show version",
    .type        = OPTLY_TYPE_BOOL,
  },
#endif
  OPTLY_NULL_FLAG,
};

static bool optly_has_builtin_flags(void) {
  return !optly_is_flag_null(optly_builtin_flags);
}

#define SHIFT_ARG(argv, argc) (++(argv), --(argc))

static void optly_push_error(OptlyErrors *errs, OptlyErrorKind err, const char *arg) {
  if (!errs) {
    return;
  }

  if (errs->count < OPTLY_MAX_ERRORS) {
    errs->items[errs->count++] = (OptlyError){err, arg};
  }
}

#ifdef OPTLY_NO_EXIT
#define OPTLY_EXIT(errs, code)
#else
#define OPTLY_EXIT(errs, code) \
  do { exit(code); } while (0)
#endif
static bool optly_has_flags(OptlyCommand *cmd) {
  return cmd && (optly_has_builtin_flags() || (cmd->flags && !optly_is_flag_null(cmd->flags)));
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

static void optly_usage_signature(OptlyCommand *cmd) {
  fprintf(stderr, "Usage: %s", cmd->name);

  if (optly_has_flags(cmd))
    fprintf(stderr, " [FLAGS]");

  if (optly_has_positionals(cmd))
    optly_usage_positionals_signature(cmd->positionals);

  if (optly_has_commands(cmd))
    fprintf(stderr, " <COMMAND>");

  fprintf(stderr, "\n");
}

static const uint8_t type_name_pad = 8;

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

static size_t optly_flag_print_width(OptlyFlag *flags) {
  size_t max = 0;

  for (OptlyFlag *flag = flags; !optly_is_flag_null(flag); flag++) {
    size_t len = 0;

    if (flag->shortname) {
      len += 2;
    }

    if (flag->fullname) {
      len += strlen(flag->fullname) + 3;
    }

    if (len > max) {
      max = len;
    }
  }

  for (OptlyFlag *flag = optly_builtin_flags; !optly_is_flag_null(flag); flag++) {
    size_t len = (flag->shortname ? 2 : 0) + (flag->fullname ? strlen(flag->fullname) + 3 : 0);
    if (len > max) max = len;
  }

  return max;
}

static void optly_print_default_value(OptlyFlag *flag) {
  if (flag->type == OPTLY_TYPE_BOOL) return;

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

#ifdef OPTLY_GEN_HELP_COMMAND
  fprintf(stderr, "  %-*s  %s\n", (int)pad, "help", "Show help for command");
#endif

#ifdef OPTLY_GEN_VERSION_COMMAND
  fprintf(stderr, "  %-*s  %s\n", (int)pad, "version", "Show app version");
#endif
}

static void optly_usage_flags(OptlyFlag *flags) {
  if (!flags && !optly_has_builtin_flags()) return;

  fprintf(stderr, "\nFLAGS\n");

  size_t pad = optly_flag_print_width(flags);

  for (OptlyFlag *flag = flags; !optly_is_flag_null(flag); flag++) {
    char buf[OPTLY_FLAG_BUFFER_LENGTH + 16];

    // const char *type = optly_flag_type_name(flag->type);
    char type_buf[OPTLY_FLAG_BUFFER_LENGTH];

    if (flag->type == OPTLY_TYPE_ENUM && flag->value.as_enum) {
      char **vals = flag->value.as_enum;

      size_t offset = 0;
      offset += snprintf(type_buf + offset, sizeof(type_buf) - offset, "[");

      for (char **v = vals + 1; *v; v++) {
        offset += snprintf(type_buf + offset, sizeof(type_buf) - offset, "%s", *v);
        if (*(v + 1)) {
          offset += snprintf(type_buf + offset, sizeof(type_buf) - offset, "|");
        }
      }

      snprintf(type_buf + offset, sizeof(type_buf) - offset, "]");
    } else {
      snprintf(type_buf, sizeof(type_buf), "%s", optly_flag_type_name(flag->type));
    }

    const char *type = type_buf;

    if (flag->shortname && flag->fullname) {
      snprintf(buf, sizeof(buf), "-%c --%s %s", flag->shortname, flag->fullname, type);
    } else if (flag->fullname) {
      snprintf(buf, sizeof(buf), "--%s %s", flag->fullname, type);
    } else {
      snprintf(buf, sizeof(buf), "-%c %s", flag->shortname, type);
    }

    fprintf(stderr, "  %-*s  %s", (int)pad + type_name_pad, buf, flag->description ? flag->description : "");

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
  }

#ifdef OPTLY_GEN_HELP_FLAG
  fprintf(stderr, "\n  -%c --help  Show this message\n", OPTLY_HELP_SHORT_FLAG);
#endif

#ifdef OPTLY_GEN_VERSION_FLAG
  fprintf(stderr, "  -%c --version  Show version\n", OPTLY_VERSION_SHORT_FLAG);
#endif
}

static void optly_usage_positionals(OptlyPositional *pos) {
  if (!pos) return;

  fprintf(stderr, "\nPOSITIONAL ARGUMENTS\n");

  for (; pos->name; pos++) {
    if (pos->max == 0) {
      fprintf(stderr, "  %s  (%zu.. values)\n", pos->name, pos->min);
    } else {
      fprintf(stderr, "  %s  (%zu..%zu values)\n", pos->name, pos->min, pos->max);
    }
  }
}

static void optly_usage(OptlyCommand *command) {
  if (command->description) {
    fprintf(stderr, "%s\n\n", command->description);
  }

  optly_usage_signature(command);

  optly_usage_commands_list(command->commands);
  optly_usage_positionals(command->positionals);
  optly_usage_flags(command->flags);

#ifdef OPTLY_GET_HELP_COMMAND
  fprintf(stderr, "\nRun '%s help <command>' for more information.\n", command->name);
#endif
}
static bool optly_flag_matches(const char *arg, const OptlyFlag *flag) {
  bool is_short = arg[1] != '-';

  return (!is_short && strcmp(arg + 2, flag->fullname) == 0) ||
         (is_short && (arg[1] == flag->shortname));
}

/**
 * Find a flag by argument.
 */
static OptlyFlag *optly_find_flag(const char *arg, OptlyFlag *flags) {
  for (OptlyFlag *f = optly_builtin_flags; !optly_is_flag_null(f); f++) {
    if (optly_flag_matches(arg, f)) {
      return f;
    }
  }

  for (OptlyFlag *f = flags; !optly_is_flag_null(f); f++) {
    if (optly_flag_matches(arg, f)) {
      return f;
    }
  }

  return NULL;
}

static void optly_flag_set_value(OptlyFlag *flag, char *value, OptlyErrors *errs) {
  assert(flag);

  if (flag->type != OPTLY_TYPE_BOOL && !value) {
    OPTLY_LOG(FATAL, "Flag --%s requires value", flag->fullname);
    optly_push_error(errs, OPTLY_ERR_MISSING_VALUE, flag->fullname);
    return;
  }

  if (flag->type != OPTLY_TYPE_ENUM) {
    flag->value.as_int64 = 0;
  }

  char *end = "";

  switch (flag->type) {
    case OPTLY_TYPE_CHAR:   flag->value.as_char = *value; break;
    case OPTLY_TYPE_STRING: flag->value.as_string = value; break;
    case OPTLY_TYPE_INT8:   flag->value.as_int8 = (int8_t)strtoll(value, &end, 10); break;
    case OPTLY_TYPE_INT16:  flag->value.as_int16 = (int16_t)strtoll(value, &end, 10); break;
    case OPTLY_TYPE_INT32:  flag->value.as_int32 = (int32_t)strtoll(value, &end, 10); break;
    case OPTLY_TYPE_INT64:  flag->value.as_int64 = (int64_t)strtoll(value, &end, 10); break;
    case OPTLY_TYPE_UINT8:  flag->value.as_uint8 = (uint8_t)strtoull(value, &end, 10); break;
    case OPTLY_TYPE_UINT16: flag->value.as_uint16 = (uint16_t)strtoull(value, &end, 10); break;
    case OPTLY_TYPE_UINT32: flag->value.as_uint32 = (uint32_t)strtoull(value, &end, 10); break;
    case OPTLY_TYPE_UINT64: flag->value.as_uint64 = (uint64_t)strtoull(value, &end, 10); break;
    case OPTLY_TYPE_FLOAT:  flag->value.as_float = (float)strtof(value, &end); break;
    case OPTLY_TYPE_DOUBLE: flag->value.as_double = (double)strtod(value, &end); break;
    case OPTLY_TYPE_BOOL:   flag->value.as_bool = true; break;
    case OPTLY_TYPE_ENUM:   {
      char **vals  = flag->value.as_enum;
      bool   valid = false;

      for (char **v = vals + 1; *v; v++) {
        if (strcmp(*v, value) == 0) {
          valid = true;
          break;
        }
      }

      if (!valid) {
        OPTLY_LOG(ERROR, "Invalid enum value '%s' for --%s", value, flag->fullname);
        optly_push_error(errs, OPTLY_ERR_INVALID_VALUE, value);
        return;
      }

      flag->value.as_enum[0] = value;
      break;
    }
  }

  if (*end != '\0') {
    OPTLY_LOG(ERROR, "Argument '%s' is not a number (%s)", flag->fullname, value);
    optly_push_error(errs, OPTLY_ERR_INVALID_VALUE, value);
    return;
  }

  flag->present = true;
}

#if defined(OPTLY_GEN_HELP_FLAG) && !defined(OPTLY_NO_AUTO_HELP)
static bool optly_is_help_flag(char *arg) {
  return strcmp(arg, "--help") == 0 ||
         (arg[0] == '-' && arg[1] == OPTLY_HELP_SHORT_FLAG && arg[2] == '\0') ||
         (arg[0] == '-' && arg[1] != '-' && arg[2] != '\0' &&
          strchr(arg + 1, OPTLY_HELP_SHORT_FLAG) != NULL);
}
#endif

#if defined(OPTLY_GEN_VERSION_FLAG) && !defined(OPTLY_NO_AUTO_VERSION)
static bool optly_is_version_flag(const char *arg) {
  return strcmp(arg, "--version") == 0 ||
         (arg[0] == '-' && arg[1] == OPTLY_VERSION_SHORT_FLAG && arg[2] == '\0') ||
         (arg[0] == '-' && arg[1] != '-' && arg[2] != '\0' &&
          strchr(arg + 1, OPTLY_VERSION_SHORT_FLAG) != NULL);
}
#endif

static void optly_parse_batch_flags(char ***argv_ptr, int *argc_ptr, OptlyFlag *flags, OptlyErrors *errs) {
  char **argv = *argv_ptr;
  int    argc = *argc_ptr;
  char  *arg  = *argv;

  if (strchr(arg, '=') != NULL) {
    return;
  }

  for (char *c = &arg[1]; *c; c++) {
    char sarg[3];
    snprintf(sarg, sizeof(sarg), "-%c", *c);

    OptlyFlag *flag = optly_find_flag(sarg, flags);

    if (!flag) {
      OPTLY_LOG(WARN, "Unknown short flag: %s", sarg);
      optly_push_error(errs, OPTLY_ERR_UNKNOWN_FLAG, sarg);

      continue;
    }

    if (flag->type != OPTLY_TYPE_BOOL) {
      if (c[1] != '\0') {
        OPTLY_LOG(WARN, "cannot batch non-boolean flags (invalid flag in %s)", sarg);
        optly_push_error(errs, OPTLY_ERR_BATCH_NON_BOOL, &flag->shortname);
        continue;
      }

      if (argc <= 1) {
        OPTLY_LOG(WARN, "No value for flag %s", sarg);
        optly_push_error(errs, OPTLY_ERR_MISSING_VALUE, flag->fullname);
        break;
      }

      SHIFT_ARG(argv, argc);
      optly_flag_set_value(flag, *argv, errs);
      break;
    }

    flag->value.as_bool = true;
    flag->present       = true;
  }

  *argv_ptr = argv;
  *argc_ptr = argc;
}
static void optly_parse_long_flags(char ***argv_ptr, int *argc_ptr, OptlyFlag *flags, OptlyErrors *errs) {
  char **argv = *argv_ptr;
  int    argc = *argc_ptr;

  if (!argv || argc <= 0 || !*argv) {
    return;
  }

  char *arg = *argv;

  char *value = NULL;
  char *eq    = strchr(arg, '=');
  char  tmp[OPTLY_FLAG_BUFFER_LENGTH];

  if (eq) {
    size_t len = strlen(arg);

    if (len >= sizeof(tmp)) {
      len = sizeof(tmp) - 1;
    }

    memcpy(tmp, arg, len);

    tmp[len]  = '\0';
    char *eq2 = strchr(tmp, '=');

    // NOTE: a flag name longer than the buffer is truncated before its '=',
    // so the copy may not contain one even though the argument did.
    if (!eq2) {
      OPTLY_LOG(WARN, "Unknown flag: %s", *argv);
      optly_push_error(errs, OPTLY_ERR_UNKNOWN_FLAG, *argv);
      return;
    }

    *eq2 = '\0';

    arg   = tmp;
    value = eq + 1;
  }

  OptlyFlag *flag = optly_find_flag(arg, flags);

  if (!flag) {
    OPTLY_LOG(WARN, "Unknown flag: %s", arg);
    // NOTE: We can't save arg for later because it can point to local tmp (if arg was in form --flag=value)
    optly_push_error(errs, OPTLY_ERR_UNKNOWN_FLAG, *argv);
    return;
  }

  flag->present = true;

  if (!value && flag->type != OPTLY_TYPE_BOOL && argv[1] && argv[1][0] != '-') {
    value = argv[1];
    SHIFT_ARG(argv, argc);
  }

  optly_flag_set_value(flag, value, errs);

  *argv_ptr = argv;
  *argc_ptr = argc;
}

/**
 * Parse flags from argv.
 */
static void optly_parse_flags(char ***argv_ptr, int *argc_ptr, OptlyFlag *flags, OptlyErrors *errs) {
  char **argv = *argv_ptr;
  int    argc = *argc_ptr;

  if (!argv || argc <= 0 || !*argv) {
    return;
  }

  char *arg = *argv;

  bool is_batch_short = (arg[0] == '-' && arg[1] != '-' && strlen(arg) > 2) && arg[2] != '=';

  if (is_batch_short) {
    optly_parse_batch_flags(argv_ptr, argc_ptr, flags, errs);
  } else {
    optly_parse_long_flags(argv_ptr, argc_ptr, flags, errs);
  }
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

  for (size_t i = pos_count - 1; i > 1; i--) {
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

static void optly_validate_flags(OptlyCommand *cmd, OptlyErrors *errs) {
  for (OptlyFlag *flag = cmd->flags; !optly_is_flag_null(flag); flag++) {
    if (flag->required && !flag->present) {
      OPTLY_LOG(ERROR, "Required flag '--%s' is not present", flag->fullname);
      optly_push_error(errs, OPTLY_ERR_MISSING_REQUIRED, flag->fullname);
    }
  }
}

static void optly_validate_positionals(OptlyCommand *cmd, OptlyErrors *errs) {
  if (!cmd->positionals) {
    return;
  }

  bool infinite_found = false;

  for (OptlyPositional *pos = cmd->positionals; pos->name; pos++) {
    if (pos->max == 0) {
      if (infinite_found) {
        OPTLY_LOG(FATAL, "Positional '%s' allows infinite values, but another variadic positional already exists", pos->name);
        optly_push_error(errs, OPTLY_ERR_DUPLICATE_VARIADIC, pos->name);
        OPTLY_EXIT(&errs, OPTLY_ERR_DUPLICATE_VARIADIC);
      }

      infinite_found = true;
    }

    if (pos->count < pos->min) {
      OPTLY_LOG(ERROR, "Not enough values for positional '%s'", pos->name);
      optly_push_error(errs, OPTLY_ERR_POSITIONAL_TOO_FEW, pos->name);
    }

    if (pos->max != 0 && pos->count > pos->max) {
      OPTLY_LOG(ERROR, "Too many values for positional '%s'", pos->name);
      optly_push_error(errs, OPTLY_ERR_POSITIONAL_TOO_MANY, pos->name);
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
static char *optly_flag_value_string(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_string : "";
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
  OptlyErrors errs = {0};

  for (OptlyFlag *flag = optly_builtin_flags; !optly_is_flag_null(flag); flag++) {
    flag->present       = false;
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

#if defined(OPTLY_GEN_HELP_FLAG) && !defined(OPTLY_NO_AUTO_HELP)
    if (optly_is_help_flag(arg)) {
      optly_usage(current_cmd);
      exit(0);
    }
#endif

#if defined(OPTLY_GEN_VERSION_FLAG) && !defined(OPTLY_NO_AUTO_VERSION)
    if (optly_is_version_flag(arg)) {
      fprintf(stderr, "%s: %s\n", main_cmd->name, version);
      exit(0);
    }
#endif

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
      if (current_cmd->flags || optly_has_builtin_flags()) {
        optly_parse_flags(&argv, &argc, current_cmd->flags, &errs);
      } else {
        // '--flag' argument is positional if no flags defined
        optly_push_positional(current_cmd, arg);
      }

      SHIFT_ARG(argv, argc);
      continue;
    }

    OptlyCommand *cmd = optly_parse_command(arg, current_cmd->commands);

#ifdef OPTLY_GEN_HELP_COMMAND
    if (strcmp(arg, "help") == 0) {
      SHIFT_ARG(argv, argc);

      OptlyCommand *target = current_cmd;

      if (argc > 0) {
        OptlyCommand *tmp = optly_parse_command(*argv, current_cmd->commands);
        if (!tmp) {
          OPTLY_LOG(ERROR, "Unknown command: %s", *argv);
          optly_push_error(&errs, OPTLY_ERR_UNKNOWN_COMMAND, *argv);
          OPTLY_EXIT(&errs, OPTLY_ERR_UNKNOWN_COMMAND);
        }

        target = tmp;
      }

      optly_usage(target);
      exit(0);
    }
#endif

#ifdef OPTLY_GEN_VERSION_COMMAND
    if (strcmp(arg, "version") == 0) {
      fprintf(stderr, "%s: %s\n", main_cmd->name, version);
      exit(0);
    }
#endif

    if (cmd) {
      current_cmd->next_command = cmd;
      current_cmd               = current_cmd->next_command;
    } else {
      if (current_cmd->positionals) {
        optly_push_positional(current_cmd, arg);
      } else {
        OPTLY_LOG(ERROR, "Unknown command %s", arg);
        optly_push_error(&errs, OPTLY_ERR_UNKNOWN_COMMAND, arg);
      }
    }

    SHIFT_ARG(argv, argc);
  }

  bool skip_validation = false;

#if defined(OPTLY_GEN_HELP_FLAG) && defined(OPTLY_NO_AUTO_HELP)
  {
    const OptlyFlag *flag = optly_get_flag(main_cmd, "help");
    skip_validation       = flag && flag->present;
  }
#endif

#if defined(OPTLY_GEN_VERSION_FLAG) && defined(OPTLY_NO_AUTO_VERSION)
  {
    const OptlyFlag *flag = optly_get_flag(main_cmd, "version");
    skip_validation       = skip_validation || (flag && flag->present);
  }
#endif

  if (!skip_validation) {
    for (OptlyCommand *cmd = main_cmd; cmd; cmd = cmd->next_command) {
      optly_validate_flags(cmd, &errs);
      optly_validate_positionals(cmd, &errs);
    }
  }

  current_cmd->next_command = NULL;

#ifndef OPTLY_NO_EXIT
  if (errs.count > 0) {
#ifdef OPTLY_USAGE_ON_ERROR
    optly_usage(current_cmd);
#endif
    exit(EXIT_FAILURE);
  }
#endif

  return errs;
}

// end of optly.h

// start of platform-specific code
#ifdef _WIN32
#define PATH_SEP          "\\"
#define EXE_SUFFIX        ".exe"
#define BUILD_SELF_TEMP   ".\\build.new.exe"
#define BUILD_SELF_BINARY ".\\build.exe"
#else
#define PATH_SEP   "/"
#define EXE_SUFFIX ""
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
#ifdef _WIN32
  return _mkdir(path);
#else
  return mkdir(path, 0755);
#endif
}

static int process_run(char *const argv[]) {
  fflush(stdout);
  fflush(stderr);

#ifdef _WIN32
  intptr_t status = _spawnvp(_P_WAIT, argv[0], (const char *const *)argv);

  if (status == -1) {
    return -1;
  }

  return (int)status;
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

static bool process_exec(const char *path, char **argv) {
#ifdef _WIN32
  argv[0] = (char *)path;
  _execvp(path, (const char *const *)argv);
#else
  (void)path;
  execvp(argv[0], argv);
#endif

  return false;
}

static const char *self_rebuild_output(const char *running_binary) {
#ifdef _WIN32
  const char *base  = strrchr(running_binary, '\\');
  const char *slash = strrchr(running_binary, '/');

  if (slash != NULL && (base == NULL || slash > base)) {
    base = slash;
  }

  if (base != NULL) {
    base++;
  } else {
    base = running_binary;
  }

  return strcmp(base, BUILD_SELF_TEMP) == 0 ? BUILD_SELF_BINARY : BUILD_SELF_TEMP;
#else
  return running_binary;
#endif
}

static bool process_replace_self(const char *path, int argc, char **argv) {
#ifdef _WIN32
  char *restart_argv[BUILD_MAX_ARGS];

  if (argc >= BUILD_MAX_ARGS) {
    errno = E2BIG;
    return false;
  }

  restart_argv[0] = (char *)path;

  for (int i = 1; i < argc; i++) {
    restart_argv[i] = argv[i];
  }

  restart_argv[argc] = NULL;
  return process_exec(path, restart_argv);
#else
  (void)path;
  (void)argc;
  return process_exec(argv[0], argv);
#endif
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
#ifdef _WIN32
  WIN32_FILE_ATTRIBUTE_DATA source_data;
  WIN32_FILE_ATTRIBUTE_DATA binary_data;

  if (!GetFileAttributesExA(source, GetFileExInfoStandard, &source_data)) {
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

static const char *debug_sanitizer(bool thread_sanitizer) {
#ifdef _WIN32
  (void)thread_sanitizer;
  return NULL;
#else
  return thread_sanitizer ? "-fsanitize=thread" : "-fsanitize=address";
#endif
}

static bool path_join(char *out, size_t cap, const char *left, const char *right) {
  size_t      len       = strlen(left);
  const char *separator = PATH_SEP;

  if (len > 0 && (left[len - 1] == '/' || left[len - 1] == '\\')) {
    separator = "";
  }

  int n = snprintf(out, cap, "%s%s%s", left, separator, right);
  return n >= 0 && (size_t)n < cap;
}

static int list_dir(const char *path, DirEntry *entries) {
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

#define build_dir(options_, source_dir_, output_name_, ...) \
  build_dir_impl((options_), (BuildDirParams){.source_dir = (source_dir_), .output_name = (output_name_), __VA_ARGS__})

#define build_file(options_, source_file_, ...) \
  build_file_impl((options_), (BuildFileParams){.source_file = (source_file_), __VA_ARGS__})

#define build_children(options_, source_dir_, ...) \
  build_children_impl((options_), (BuildChildrenParams){.source_dir = (source_dir_), __VA_ARGS__})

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
  bool        silent;
  bool        dry_run;
  bool        thread_sanitizer;
} BuildOptions;

typedef struct BuildCommand {
  char  *args[BUILD_MAX_ARGS];
  size_t count;
} BuildCommand;

static char   built_names[BUILD_MAX_TARGETS][BUILD_NAME_MAX];
static size_t built_count;

static bool command_add(BuildCommand *command, const char *arg) {
  if (command->count >= BUILD_MAX_ARGS - 1) {
    LOG_ERROR("Too many command arguments");
    return false;
  }

  command->args[command->count++] = (char *)arg;
  command->args[command->count]   = NULL;
  return true;
}

static bool command_add_many(BuildCommand *command, const char *const *args) {
  for (const char *const *arg = args; *arg != NULL; arg++) {
    if (!command_add(command, *arg)) {
      return false;
    }
  }

  return true;
}

static bool compiler_uses_msvc_options(const char *compiler) {
  const char *name = compiler;

  for (const char *p = compiler; *p; p++) {
    if (*p == '/' || *p == '\\') {
      name = p + 1;
    }
  }

  return strcmp(name, "cl") == 0 ||
         strcmp(name, "cl.exe") == 0 ||
         strcmp(name, "clang-cl") == 0 ||
         strcmp(name, "clang-cl.exe") == 0;
}

static bool build_command_gcc_clang(BuildCommand *command, const char *compiler, BuildLanguage language, const BuildOptions *options, const char *output, const char *const sources[]) {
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

    const char *sanitizer = debug_sanitizer(options->thread_sanitizer);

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
  const char *standard_flag = language == BUILD_CPP ? "/std:c++14" : "/std:c11";

  const char *const *optimization_flags =
    options->debug
      ? build_msvc_debug_flags
      : build_msvc_release_flags;

  return command_add(command, compiler) &&
         command_add(command, standard_flag) &&
         command_add_many(command, build_msvc_common_flags) &&
         command_add_many(command, optimization_flags) &&
         command_add_many(command, build_msvc_include_flags) &&
         command_add_many(command, sources) &&
         command_add(command, "/Fe:") &&
         command_add(command, output);
}

static bool build_command(BuildCommand *command, const char *compiler, BuildLanguage language, const BuildOptions *options, const char *output, const char *const sources[]) {
  if (compiler_uses_msvc_options(compiler)) {
    return build_command_msvc(command, compiler, language, options, output, sources);
  }

  return build_command_gcc_clang(command, compiler, language, options, output, sources);
}

static bool format_command(char *out, size_t cap, char *const argv[]) {
  size_t len = 0;

  for (size_t i = 0; argv[i] != NULL; i++) {
    const char *arg   = argv[i];
    bool        quote = strpbrk(arg, " \t\"\\") != NULL;

    if (i > 0) {
      if (len + 1 >= cap) {
        return false;
      }

      out[len++] = ' ';
    }

    if (quote) {
      if (len + 1 >= cap) {
        return false;
      }

      out[len++] = '"';
    }

    for (const char *p = arg; *p != '\0'; p++) {
      if (quote && (*p == '"' || *p == '\\')) {
        if (len + 1 >= cap) {
          return false;
        }

        out[len++] = '\\';
      }

      if (len + 1 >= cap) {
        return false;
      }

      out[len++] = *p;
    }

    if (quote) {
      if (len + 1 >= cap) {
        return false;
      }

      out[len++] = '"';
    }
  }

  if (len >= cap) {
    return false;
  }

  out[len] = '\0';
  return true;
}

static int run_command(char *const argv[], bool silent, bool dry_run) {
  char text[BUILD_COMMAND_MAX];

  if (!silent || dry_run) {
    if (format_command(text, sizeof(text), argv)) {
      LOG_INFO("+ %s", text);
    } else {
      LOG_WARN("Command is too long to format for logging");
    }
  }

  if (dry_run) {
    return 0;
  }

  int status = process_run(argv);

  if (status != 0) {
    if (format_command(text, sizeof(text), argv)) {
      LOG_ERROR("Command failed (%d): %s", status, text);
    } else {
      LOG_ERROR("Command failed with status %d", status);
    }
  }

  return status;
}

static bool ensure_outdir(const char *path) {
  if (is_fs(path, FS_DIR)) {
    return true;
  }

  if (is_fs(path, FS_EXISTS)) {
    LOG_ERROR("Output path exists but is not a directory: %s", path);
    return false;
  }

  if (make_dir(path) != 0 && !is_fs(path, FS_DIR)) {
    LOG_ERROR("Could not create output directory %s: %s", path, strerror(errno));
    return false;
  }

  return true;
}

static bool register_target(const char *name) {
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
  return true;
}

static int read_flags(const char *path, char *storage, size_t cap, char **flags) {
  FILE *file = fopen(path, "rb");

  if (file == NULL) {
    if (errno == ENOENT) {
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

  return count;
}

static bool compile_sources(const BuildOptions *options, const char *output_name, BuildLanguage language, const char *const sources[], const char *const flags[], const char *flags_file) {
  if (!register_target(output_name)) {
    return false;
  }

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

  return run_command(command.args, options->silent, options->dry_run) == 0;
}

static bool source_language(const char *name, BuildLanguage *language) {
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

/* Basic building blocks for custom build functions. */
bool build_sources_add_file(BuildSources *sources, const char *source_file) {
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
  return true;
}

bool build_sources_add_dir(BuildSources *sources, const char *source_dir) {
  DirEntry entries[BUILD_MAX_ENTRIES];
  int      count = list_dir(source_dir, entries);

  if (count < 0) {
    return false;
  }

  qsort(entries, (size_t)count, sizeof(entries[0]), compare_dir_entries);

  for (int i = 0; i < count; i++) {
    char path[BUILD_PATH_MAX];

    if (!path_join(path, sizeof(path), source_dir, entries[i].name)) {
      LOG_ERROR("Path is too long: %s/%s", source_dir, entries[i].name);
      return false;
    }

    if (entries[i].dir) {
      if (!build_sources_add_dir(sources, path)) {
        return false;
      }
    } else if (entries[i].file) {
      BuildLanguage language;

      if (source_language(entries[i].name, &language) && !build_sources_add_file(sources, path)) {
        return false;
      }
    }
  }

  return true;
}
static bool build_sources_language(const BuildSources *sources, const char *directory, BuildLanguage *language) {
  if (sources->has_c && sources->has_cpp) {
    LOG_ERROR("Mixed C and C++ sources in %s; split them into separate targets", directory);
    return false;
  }

  *language = sources->has_cpp ? BUILD_CPP : BUILD_C;
  return true;
}

bool build_target(const BuildOptions *options, const char *output_name, const BuildSources *sources, const char *const flags[], const char *flags_file) {
  if (sources == NULL || sources->count == 0) {
    LOG_ERROR("No source files for target %s", output_name);
    return false;
  }

  BuildLanguage language;

  if (!build_sources_language(sources, output_name, &language)) {
    return false;
  }

  return compile_sources(options, output_name, language, sources->items, flags, flags_file);
}

static bool strip_extension(char *out, size_t cap, const char *name) {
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

static const char *path_basename(const char *path) {
  const char *slash     = strrchr(path, '/');
  const char *backslash = strrchr(path, '\\');

  if (backslash != NULL && (slash == NULL || backslash > slash)) {
    slash = backslash;
  }

  return slash == NULL ? path : slash + 1;
}

static bool make_output_name(char *out, size_t cap, const char *name, const char *suffix) {
  int n = snprintf(out, cap, "%s%s", name, suffix == NULL ? EXE_SUFFIX : suffix);
  return n >= 0 && (size_t)n < cap;
}

static bool make_source_flags_file(char *out, size_t cap, const char *source_file) {
  const char *dot = strrchr(source_file, '.');

  if (dot == NULL) {
    return false;
  }

  int n = snprintf(out, cap, "%.*s.flags", (int)(dot - source_file), source_file);
  return n >= 0 && (size_t)n < cap;
}

bool build_dir_impl(const BuildOptions *options, const BuildDirParams params) {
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

  char output_name[BUILD_NAME_MAX];
  char flags_file[BUILD_PATH_MAX];

  if (strrchr(params.output_name, '.') != NULL) {
    int n = snprintf(output_name, sizeof(output_name), "%s", params.output_name);

    if (n < 0 || (size_t)n >= sizeof(output_name)) {
      LOG_ERROR("Output name is too long: %s", params.output_name);
      return false;
    }
  } else if (!make_output_name(output_name, sizeof(output_name), params.output_name, NULL)) {
    LOG_ERROR("Output name is too long: %s", params.output_name);
    return false;
  }

  if (!path_join(flags_file, sizeof(flags_file), params.source_dir, "build.flags")) {
    LOG_ERROR("Flags path is too long in %s", params.source_dir);
    return false;
  }

  return build_target(options, output_name, &sources, params.flags, flags_file);
}

bool build_file_impl(const BuildOptions *options, const BuildFileParams params) {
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
  if (!is_fs("tests", FS_DIR)) {
    LOG_ERROR("No tests/ directory in the project root");
    return false;
  }

  const char      *runner  = optly_flag_value_string(tests_command, "tspec-runner");
  OptlyPositional *targets = optly_get_positional(tests_command, "target");
  BuildCommand     command = {0};

  if (!command_add(&command, runner) || !command_add(&command, "tests")) {
    return false;
  }

  if (targets != NULL) {
    for (size_t i = 0; i < targets->count; i++) {
      if (!command_add(&command, targets->values[i])) {
        return false;
      }
    }
  }

  return run_command(command.args, options->silent, options->dry_run) == 0;
}

static bool ensure_bootstrap_dir(const BuildOptions *options, const char *path) {
  if (is_fs(path, FS_DIR)) {
    return true;
  }

  if (is_fs(path, FS_EXISTS)) {
    LOG_ERROR("Path exists but is not a directory: %s", path);
    return false;
  }

  if (options->dry_run) {
    if (!options->silent) LOG_INFO("Would create directory: %s", path);
    return true;
  }

  if (make_dir(path) != 0 && !is_fs(path, FS_DIR)) {
    LOG_ERROR("Cannot create directory %s: %s", path, strerror(errno));
    return false;
  }

  if (!options->silent) LOG_INFO("Created directory: %s", path);
  return true;
}

static bool write_file(const BuildOptions *options, const char *filename, const char *data, size_t size) {
  if (is_fs(filename, FS_FILE)) {
    if (!options->silent) {
      LOG_INFO("Skipping existing file: %s", filename);
    }

    return true;
  }

  if (options->dry_run) {
    if (!options->silent) {
      LOG_INFO("Would create file: %s", filename);
    }

    return true;
  }

  FILE *f = fopen(filename, "w");

  if (!f) {
    LOG_ERROR("Cannot open file %s: %s", filename, strerror(errno));
    return false;
  }

  errno              = 0;
  size_t written     = fwrite(data, 1, size, f);
  int    write_error = ferror(f);
  int    write_errno = errno;

  errno            = 0;
  int close_status = fclose(f);
  int close_errno  = errno;

  if (written != size || write_error) {
    LOG_ERROR("Cannot write file %s: %s", filename, write_errno ? strerror(write_errno) : "I/O error");
    return false;
  }

  if (close_status != 0) {
    LOG_ERROR("Cannot close file %s: %s", filename, close_errno ? strerror(close_errno) : "I/O error");
    return false;
  }

  if (!options->silent) {
    LOG_INFO("Created %s", filename);
  }

  return true;
}

#define WRITE_FILE(options_, filename_, data_) write_file((options_), (filename_), (data_), sizeof(data_) - 1)

static bool bootstrap(const BuildOptions *options) {
  static const char license[] =
    "------------------------------------------------------------------------------\n"
    "This software is available under 2 licenses -- choose whichever you prefer.\n"
    "------------------------------------------------------------------------------\n"
    "ALTERNATIVE A - MIT License\n"
    "Copyright (c) 2026 Nikita Chulkov nikita_chul@mail.ru\n"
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
    "# My proj\n"
    "\n"
    "## How to build\n"
    "\n"
    "```console\n"
    "cc -o build build.c\n"
    "./build\n"
    "```\n";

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
    "\n"
    "permissions:\n"
    "  contents: read\n"
    "\n"
    "concurrency:\n"
    "  group: ci-${{ github.ref }}\n"
    "  cancel-in-progress: true\n"
    "\n"
    "jobs:\n"
    "  tests:\n"
    "    name: tests (${{ matrix.os }})\n"
    "    runs-on: ${{ matrix.os }}\n"
    "    strategy:\n"
    "      fail-fast: false\n"
    "      matrix:\n"
    "        os: [ubuntu-latest, macos-latest]\n"
    "\n"
    "    steps:\n"
    "      - uses: actions/checkout@v6\n"
    "\n"
    "      - name: Build Strum\n"
    "        run: |\n"
    "          git clone --depth 1 https://github.com/Strongleong/Strum strum\n"
    "          cd strum\n"
    "          cc build.c -o build\n"
    "          ./build -c cc\n"
    "          echo \"$PWD/out\" >> \"$GITHUB_PATH\"\n"
    "\n"
    "\n"
    "      - name: Build and test\n"
    "        run: |\n"
    "          cc build.c -o build\n"
    "          ./build && ./build test\n"
    "\n"
    "  windows-mingw:\n"
    "    name: windows (mingw)\n"
    "    runs-on: windows-latest\n"
    "    defaults:\n"
    "      run:\n"
    "        shell: bash\n"
    "\n"
    "    steps:\n"
    "      - uses: actions/checkout@v6\n"
    "\n"
    "      - name: Build the build tool\n"
    "        run: gcc -std=c11 -Wall -Wextra -Werror -pedantic build.c -o build.exe\n"
    "\n"
    "      - name: Build project\n"
    "        run: ./build.exe -c gcc -x g++\n"
    "\n"
    "  windows-msvc:\n"
    "    name: windows (msvc)\n"
    "    runs-on: windows-latest\n"
    "\n"
    "    steps:\n"
    "      - uses: actions/checkout@v6\n"
    "\n"
    "      - uses: step-security/msvc-dev-cmd@v1\n"
    "\n"
    "      - name: Build the build tool\n"
    "        shell: cmd\n"
    "        run: cl /nologo /W4 /WX /std:c11 /TC build.c /Fe:build.exe\n"
    "\n"
    "      - name: Build project\n"
    "        shell: cmd\n"
    "        run: build.exe -c cl -x cl\n";

  static const char cd[] =
    "name: CD\n"
    "\n"
    "on:\n"
    "  push:\n"
    "    tags:\n"
    "      - 'v*'\n"
    "\n"
    "permissions:\n"
    "  contents: write\n"
    "\n"
    "jobs:\n"
    "  release:\n"
    "    runs-on: ubuntu-latest\n"
    "\n"
    "    steps:\n"
    "      - uses: actions/checkout@v6\n"
    "\n"
    "      - name: Build Strum\n"
    "        run: |\n"
    "          git clone --depth 1 https://github.com/Strongleong/Strum strum\n"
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
    "      - name: Check the changelog has an entry for this tag\n"
    "        run: |\n"
    "          if ! grep -Fxq \"## ${GITHUB_REF_NAME}\" CHANGELOG.md; then\n"
    "            echo \"::error::CHANGELOG.md has no '## ${GITHUB_REF_NAME}' heading\"\n"
    "            exit 1\n"
    "          fi\n"
    "\n"
    "      - name: Prepare release notes\n"
    "        run: |\n"
    "          awk -v heading=\"## ${GITHUB_REF_NAME}\" '\n"
    "            $0 == heading { found=1; next }\n"
    "            found && /^## / { exit }\n"
    "            found { print }\n"
    "          ' CHANGELOG.md > release-notes.md\n"
    "\n"
    "          if ! grep -q '[^[:space:]]' release-notes.md; then\n"
    "            echo \"::error::Could not extract changelog entry for ${GITHUB_REF_NAME}\"\n"
    "            exit 1\n"
    "          fi\n"
    "\n"
    "          cat release-notes.md\n"
    "\n"
    "      - name: Create GitHub Release\n"
    "        uses: softprops/action-gh-release@v3\n"
    "        with:\n"
    "          body_path: ${{ github.workspace }}/release-notes.md\n"
    "          token: ${{ secrets.GITHUB_TOKEN }}\n";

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

  static const char main[] =
    "#include <stdio.h>\n"
    "\n"
    "int main(void) {\n"
    "  printf(\"Hello, World!\\n\");\n"
    "  return 0;\n"
    "}\n";

  static const char gitignore[] =
    "out\n"
    "out/*\n"
    "build\n"
    "compile_commands.json\n";

  return ensure_bootstrap_dir(options, "src") &&
         ensure_bootstrap_dir(options, ".github") &&
         ensure_bootstrap_dir(options, ".github/workflows") &&

         WRITE_FILE(options, "LICENSE", license) &&
         WRITE_FILE(options, "README.md", readme) &&
         WRITE_FILE(options, "src/main.c", main) &&
         WRITE_FILE(options, ".github/workflows/ci.yml", ci) &&
         WRITE_FILE(options, ".github/workflows/cd.yml", cd) &&
         WRITE_FILE(options, ".clang-format", clang_format) &&
         WRITE_FILE(options, ".gitignore", gitignore) &&
         WRITE_FILE(options, "CHANGELOG.md", changelog);
}

static bool rebuild_if_needed(const char *compiler, int argc, char **argv, bool silent) {
  int comparison = compare_file_times(BUILD_SELF_SOURCE, argv[0]);

  if (comparison == -2) {
    LOG_ERROR("Could not stat %s: %s", BUILD_SELF_SOURCE, strerror(errno));
    return false;
  }

  if (comparison <= 0) {
    return true;
  }

  const char  *output    = self_rebuild_output(argv[0]);
  BuildOptions options   = {0};
  BuildCommand command   = {0};
  const char  *sources[] = {BUILD_SELF_SOURCE, NULL};

  if (!build_command(&command, compiler, BUILD_C, &options, output, sources)) {
    return false;
  }

  if (run_command(command.args, silent, false) != 0) {
    LOG_ERROR("Could not rebuild %s", argv[0]);
    return false;
  }

  if (compare_file_times(BUILD_SELF_SOURCE, output) > 0 && !copy_file_mtime(BUILD_SELF_SOURCE, output)) {
    LOG_ERROR("Could not update timestamp for %s: %s", output, strerror(errno));
    return false;
  }

  if (!process_replace_self(output, argc, argv)) {
    LOG_ERROR("Could not restart %s: %s", output, strerror(errno));
  }

  return false;
}

static OptlyCommand command = optly_command(
  "build",
  .description = "Build project targets",
  .flags       = optly_flags(
    optly_flag_bool("debug", .shortname = 'd', .description = "Compile with debug flags"),
    optly_flag_bool("silent", .shortname = 's', .description = "Hide command output"),
    optly_flag_string("outdir", .shortname = 'o', .description = "Set output directory", .value.as_string = BUILD_DEFAULT_OUTDIR),
    optly_flag_string("c-compiler", .shortname = 'c', .description = "Set C compiler", .value.as_string = BUILD_DEFAULT_CC),
    optly_flag_string("cpp-compiler", .shortname = 'x', .description = "Set C++ compiler", .value.as_string = BUILD_DEFAULT_CXX),
    optly_flag_bool("dry-run", .shortname = 'r', .description = "Show commands without running them"),
    optly_flag_bool("thread-sanitizer", .shortname = 't', .description = "Use thread sanitizer instead of address sanitizer")
  ),
  .commands = optly_commands(
    optly_command(
      "test",
      .description = "Run the .tspec test suite",
      .flags       = optly_flags(
        optly_flag_string("tspec-runner", .shortname = 't', .description = "Executable used to run .tspec files", .value.as_string = BUILD_DEFAULT_TSPEC_RUNNER)
      ),
      .positionals = optly_positionals(
        optly_positional("target", .description = "Arguments passed through to the runner", .min = 0, .max = 0)
      )
    ),
    optly_command(
      "bootstrap",
      .description = "Bootstrap empty fresh project"
    )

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
  )
);

int main(int argc, char **argv) {
  OptlyErrors errors = optly_parse_args(argc, argv, &command);

  if (errors.count > 0) {
    return 2;
  }

  BuildOptions options;
  options.cc               = optly_flag_value_string(&command, "c-compiler");
  options.cxx              = optly_flag_value_string(&command, "cpp-compiler");
  options.outdir           = optly_flag_value_string(&command, "outdir");
  options.debug            = optly_flag_value_bool(&command, "debug");
  options.silent           = optly_flag_value_bool(&command, "silent");
  options.dry_run          = optly_flag_value_bool(&command, "dry-run");
  options.thread_sanitizer = optly_flag_value_bool(&command, "thread-sanitizer");

  if (!rebuild_if_needed(options.cc, argc, argv, options.silent)) {
    return 1;
  }

  if (optly_flag_value_bool(&command, "help")) {
    OptlyCommand *help_command = &command;

    while (help_command->next_command) {
      help_command = help_command->next_command;
    }

    optly_usage(help_command);
    return 0;
  }

  OptlyCommand *subcommand = command.next_command;

  if (subcommand != NULL) {
    if (optly_is_command(subcommand, "test")) {
      return run_tests(&options, subcommand) ? 0 : 1;
    }

    if (optly_is_command(subcommand, "bootstrap")) {
      return bootstrap(&options) ? 0 : 1;
    }

    /* CHANGEME: handle project-specific commands declared in command.commands.
     * Example after adding the nginx command above:
     *
     * if (optly_is_command(subcommand, "nginx")) {
     *   const char *action = optly_flag_value_string(subcommand, "action");
     *   char *args[] = { "systemctl", (char *)action, "nginx", NULL };
     *   return run_command(args, options.silent, false) == 0 ? 0 : 1;
     * }
     */

    LOG_ERROR("Unhandled command: %s", subcommand->name);
    return 2;
  }

  double started = timer_now();

  if (!options.dry_run && !ensure_outdir(options.outdir)) {
    // Yes, I am using goto. Because fuck you!
    goto failed;
  }

  built_count = 0;

  // CHANGEME:  add root-level targets or pre-build step here.

  if (!build_children(&options, "examples")) {
    goto failed;
  }

  /*
   if (
    // Build source dir to one "app" executable
    // Example: ./src/{core,net,etc.}/{a.c, b.c} compiles to ./out/app

    !build_dir(&options, "src", "app") ||

    // Build each immediate child in the dir to one target:
    // source files become individual targets; subdirectories collect recursively.
    // Example: ./examples/foo.c -> ./out/foo
    // Example: ./examples/bar/{a.c, b.c} -> ./out/bar

    !build_children(&options, "examples") ||

    // Build one C file to one executable with the same base name.
    !build_file(&options, "app.c")
  ) {
    goto failed;
  }

  // Optional compiler flags can be passed to any helper:
  // !build_dir(&options, "src", "app", .flags = (const char *const[]){"-lm", NULL});
  */

  if (built_count == 0) {
    LOG_WARN("No targets found; add targets in main() or source files to a configured directory");
    LOG_WARN("Nothing to build");
    return 3;
  }

  /* CHANGEME: add project-specific steps after a successful build. */

  if (!options.silent) {
    LOG_INFO("Build completed (%lu target%s) in %.2fs", (unsigned long)built_count, built_count == 1 ? "" : "s", timer_now() - started);
  }

  return 0;

failed:
  LOG_ERROR("Build failed in %.2fs", timer_now() - started);
  return 1;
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
