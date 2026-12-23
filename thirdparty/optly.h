/*
  optly.h — v3.4.0
  Single-header command line argument parser for C.

  Features
  --------
  * STB-style single-header library
  * Commands and command-specific flags
  * Long flags (--verbose)
  * Short flags (-v)
  * Batched short flags (-abc)
  * Inline flag values (--threads=4)
  * Separate flag values (--threads 4)
  * Typed flag values
  * Positional arguments
  * Optional commands
  * Optional flags
  * Commented-out flags (--/threads 4, -a/bc)
  * Generated help and version flags/commands
  * Accumulated parsing errors
  * Command-specific positional arguments
  * Configurable error handling
  * No dynamic memory allocation
  * Portable C (C99)

  Basic Usage
  -----------
    #define OPTLY_GEN_HELP_FLAG
    #define OPTLY_IMPLEMENTATION
    #include "optly.h"

    int main(int argc, char **argv) {
      // You need to define "main" command, which is your application.
      OptlyCommand cmd = {

        // Name will be used in usage. If you set is as NULL it will be argv[0]
        .name = NULL,

        // If not null, then it will be used in usage
        .description = NULL,

        // This is your "top-level global" flags. They should be specified before
        // any command (./app --thread 2 -v)
        .flags =
          (OptlyFlag[]){
            // Long (full name)   short name   description (for usage)  Default
            // value           Flag value  type
            {"verbose", 'v', "Enable verbose output", .value.as_bool = false, .type = OPTLY_TYPE_BOOL},

            // Values are unions, so you need to specify member of value with
            // correct type some way
            {"threads", 't', "Worker threads", .value.as_uint32 = 4, .type = OPTLY_TYPE_UINT32},

            // Flag arrays should alwasy ends with OPTLY_NULL_FLAG. Try to not forget
            // about it :)
            OPTLY_NULL_FLAG,
          },

        // This is your commands. (git `commit`, docker `compose` `up`)
        .commands = (OptlyCommand[]){

          // Instead of defining whole struct manually you can use helper
          // functions
          optly_command(
            "run",
            "Runs server",

            // optly_flags macro deals with type castings and closing array with
            // OPTLY_NULL_FLAG
            optly_flags(

              // This is *command* flag. `./app -p 8080 run` will not work,
              // but `./app run -p 8080` will
              optly_flag_uint16("port", 'p', "Server port", .value.as_uint16 = 8080),

              // NOTE: this flag and 'verbose' GLOBAL flag are not the same
              // `./app -v run` - enables global -v flag
              // `./app run -v` - enables command -v flag
              optly_flag_bool("verbose", 'v', "Enable verbose output for worker", .value.as_bool = false)
            ),

            // This is subcommands of command "run"
            optly_commands(

              // `./app run check` subcommand have no description, flags or
              // subcommands.
              //  NULL is here to suppress warning about not providing
              //  argument in variadic macro
              optly_command("check", NULL),

              // `./app run dump_config` subcommands
              optly_command(
                "dump_config",

                // We skipped description, so we need to specify fileds now
                .flags = optly_flags(optly_flag_bool("color", 'c', "Show colors", .value.as_bool = false)),

                // Here we basically "moved" description below usage line.
                // This can be helpful to tell some additional info that does not belong
                // to any flag/command description
                .usage_pre = "Dumps current config",

                // Same as .usage_pre but at the bottom of help text
                .usage_post = "Note: this command does nothing"
              )
            ),

            // Positioanl arguments can be defined lilke this
            optly_positionals(optly_positional("address", "Address to listen on", .min = 0, .max = 1)),
          ),

          // If commands array is defined manually you need to make sure that you end it with this
          OPTLY_NULL_COMMAND
        }
      };

      optly_parse_args(argc, argv, &cmd);

      printf("Verbose: %s\n", optly_flag_value_bool(&cmd, "verbose") ? "true" : "false");
      printf("Threads: %u\n", optly_flag_value_uint32(&cmd, "threads"));

      if (!cmd.next_command) {
        return 0;
      }

      printf("Command: %s\n", cmd.next_command->name);

      printf("Verbose: %s\n", optly_flag_value_bool(cmd.next_command, "verbose") ? "true" : "false");
      printf("Port: %u\n", optly_flag_value_uint16(cmd.next_command, "port"));

      if (cmd.next_command->next_command) {
        printf("Command: %s\n", cmd.next_command->next_command->name);
      }

      OptlyPositional *address = optly_get_positional(&cmd, "address");

      if (address && address->count == 1) {
        printf("Address: %s\n", address->values[1]);
      } else {
        printf("Address: 0.0.0.0\n");
      }
    }

  Commands
  --------

  Commands are positional tokens that do not begin with '-'.

    app build
    app run

  Each command may define its own flags.

  Flags
  -----

  Flags may be long or short.

    --verbose
    -v

  Flags may have values.

    --threads=4
    --threads 4
    -t 4

  Short flags can be batched. Every flag in a batch must be boolean except the
  last, which may take a value, the way tar spells `-xzvf archive.tar`.

    -abc  ->  -a -b -c

  Commenting out flags
  --------------------

  Put '/' before a flag name to leave it on the command line without applying it.

    --/threads 8    --/threads=8    -/t 8
    -a/bc           Only -b is commented out.

  Optly checks the value but leaves both the stored value and present
  unchanged. A commented flag alone cannot satisfy a required flag.
  disabled is true if the last occurrence was commented out.
  --/help and -/h do not print help.

  Define OPTLY_NO_FLAG_COMMENTS before including the implementation to treat
  '/' as an ordinary flag character.

  Positional Arguments
  --------------------

  Any non-flag tokens after command selection are stored as positional arguments.

    app build file1 file2

  Access:

  Named positional: (can have many valies inside)

    OptlyPositional *pos = optly_get_positional(&cmd, "name");

  Or directly through command:

    for (OptlyPositional *p = cmd.positionals; p->name; p++) {
      // ...
    }

  Help and version command/flag generation
  ----------------------------

  You can define

    #define OPTLY_GEN_HELP_FLAG
    #define OPTLY_GEN_HELP_COMMAND

  to generate help flag `--help | -h` and/or help command `help cmd`, or

  #define OPTLY_GEN_VERSION_FLAG
  #define OPTLY_GEN_VERSION_COMMAND

  to generate version flag `--version | -v` and/or version command `version`.

  When a generated help or version flag/command is encountered, Optly
  automatically handles it and calls exit(0).

  Define OPTLY_NO_AUTO_HELP and/or OPTLY_NO_AUTO_VERSION to disable
  automatic handling of the corresponding feature. The generated
  flags and commands are still available and are parsed normally,
  allowing the application to handle them itself.

  Note that user defined flags with `-h`/`-v` would interfere with generated flags.
  To escape this issue change shortname for help/version flags with:

  #define OPTLY_HELP_SHORT_FLAG    '?'
  #define OPTLY_VERSION_SHORT_FLAG 'V'

  Error and logging handling
  --------------

  This library always logs errors internally using OPTLY_LOG.

  Optly accumulates parsing errors and returns them in an OptlyErrors structure.

  `optly_parse_args()` returns an `OptlyErrors` struct:

    OptlyErrors errs = optly_parse_args(argc, argv, &cmd);

    for (size_t i = 0; i < optly_errors_count(&errs); i++) {
      OptlyError e = optly_errors_at(&errs, i);
      printf("Error: %s", optly_error_message(e.kind));

      if (e.arg) {
        printf(" (%s)", e.arg);
      }

      printf("\n");
    }

  Each error may include optional context, which could be - flag, value, command or positional name

  By default, Optly will call `exit()` if any errors occurred.

  To disable this behavior:

    #define OPTLY_NO_EXIT

  This is useful for:
  - testing
  - custom error handling

  You can define OPTLY_USAGE_ON_ERROR to automatically call `optly_uage()` if parsing error occuresd.

  The best way to control logging is to use Logcie library (https://github.com/strongleong/logcie).
  Or have a look at OPTLY_LOG family of macros.

  C only
  ------

  Optly targets C99. It is not intended or tested for use as C++.
  For C++, consider a dedicated argument-parsing library such as
  CLI11 or cxxopts.

  License
  ------

  MIT/Public domain - choose whichever you prefer
*/

