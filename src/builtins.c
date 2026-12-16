// builtins.c - встроенные команды: те, что меняют состояние самого интерпретатора (cd, exit, exec,
// umask ...), и обёртки над таблицей заданий (jobs, fg, bg, wait, disown, kill).
// Встроенная команда выполняется в процессе shell: во внешней программе изменился бы только
// дочерний процесс. В конвейере или в фоне исполнитель запускает её в дочернем процессе.

#include "builtins.h"
#include "jobs.h"
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { ST_FAIL = 1, ST_USAGE = 2 }; // коды возврата
#define UNUSED [[maybe_unused]]
#define err(...) fprintf(stderr, "mysh: " __VA_ARGS__)

// cd [dir]: без аргумента - в HOME; аргумент не больше одного
static int builtin_cd(UNUSED Shell *sh, int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : getenv("HOME");
    if (argc > 2)
        err("cd: too many arguments\n");
    else if (dir == NULL)
        err("cd: HOME not set\n");
    else if (chdir(dir) < 0)
        err("cd: %s: %s\n", dir, strerror(errno));
    else
        return 0;
    return ST_FAIL;
}

// pwd: абсолютный путь (getcwd)
static int builtin_pwd(UNUSED Shell *sh, int argc, char **argv) {
    char cwd[PATH_MAX];
    if (argc > 1 && argv[1][0] == '-' && argv[1][1] != '\0') { // опций нет (как в bash: код 2)
        err("pwd: %s: invalid option\n", argv[1]);
        return ST_USAGE;
    }
    if (getcwd(cwd, sizeof cwd) == NULL) {
        err("pwd: %s\n", strerror(errno));
        return ST_FAIL;
    }
    puts(cwd);
    return 0;
}

// echo [-n] [аргументы]: через пробел, в конце перевод строки; \n, \t не обрабатываются
static int builtin_echo(UNUSED Shell *sh, int argc, char **argv) {
    int i = 1;
    bool newline = true;
    while (i < argc && argv[i][0] == '-' && argv[i][1] == 'n' &&
           argv[i][1 + strspn(argv[i] + 1, "n")] == '\0') {
        newline = false;
        i++;
    }
    for (; i < argc; i++)
        printf("%s%s", argv[i], i < argc - 1 ? " " : "");
    if (newline)
        putchar('\n');
    return 0;
}

static int builtin_help(UNUSED Shell *sh, UNUSED int argc, UNUSED char **argv) {
    puts("cd [dir]  pwd  echo [-n] ...  help  exit [code]  exec [cmd ...]  umask [mask]\n"
         "jobs  fg [%n]  bg [%n]  wait [pid | %n]  disown [%n]  kill [-s SIG | -SIG] pid | %n ...\n"
         "Built-in commands run inside the shell itself; see the project report for details.");
    return 0;
}

// Можно ли выйти? При остановленных заданиях первая попытка только предупреждает .
bool shell_may_exit(Shell *sh) {
    if (sh->interactive && !sh->exit_warned && jobs_has_stopped()) {
        err("exit: there are stopped jobs\n");
        sh->exit_warned = true; // вторая попытка подряд выйдет
        return false;
    }
    return true;
}

// exit [code]: сама exit() не вызывает, а просит об этом: main выйдет сам и
// освободит память. Без аргумента - код последней команды; код приводится к 0..255.
static int builtin_exit(Shell *sh, int argc, char **argv) {
    char *end;
    errno = 0;
    long v = argc > 1 ? strtol(argv[1], &end, 10) : sh->last_status;
    if (argc > 1 && (*argv[1] == '\0' || *end != '\0' || errno == ERANGE)) {
        err("exit: %s: numeric argument required\n", argv[1]);
        v = ST_USAGE; // как в bash: выходим всё равно
    } else if (argc > 2) {
        err("exit: too many arguments\n");
        return ST_FAIL; // не выходим
    }
    if (!shell_may_exit(sh))
        return ST_FAIL;
    sh->exit_requested = true;
    return (int)(((v % 256) + 256) % 256);
}

// exec [команда [аргументы]]: перенаправления уже применены и не восстанавливаются
// Вернуться отсюда можно только при ошибке запуска.
static int builtin_exec(Shell *sh, int argc, char **argv) {
    if (argc == 1)
        return 0;
    fflush(NULL);
    jobs_signals(false); // игнорируемые сигналы пережили бы exec
    int st = exec_program(argv + 1);
    if (sh->interactive)
        jobs_signals(true);
    else
        sh->exit_requested = true; // неинтерактивный shell при неудаче завершается
    return st;
}