#ifndef OPTLY_H
#define OPTLY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef OPTLYDEF
#define OPTLYDEF
#endif  // OPTLYDEF

// Versioning macros
#define OPTLY_VERSION_MAJOR         3
#define OPTLY_VERSION_MINOR         4
#define OPTLY_VERSION_RELEASE       0
#define OPTLY_VERSION_NUMBER        (OPTLY_VERSION_MAJOR * 100 * 100 + OPTLY_VERSION_MINOR * 100 + OPTLY_VERSION_RELEASE)
#define OPTLY_VERSION_FULL          OPTLY_VERSION_MAJOR.OPTLY_VERSION_MINOR.OPTLY_VERSION_RELEASE
#define OPTLY_QUOTE(str)            #str
#define OPTLY_EXPAND_AND_QUOTE(str) OPTLY_QUOTE(str)
#define OPTLY_VERSION_STRING        OPTLY_EXPAND_AND_QUOTE(OPTLY_VERSION_FULL)

// If you need more that 64 positional arguments per ONE command
// you should look in the mirror really deep
#ifndef OPTLY_MAX_POSITIONALS
#define OPTLY_MAX_POSITIONALS 64
#endif

#ifndef OPTLY_FLAG_BUFFER_LENGTH
#define OPTLY_FLAG_BUFFER_LENGTH 256
#endif