// umask [маска]: без аргумента печатает маску (4 цифры), с аргументом - устанавливает
// (восьмеричное)
static int builtin_umask(UNUSED Shell *sh, int argc, char **argv) {
    mode_t cur = umask(0); // прочитать маску можно только установив новую
    umask(cur);
    if (argc == 1) {
        printf("%04o\n", (unsigned)cur);
        return 0;
    }
    char *end;
    long v = strtol(argv[1], &end, 8);
    if (argc > 2 || *argv[1] == '\0' || *end != '\0' || v < 0 || v > 0777) {
        err("umask: invalid mask\n");
        return ST_FAIL;
    }
    umask((mode_t)v);
    return 0;
}

// jobs, fg, bg, wait, disown - обёртки над таблицей заданий (jobs.c); аргумент - %n или pid
#define JOB_BUILTIN(fn, call, name)                                                                \
    static int fn(UNUSED Shell *sh, int argc, char **argv) {                                       \
        if (argc > 2) {                                                                            \
            err(name ": too many arguments\n");                                                    \
            return ST_FAIL;                                                                        \
        }                                                                                          \
        return call(argc > 1 ? argv[1] : NULL);                                                    \
    }
JOB_BUILTIN(builtin_fg, jobs_fg, "fg")
JOB_BUILTIN(builtin_bg, jobs_bg, "bg")
JOB_BUILTIN(builtin_wait, jobs_wait, "wait")
JOB_BUILTIN(builtin_disown, jobs_disown, "disown")

static int builtin_jobs(UNUSED Shell *sh, UNUSED int argc, UNUSED char **argv) {
    return jobs_print_list();
}

// сигнал по номеру (9) или имени (TERM, SIGTERM); -1 - не распознан
static int parse_signal(const char *spec) {
    static const struct {
        const char *name;
        int sig;
    } NAMES[] = {
        {"HUP", SIGHUP},   {"INT", SIGINT},   {"QUIT", SIGQUIT}, {"KILL", SIGKILL},
        {"TERM", SIGTERM}, {"STOP", SIGSTOP}, {"TSTP", SIGTSTP}, {"CONT", SIGCONT},
        {"USR1", SIGUSR1}, {"USR2", SIGUSR2},
    };
    char *end;
    long num = strtol(spec, &end, 10);
    if (*spec != '\0' && *end == '\0')
        return num > 0 && num < 64 ? (int)num : -1;
    spec += strncmp(spec, "SIG", 3) == 0 ? 3 : 0;
    for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++) {
        if (strcmp(spec, NAMES[i].name) == 0)
            return NAMES[i].sig;
    }
    return -1;
}

// kill [-s СИГНАЛ | -СИГНАЛ] цель ...; цель - pid или %n. Ошибка одной цели не мешает остальным.
static int builtin_kill(UNUSED Shell *sh, int argc, char **argv) {
    int sig = SIGTERM, i = 1, status = 0;
    if (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        bool s_flag = strcmp(argv[i], "-s") == 0; // "-s СИГНАЛ" или "-СИГНАЛ"
        sig = i + s_flag < argc ? parse_signal(argv[i + s_flag] + !s_flag) : -1;
        i += 1 + s_flag;
        if (sig < 0) {
            err("kill: invalid signal specification\n");
            return ST_FAIL;
        }
    }
    if (i >= argc) {
        err("kill: usage: kill [-s sigspec | -signum] pid | jobspec ...\n");
        return ST_FAIL;
    }
    for (; i < argc; i++) {
        const char *t = argv[i], *why = NULL; // why - причина неудачи
        char *end = NULL;
        long pid = t[0] == '%' ? 0 : strtol(t, &end, 10);
        if (t[0] == '%') {
            int rc = jobs_signal(t, sig); // 0 - успех, -1 нет задания, -2 ошибка kill
            why = rc == 0 ? NULL : rc == -1 ? "no such job" : strerror(errno);
        } else if (*t == '\0' || *end != '\0' || pid <= 0) {
            why = "arguments must be process or job IDs";
        } else if (kill((pid_t)pid, sig) < 0) {
            why = strerror(errno);
        }
        if (why != NULL) {
            err("kill: %s: %s\n", t, why);
            status = ST_FAIL;
        }
    }
    return status;
}

static const struct {
    const char *name;
    BuiltinFn fn;
} TABLE[] = {
    {"cd", builtin_cd},         {"pwd", builtin_pwd},   {"echo", builtin_echo},
    {"help", builtin_help},     {"exit", builtin_exit}, {"exec", builtin_exec},
    {"umask", builtin_umask},   {"jobs", builtin_jobs}, {"fg", builtin_fg},
    {"bg", builtin_bg},         {"kill", builtin_kill}, {"wait", builtin_wait},
    {"disown", builtin_disown},
};

BuiltinFn find_builtin(const char *name) {
    for (size_t i = 0; i < sizeof TABLE / sizeof *TABLE; i++) {
        if (strcmp(name, TABLE[i].name) == 0)
            return TABLE[i].fn;
    }
    return NULL;
}