#ifndef OPTLY_ENUM_WIDTH
#define OPTLY_ENUM_WIDTH 80
#endif

#ifndef OPTLY_MAX_ERRORS
#define OPTLY_MAX_ERRORS 32
#endif

#ifndef OPTLY_HELP_SHORT_FLAG
#define OPTLY_HELP_SHORT_FLAG 'h'
#endif

#ifndef OPTLY_VERSION_SHORT_FLAG
#define OPTLY_VERSION_SHORT_FLAG 'v'
#endif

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

OPTLYDEF size_t      optly_errors_count(const OptlyErrors *errs);
OPTLYDEF OptlyError  optly_errors_at(const OptlyErrors *errs, size_t i);
OPTLYDEF const char *optly_error_message(OptlyErrorKind err);
OPTLYDEF void        optly_error_print(const OptlyErrors *errs);

#define OPTLY_NULL_FLAG       {.fullname = NULL, .shortname = 0, .value = {.as_int64 = 0}, .type = 0}
#define OPTLY_NULL_COMMAND    {.name = NULL, .flags = NULL}
#define OPTLY_NULL_POSITIONAL {.name = NULL}

// NOTE: Forcing designated initializer for automatically zero-initializing missing fields
// NOTE: The name is part of the "...": ISO C99 needs at least one argument there.
#define optly_flag(...)      \
  (OptlyFlag) {              \
    .fullname = __VA_ARGS__, \
    .present  = false        \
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

#if (defined(OPTLY_GEN_VERSION_FLAG) || defined(OPTLY_GEN_VERSION_COMMAND)) && !defined(OPTLY_NO_AUTO_VERSION)
OPTLYDEF OptlyErrors optly_parse_args(int argc, char *argv[], OptlyCommand *main_cmd, const char *version);
#else
OPTLYDEF OptlyErrors optly_parse_args(int argc, char *argv[], OptlyCommand *main_cmd);
#endif

OPTLYDEF bool             optly_is_command(OptlyCommand *command, const char *name);
OPTLYDEF const OptlyFlag *optly_get_flag(const OptlyCommand *command, const char *name);
OPTLYDEF OptlyPositional *optly_get_positional(OptlyCommand *command, const char *name);

OPTLYDEF void optly_usage(OptlyCommand *command);

static inline bool optly_is_flag_null(const OptlyFlag *flag) {
  return flag == NULL || (flag->fullname == NULL && flag->shortname == 0);
}

static inline bool optly_is_command_null(const OptlyCommand *cmd) {
  return cmd == NULL || cmd->name == NULL;
}

OPTLYDEF bool     optly_flag_value_bool(const OptlyCommand *command, const char *name);
OPTLYDEF char     optly_flag_value_char(const OptlyCommand *command, const char *name);
OPTLYDEF char    *optly_flag_value_string(const OptlyCommand *command, const char *name);
OPTLYDEF int8_t   optly_flag_value_int8(const OptlyCommand *command, const char *name);
OPTLYDEF int16_t  optly_flag_value_int16(const OptlyCommand *command, const char *name);
OPTLYDEF int32_t  optly_flag_value_int32(const OptlyCommand *command, const char *name);
OPTLYDEF int64_t  optly_flag_value_int64(const OptlyCommand *command, const char *name);
OPTLYDEF uint8_t  optly_flag_value_uint8(const OptlyCommand *command, const char *name);
OPTLYDEF uint16_t optly_flag_value_uint16(const OptlyCommand *command, const char *name);
OPTLYDEF uint32_t optly_flag_value_uint32(const OptlyCommand *command, const char *name);
OPTLYDEF uint64_t optly_flag_value_uint64(const OptlyCommand *command, const char *name);
OPTLYDEF float    optly_flag_value_float(const OptlyCommand *command, const char *name);
OPTLYDEF double   optly_flag_value_double(const OptlyCommand *command, const char *name);
OPTLYDEF char    *optly_flag_value_enum(const OptlyCommand *command, const char *name);

#endif  // OPTLY_H

// -----------------------------------

#ifdef OPTLY_IMPLEMENTATION

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef OPTLY_GEN_HELP_COMMAND
static OptlyPositional optly_help_positionals[] = {
  {.name = "command", .min = 0, .max = 1},
  OPTLY_NULL_POSITIONAL,
};
#endif

static OptlyCommand optly_builtin_commands[] = {
#ifdef OPTLY_GEN_HELP_COMMAND
  {
    .name        = "help",
    .description = "Show help for command",
    .positionals = optly_help_positionals,
  },
#endif

#ifdef OPTLY_GEN_VERSION_COMMAND
  {
    .name        = "version",
    .description = "Show app version",
  },
#endif

  OPTLY_NULL_COMMAND,
};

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

static bool optly_has_builtin_commands(void) {
  return !optly_is_command_null(optly_builtin_commands);
}

static bool optly_has_builtin_flags(void) {
  return !optly_is_flag_null(optly_builtin_flags);
}

// Logcie integration

#ifndef OPTLY_LOG
#if defined(LOGCIE) && LOGCIE_VERSION_NUMBER >= 1200

#ifdef LOGCIE_VA_LOGS
#define OPTLY_LOG(level, msg, ...) \
  LOGCIE_LOG_MOD_VA("optly", level, msg, __VA_ARGS__)
#else
#define OPTLY_LOG(level, ...) \
  LOGCIE_LOG_MOD("optly", level, __VA_ARGS__)
#endif

#else

#if defined(LOGCIE) && LOGCIE_VERSION_NUMBER < 1200 && (defined(__GNUC__) || defined(__clang__))
#warning "Your Logcie version is too old. Falling back to fprintf logging."
#endif

#define OPTLY_LOG(level, ...)     \
  do {                            \
    fprintf(stderr, #level ": "); \
    fprintf(stderr, __VA_ARGS__); \
    fprintf(stderr, "\n");        \
  } while (0)

#endif
#endif

#define SHIFT_ARG(argv, argc) (++(argv), --(argc))

static const char *error_messages[] = {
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

OPTLYDEF const char *optly_error_message(OptlyErrorKind err) {
#if __STDC_VERSION__ >= 201112L  // Check for C11 support
  static_assert(Count_OptlyError == 10, "Forgot to update optly_error_message");
#else
  assert(Count_OptlyError == 10 && "Forgot to update optly_error_message");
#endif

  assert(err >= OPTLY_OK && err < Count_OptlyError);
  return error_messages[err];
}

OPTLYDEF void optly_error_print(const OptlyErrors *errs) {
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

#ifdef OPTLY_NO_EXIT
#define OPTLY_EXIT(errs, code)
#else
#define OPTLY_EXIT(errs, code) \
  do { exit(code); } while (0)
#endif

OPTLYDEF size_t optly_errors_count(const OptlyErrors *errs) {
  return errs ? errs->count : 0;
}

OPTLYDEF OptlyError optly_errors_at(const OptlyErrors *errs, size_t i) {
  return errs->items[i];
}

static bool optly_has_flags(OptlyCommand *cmd) {
  return cmd &&
         (optly_has_builtin_flags() ||
          (cmd->flags && !optly_is_flag_null(cmd->flags)));
}

static bool optly_has_commands(OptlyCommand *cmd) {
  return cmd &&
         (optly_has_builtin_commands() ||
          (cmd->commands && !optly_is_command_null(cmd->commands)));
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

  if (optly_has_flags(cmd))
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
    if (len > max) max = len;
  }

  for (OptlyCommand *cmd = optly_builtin_commands; !optly_is_command_null(cmd); cmd++) {
    size_t len = strlen(cmd->name);
    if (len > max) max = len;
  }

  return max;
}

static void optly_usage_commands_list(OptlyCommand *commands) {
  if ((!commands || optly_is_command_null(commands)) && !optly_has_builtin_commands()) {
    return;
  }

  fprintf(stderr, "\nCOMMANDS\n");
  size_t pad = optly_command_print_width(commands);

  for (OptlyCommand *cmd = commands; !optly_is_command_null(cmd); cmd++) {
    fprintf(stderr, "  %-*s  %s\n", (int)pad, cmd->name, cmd->description ? cmd->description : "");
  }

  for (OptlyCommand *cmd = optly_builtin_commands; !optly_is_command_null(cmd); cmd++) {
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
  if (!optly_has_builtin_flags() && (!flags || optly_is_flag_null(flags))) {
    return;
  }

  fprintf(stderr, "\nFLAGS\n");

  size_t pad = optly_flag_print_width(flags);

  for (OptlyFlag *flag = flags; !optly_is_flag_null(flag); flag++) {
    optly_usage_flag(flag, pad);
  }

  if (!optly_has_builtin_flags()) {
    return;
  }

  if (flags && !optly_is_flag_null(flags)) {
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

OPTLYDEF void optly_usage(OptlyCommand *command) {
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

#ifdef OPTLY_GEN_HELP_COMMAND
  fprintf(stderr, "\nRun '");
  optly_usage_path(command);
  fprintf(stderr, " help <command>' for more information.\n");
#endif
}

static bool optly_is_flag_comment(char c) {
#ifdef OPTLY_NO_FLAG_COMMENTS
  (void)c;
  return false;
#else
  return c == '/';
#endif
}

static bool optly_flag_matches(const char *arg, const OptlyFlag *flag) {
  if (!arg || arg[0] != '-' || arg[1] == '\0') {
    return false;
  }

  bool        is_long = arg[1] == '-';
  const char *name    = arg + (is_long ? 2 : 1);

  if (optly_is_flag_comment(*name)) {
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

// NOTE: For a flag that belongs to a parent command, says where it should go; returns that flag.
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

#if (defined(OPTLY_GEN_HELP_FLAG) && !defined(OPTLY_NO_AUTO_HELP)) || (defined(OPTLY_GEN_VERSION_FLAG) && !defined(OPTLY_NO_AUTO_VERSION))
static bool optly_is_auto_flag(const char *arg, const char *fullname, char shortname) {
  if (arg[0] != '-') {
    return false;
  }

  if (arg[1] == '-') {
    return strcmp(arg, fullname) == 0;
  }

  for (const char *c = arg + 1; *c && *c != '='; c++) {
    if (optly_is_flag_comment(*c)) {
      if (!c[1] || c[1] == '=') {
        break;
      }

      c++;
    } else if (*c == shortname) {
      return true;
    }
  }

  return false;
}
#endif

static bool optly_parse_batch_flags(char *arg, char *next, OptlyCommand *command, OptlyErrors *errs) {
  char *end = arg + strcspn(arg, "=");

  for (char *c = arg + 1; c < end; c++) {
    bool disabled = optly_is_flag_comment(*c);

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
  bool  disabled = optly_is_flag_comment(*name);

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

static OptlyCommand *optly_find_command_in_list(const char *name, OptlyCommand *commands) {
  if (!name) {
    return NULL;
  }

  for (OptlyCommand *cmd = commands; !optly_is_command_null(cmd); cmd++) {
    if (strcmp(name, cmd->name) == 0) {
      return cmd;
    }
  }

  return NULL;
}

static OptlyCommand *optly_find_builtin_command(const char *name) {
  return optly_find_command_in_list(name, optly_builtin_commands);
}

static OptlyCommand *optly_parse_command(const char *name, OptlyCommand *commands) {
  // NOTE: Built-ins take precedence over user-defined commands.
  OptlyCommand *cmd = optly_find_builtin_command(name);
  return cmd ? cmd : optly_find_command_in_list(name, commands);
}

#if (defined(OPTLY_GEN_HELP_COMMAND) && defined(OPTLY_NO_AUTO_HELP)) || (defined(OPTLY_GEN_VERSION_COMMAND) && defined(OPTLY_NO_AUTO_VERSION))
static bool optly_command_chain_has_builtin(const OptlyCommand *command, const char *name) {
  OptlyCommand *builtin = optly_find_builtin_command(name);

  if (!builtin) {
    return false;
  }

  for (; command; command = command->next_command) {
    if (command == builtin) {
      return true;
    }
  }

  return false;
}
#endif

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

OPTLYDEF bool optly_is_command(OptlyCommand *command, const char *name) {
  return command && strcmp(command->name, name) == 0;
}

const OptlyFlag *optly_get_flag(const OptlyCommand *command, const char *name) {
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

OPTLYDEF bool optly_flag_value_bool(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_bool : false;
}

OPTLYDEF char optly_flag_value_char(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_char : '\0';
}

OPTLYDEF char *optly_flag_value_string(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_string : "";
}

OPTLYDEF int8_t optly_flag_value_int8(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_int8 : 0;
}

OPTLYDEF int16_t optly_flag_value_int16(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_int16 : 0;
}

OPTLYDEF int32_t optly_flag_value_int32(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_int32 : 0;
}

OPTLYDEF int64_t optly_flag_value_int64(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_int64 : 0;
}

OPTLYDEF uint8_t optly_flag_value_uint8(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_uint8 : 0;
}

OPTLYDEF uint16_t optly_flag_value_uint16(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_uint16 : 0;
}

OPTLYDEF uint32_t optly_flag_value_uint32(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_uint32 : 0;
}

OPTLYDEF uint64_t optly_flag_value_uint64(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_uint64 : 0;
}

OPTLYDEF float optly_flag_value_float(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_float : 0;
}

OPTLYDEF double optly_flag_value_double(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_double : 0;
}

OPTLYDEF char *optly_flag_value_enum(const OptlyCommand *command, const char *name) {
  const OptlyFlag *flag = optly_get_flag(command, name);
  return flag ? flag->value.as_enum[0] : "";
}

OPTLYDEF OptlyPositional *optly_get_positional(OptlyCommand *command, const char *name) {
  for (OptlyPositional *p = command->positionals; p->name; p++) {
    if (strcmp(p->name, name) == 0) {
      return p;
    }
  }

  return NULL;
}

#if (defined(OPTLY_GEN_VERSION_FLAG) || defined(OPTLY_GEN_VERSION_COMMAND)) && !defined(OPTLY_NO_AUTO_VERSION)
OPTLYDEF OptlyErrors optly_parse_args(int argc, char *argv[], OptlyCommand *main_cmd, const char *version) {
#else
OPTLYDEF OptlyErrors optly_parse_args(int argc, char *argv[], OptlyCommand *main_cmd) {
#endif
  assert(argc > 0);
  OptlyErrors errs = {0};

  for (OptlyFlag *flag = optly_builtin_flags; !optly_is_flag_null(flag); flag++) {
    flag->present       = false;
    flag->disabled      = false;
    flag->value.as_bool = false;
  }

  for (OptlyCommand *cmd = optly_builtin_commands; !optly_is_command_null(cmd); cmd++) {
    cmd->next_command = NULL;
  }

#ifdef OPTLY_GEN_HELP_COMMAND
  optly_help_positionals[0].count = 0;
#endif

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

#if defined(OPTLY_GEN_HELP_FLAG) && !defined(OPTLY_NO_AUTO_HELP)
    if (optly_is_auto_flag(arg, "--help", OPTLY_HELP_SHORT_FLAG)) {
      optly_usage(current_cmd);
      exit(0);
    }
#endif

#if defined(OPTLY_GEN_VERSION_FLAG) && !defined(OPTLY_NO_AUTO_VERSION)
    if (optly_is_auto_flag(arg, "--version", OPTLY_VERSION_SHORT_FLAG)) {
      fprintf(stderr, "%s: %s\n", main_cmd->name, version);
      exit(0);
    }
#endif

    if (arg[0] == '-') {
      if (current_cmd->flags || optly_has_builtin_flags()) {
        if (optly_parse_flags(arg, argc > 1 ? argv[1] : NULL, current_cmd, &errs)) {
          SHIFT_ARG(argv, argc);
        }
      } else {
        // '--flag' argument is positional if no flags defined
        optly_push_positional(current_cmd, arg);
      }

      SHIFT_ARG(argv, argc);
      continue;
    }

    OptlyCommand *cmd = optly_parse_command(arg, current_cmd->commands);

#if defined(OPTLY_GEN_HELP_COMMAND) && !defined(OPTLY_NO_AUTO_HELP)
    if (strcmp(arg, "help") == 0) {
      SHIFT_ARG(argv, argc);

      OptlyCommand *target = current_cmd;

      if (argc > 0) {
        OptlyCommand *tmp =
          optly_find_command_in_list(*argv, current_cmd->commands);

        if (!tmp) {
          OPTLY_LOG(ERROR, "Unknown command: %s", *argv);
          optly_push_error(&errs, OPTLY_ERR_UNKNOWN_COMMAND, *argv);
          OPTLY_EXIT(&errs, OPTLY_ERR_UNKNOWN_COMMAND);
        }

        tmp->parent = current_cmd;
        target      = tmp;
      }

      optly_usage(target);
      exit(EXIT_SUCCESS);
    }
#endif

#if defined(OPTLY_GEN_VERSION_COMMAND) && !defined(OPTLY_NO_AUTO_VERSION)
    if (strcmp(arg, "version") == 0) {
      fprintf(stderr, "%s: %s\n", main_cmd->name, version);
      exit(EXIT_SUCCESS);
    }
#endif

    if (cmd) {
      current_cmd->next_command = cmd;
      cmd->parent               = current_cmd;
      current_cmd               = cmd;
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
  skip_validation = optly_flag_value_bool(main_cmd, "help");
#endif

#if defined(OPTLY_GEN_VERSION_FLAG) && defined(OPTLY_NO_AUTO_VERSION)
  skip_validation = skip_validation || optly_flag_value_bool(main_cmd, "version");
#endif

#if defined(OPTLY_GEN_HELP_COMMAND) && defined(OPTLY_NO_AUTO_HELP)
  skip_validation = skip_validation || optly_command_chain_has_builtin(main_cmd, "help");
#endif

#if defined(OPTLY_GEN_VERSION_COMMAND) && defined(OPTLY_NO_AUTO_VERSION)
  skip_validation = skip_validation || optly_command_chain_has_builtin(main_cmd, "version");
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
    exit(1);
  }
#endif

  return errs;
}

#endif  // OPTLY_IMPLEMENTATION

// TODO: Types for variadics?
// TODO: Support different kind of numbers (0xBABA, 0123)?

/*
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
