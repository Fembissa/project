// exec.c - исполнитель: обходит дерево команд и запускает процессы.
//
// Внешняя программа: fork создаёт копию процесса, в копии execve заменяет образ на программу,
// родитель регистрирует задание и ждёт его (jobs.c). Встроенные команды (cd, exit ...)
// выполняются в самом shell: иначе изменился бы только дочерний процесс.
// Перед запуском слова раскрываются (подстановки, шаблоны имён). Главная функция - первая,
// вспомогательные ниже.

#include "jobs.h"
#include "exec.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "lexer.h"

extern char **environ; // окружение: дочерний процесс получает такое же
// коды возврата
enum { ST_FAIL = 1, ST_USAGE = 2, ST_CANNOT_EXEC = 126, ST_NOT_FOUND = 127 };
#define DEFAULT_PATH "/usr/local/bin:/usr/bin:/bin" // если PATH не задан
#define UNUSED [[maybe_unused]]
#define err(...) fprintf(stderr, "mysh: " __VA_ARGS__)
typedef int (*BuiltinFn)(Shell *sh, int argc, char **argv);

// вспомогательные функции определены ниже
static BuiltinFn find_builtin(const char *name);
static int exec_builtin(Shell *sh, const SimpleCommand *s, int argc, char **argv, BuiltinFn fn);
static int exec_job(Shell *sh, const Node *node, bool bg, char **pre);
static int exec_simple(Shell *sh, const Node *node);
static int exec_pipeline(Shell *sh, const Node *node);
static int apply_redirections(Shell *sh, const RedirList *redirs);
static int expand_argv(Shell *sh, const SimpleCommand *s, char ***argv);
static char *expand_one(Shell *sh, const char *text, const char *mask);
static void argv_free(char **argv);
// главная функция
int exec_node(Shell *sh, const Node *node){
    const Sequence *s = &node->seq; // для PIPELINE, ANDOR, LIST
    int st;
    switch (node->type) {
    case NODE_SIMPLE:
        return exec_simple(sh, node);
    case NODE_SUBSHELL: // ( список ) всегда в отдельном процессе
        return exec_job(sh, node, false, NULL);
    case NODE_GROUP: // { список; } - в самом shell
        err("{ }: not supported\n");
        return ST_FAIL;
    case NODE_PIPELINE:
        return exec_pipeline(sh, node);
    case NODE_ANDOR: // слева направо; следующая команда пропускается, если по коду не нужна
        st = exec_node(sh, s->items[0]);
        for (size_t i = 0; i + 1 < s->count && !sh->exit_requested; i++) {
            sh->last_status = st;
            if (s->ops[i] == OP_AND ? st == 0 : st != 0)
                st = exec_node(sh, s->items[i + 1]);
        }
        return st;
    case NODE_LIST: // команды по очереди; пустой список код не меняет
        st = sh->last_status;
        for (size_t i = 0; i < s->count && !sh->exit_requested; i++) {
            jobs_update(); // подбираем завершившиеся фоновые процессы
            st = s->ops[i] == OP_BG ? exec_job(sh, s->items[i], true, NULL) : exec_node(sh, s->items[i]);
            sh->last_status = st;
        }
        return st;
    }
    return ST_FAIL;
}

// закрывает дескриптор (отрицательный пропускается), об ошибке сообщает
static void close_fd(int fd){
    if (fd >= 0 && close(fd) < 0)
        err("close: %s\n", strerror(errno));
}

// dup2 с повтором при EINTR; 0 или -1
static int dup_to(int from, int to){
    while (dup2(from, to) < 0) {
        if (errno != EINTR)
            return -1;
    }
    return 0;
}

// делает дескриптор to копией from и закрывает from; 0 или -1
static int move_fd(int from, int to){
    if (from == to) // уже на месте: закрывать нельзя
        return 0;
    int rc = dup_to(from, to);
    close_fd(from);
    return rc;
}

// как открывать файл для каждого вида перенаправления
static int open_flags(RedirType t){
    switch (t) {
    case REDIR_IN:
        return O_RDONLY;
    case REDIR_RDWR:
        return O_RDWR | O_CREAT; // создать, но не обрезать
    case REDIR_APPEND:
    case REDIR_APPEND_ERR:
        return O_WRONLY | O_CREAT | O_APPEND;
    default:
        return O_WRONLY | O_CREAT | O_TRUNC;
    }
}

// Применяет перенаправления слева направо; 0 или -1 (сообщение уже напечатано).
static int apply_redirections(Shell *sh, const RedirList *redirs){
    for (size_t i = 0; i < redirs->count; i++) {
        const Redir *r = &redirs->items[i];
        char *file = expand_one(sh, r->file, r->mask); // имя файла тоже раскрывается
        if (file == NULL)
            return -1;
        int fd;
        do
            fd = open(file, open_flags(r->type) | O_CLOEXEC, 0666); // права 0666 с учётом umask (ТЗ); EINTR - повтор
        while (fd < 0 && errno == EINTR);
        if (fd < 0) {
            err("%s: %s\n", file, strerror(errno));
            free(file);
            return -1;
        }
        free(file);
        bool in = r->type == REDIR_IN || r->type == REDIR_RDWR; // читают из stdin
        bool both = r->type == REDIR_OUT_ERR || r->type == REDIR_APPEND_ERR; // &> и &>>: и stderr
        // файл открыт один раз: stdout и stderr - одно описание файла
        int rc = dup_to(fd, in ? STDIN_FILENO : STDOUT_FILENO);
        if (rc == 0 && both)
            rc = dup_to(fd, STDERR_FILENO);
        if (fd > STDERR_FILENO)
            close_fd(fd);
        if (rc < 0) {
            err("%s: %s\n", r->file, strerror(errno));
            return -1;
        }
    }
    return 0;
}

// Сохранение stdin / stdout / stderr на время встроенной команды в самом shell.
enum { SAVE_MIN_FD = 10 }; // копии прячем подальше от 0, 1, 2
static int save_fds(int saved[3]){
    for (int i = 0; i < 3; i++) {
        saved[i] = fcntl(i, F_DUPFD_CLOEXEC, SAVE_MIN_FD);
        if (saved[i] < 0 && errno != EBADF) { // EBADF: дескриптор был закрыт - не ошибка
            err("dup: %s\n", strerror(errno));
            while (i-- > 0)
                close_fd(saved[i]);
            return -1;
        }
    }
    return 0;
}

static void restore_fds(int saved[3]){
    for (int i = 0; i < 3; i++) {
        if (saved[i] >= 0 && move_fd(saved[i], i) < 0)
            err("restoring descriptor %d: %s\n", i, strerror(errno));
    }
}


static int expand_argv(UNUSED Shell *sh, const SimpleCommand *s, char ***argv){
    *argv = xmalloc((s->argc + 1) * sizeof **argv);
    for (size_t i = 0; i < s->argc; i++)
        (*argv)[i] = xstrdup(s->argv[i]);
    (*argv)[s->argc] = NULL;
    return (int)s->argc;
}

static char *expand_one(UNUSED Shell *sh, const char *text, UNUSED const char *mask){
    return xstrdup(text);
}

static void argv_free(char **argv){
    for (size_t i = 0; argv != NULL && argv[i] != NULL; i++)
        free(argv[i]);
    free(argv);
}

// Завершает дочерний процесс: возврата в цикл shell быть не должно.
[[noreturn]] static void child_exit(int status){
    fflush(NULL); // _exit сам не сбрасывает буферы stdio
    _exit(status);
}

// Заменяет процесс на программу argv[0] с окружением envp. Свой поиск по PATH и execve вместо
// execvp: тот при неверном формате файла запустил бы его через /bin/sh и вернул 0, а ТЗ требует 126.
// Возвращает управление только при ошибке: причина напечатана, результат - код 126 (найдена, но
// не запускается) или 127 (не найдена).
int exec_program(char **argv, char **envp, const char *path){
    const char *name = argv[0], *dir = path;
    bool slash = strchr(name, '/') != NULL; // имя с "/" ищется без PATH
    int fail = ENOENT; // ENOENT - нигде не нашли
    char file[PATH_MAX];

    for (dir = dir ? dir : DEFAULT_PATH; dir != NULL;) {
        const char *colon = slash ? NULL : strchr(dir, ':');
        int len = slash ? 0 : colon ? (int)(colon - dir) : (int)strlen(dir);
        snprintf(file, sizeof file, "%.*s%s%s", len, dir, len ? "/" : "", name); // len 0 - само имя
        execve(file, argv, envp);
        if (errno != ENOENT && (slash || errno != ENOTDIR))
            fail = errno; // файл есть, но не запустился - запоминаем причину
        dir = colon ? colon + 1 : NULL;
    }
    err("%s: %s\n", name, fail == ENOENT && !slash ? "command not found" : strerror(fail));
    return fail == ENOENT ? ST_NOT_FOUND : ST_CANNOT_EXEC;
}

// То же для дочернего процесса: возврата в цикл shell быть не должно.
[[noreturn]] static void exec_external(UNUSED Shell *sh, char **argv){
    child_exit(exec_program(argv, environ, getenv("PATH")));
}

//встроенные команды 

// cd [dir]: без аргумента - в HOME; аргумент не больше одного
static int builtin_cd(UNUSED Shell *sh, int argc, char **argv){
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

// pwd: абсолютный путь (getcwd); опций нет
static int builtin_pwd(UNUSED Shell *sh, int argc, char **argv){
    char cwd[PATH_MAX];
    if (argc > 1 && argv[1][0] == '-' && argv[1][1] != '\0') { err("pwd: %s: invalid option\n", argv[1]); return 2; }
    if (getcwd(cwd, sizeof cwd) == NULL) { err("pwd: %s\n", strerror(errno)); return ST_FAIL; }
    puts(cwd);
    return 0;
}

// echo [-n] [аргументы]: через пробел, в конце перевод строки; \n, \t не обрабатываются
static int builtin_echo(UNUSED Shell *sh, int argc, char **argv){
    int i = 1;
    bool newline = true;
    while (i < argc && argv[i][0] == '-' && argv[i][1] == 'n' && // "-n", "-nn" ... как в bash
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

static int builtin_help(UNUSED Shell *sh, UNUSED int argc, UNUSED char **argv){
    puts("built-in commands:\n  cd [dir]       change directory (HOME by default)\n"
         "  pwd            print the current directory\n  echo [-n] ...  print arguments (-n: no newline)\n"
         "  help           show this list\n  exit [code]    leave the shell (default: last status)\n"
         "  exec [cmd ...] replace the shell with cmd / apply redirections\n"
         "  umask [mask]   show or set the file creation mask\n"
         "  jobs           list jobs\n  fg [%n]        move a job to the foreground\n"
         "  bg [%n]        continue a stopped job in the background\n"
         "  kill [-s SIG | -SIG] pid | %n ...   send a signal\n"
         "  wait [pid | %n]  wait for background jobs\n"
         "  disown [%n]    remove a job from the job table"
    );
    return 0;
}

// Можно ли выйти? При остановленных заданиях первая попытка только предупреждает (ТЗ).
bool shell_may_exit(Shell *sh){
    if (sh->interactive && !sh->exit_warned && jobs_has_stopped()) {
        err("exit: there are stopped jobs\n");
        sh->exit_warned = true; // вторая попытка подряд выйдет
        return false;
    }
    return true;
}

// exit [code]: сама exit() не вызывает, а просит об этом (exit_requested): main выйдет сам и
// освободит память. Без аргумента - код последней команды (ТЗ); код приводится к 0..255.
static int builtin_exit(Shell *sh, int argc, char **argv){
    char *end;
    errno = 0;
    long v = argc > 1 ? strtol(argv[1], &end, 10) : sh->last_status;
    if (argc > 1 && (*argv[1] == '\0' || *end != '\0' || errno == ERANGE)) {
        err("exit: %s: numeric argument required\n", argv[1]);
        v = 2; // как в bash: выходим всё равно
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
// (см. exec_builtin). Вернуться отсюда можно только при ошибке запуска.
static int builtin_exec(Shell *sh, int argc, char **argv){
    if (argc == 1)
        return 0;
    char **envp = environ;
    const char *path = getenv("PATH");
    fflush(NULL);
    jobs_signals(false); // игнорируемые сигналы пережили бы exec
    int st = exec_program(argv + 1, envp, path);
    if (sh->interactive)
        jobs_signals(true);
    else
        sh->exit_requested = true; // неинтерактивный shell при неудаче завершается
    return st;
}
 
// jobs, fg, bg, wait, disown - обёртки над таблицей заданий (jobs.c)
#define JOB_BUILTIN(fn, call, name)                          \
    static int fn(UNUSED Shell *sh, int argc, char **argv)   \
    {                                                        \
        if (argc > 2) {                                      \
            err(name ": too many arguments\n");              \
            return ST_FAIL;                                  \
        }                                                    \
        return call(argc > 1 ? argv[1] : NULL);              \
    }
JOB_BUILTIN(builtin_fg, jobs_fg, "fg")
JOB_BUILTIN(builtin_bg, jobs_bg, "bg")
JOB_BUILTIN(builtin_wait, jobs_wait, "wait")
JOB_BUILTIN(builtin_disown, jobs_disown, "disown")

static int builtin_jobs(UNUSED Shell *sh, int argc, UNUSED char **argv){
    if (argc > 1) {
        err("jobs: too many arguments\n");
        return ST_FAIL;
    }
    return jobs_print_list();
}

// kill [-s СИГНАЛ | -СИГНАЛ] pid | %n ...
enum { MAX_SIG = 64 }; // номера сигналов больше не бывают

static int parse_signal(const char *spec){
    static const char *const NAMES[] = {"HUP", "INT", "QUIT", "KILL", "TERM", "STOP", "TSTP",
                                        "CONT", "USR1", "USR2"};
    static const int SIGS[] = {SIGHUP, SIGINT, SIGQUIT, SIGKILL, SIGTERM,
                               SIGSTOP, SIGTSTP, SIGCONT, SIGUSR1, SIGUSR2};
    char *end;
    long num = strtol(spec, &end, 10);
    if (*spec != '\0' && *end == '\0')
        return num > 0 && num < MAX_SIG ? (int)num : -1;
    spec += strncmp(spec, "SIG", 3) == 0 ? 3 : 0;
    for (size_t i = 0; i < sizeof SIGS / sizeof *SIGS; i++) {
        if (strcmp(spec, NAMES[i]) == 0)
            return SIGS[i];
    }
    return -1;
}

static int builtin_kill(UNUSED Shell *sh, int argc, char **argv){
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
        char *end = NULL;
        bool job = argv[i][0] == '%';
        long pid = job ? 0 : strtol(argv[i], &end, 10);
        int rc = job ? jobs_signal(argv[i], sig) : 0;
        if (!job && (*argv[i] == '\0' || *end != '\0' || pid <= 0)) {
            err("kill: %s: arguments must be process or job IDs\n", argv[i]);
            status = ST_FAIL;
            continue;
        }
        if (!job && kill((pid_t)pid, sig) < 0)
            rc = -2;
        if (rc != 0) {
            err("kill: %s: %s\n", argv[i], rc == -1 ? "no such job" : strerror(errno));
            status = ST_FAIL;
        }
    }
    return status;
}

// umask

static int builtin_umask(UNUSED Shell *sh, int argc, char **argv)
{
    if (argc > 2) {
        err("umask: too many arguments\n");
        return 1;
    }
    mode_t cur = umask(0); // прочитать можно только установив новое значение
    umask(cur);
    if (argc == 1) {
        printf("%04o\n", (unsigned)cur);
        return 0;
    }
    char *end;
    long v = strtol(argv[1], &end, 8);
    if (*argv[1] == '\0' || *end != '\0' || v < 0 || v > 0777) {
        err("umask: %s: invalid octal number\n", argv[1]);
        return 1;
    }
    umask((mode_t)v);
    return 0;
}

static const struct { const char *name; BuiltinFn fn; } TABLE[] = {
    {"cd", builtin_cd},         {"pwd", builtin_pwd},     {"echo", builtin_echo},
    {"help", builtin_help},     {"exit", builtin_exit},   {"exec", builtin_exec},
    {"umask", builtin_umask},   {"jobs", builtin_jobs},   {"fg", builtin_fg},
    {"bg", builtin_bg},         {"kill", builtin_kill},   {"wait", builtin_wait},
    {"disown", builtin_disown},
};
#define TABLE_LEN (sizeof TABLE / sizeof *TABLE)

static BuiltinFn find_builtin(const char *name){
    for (size_t i = 0; i < TABLE_LEN; i++) {
        if (strcmp(name, TABLE[i].name) == 0)
            return TABLE[i].fn;
    }
    return NULL;
}

// Встроенная команда выполняется в самом shell (без fork). Перенаправления применяются
// здесь же: stdin, stdout и stderr сохраняются и после команды ВСЕГДА возвращаются.
// Исключение - exec: её перенаправления остаются навсегда (ТЗ).
static int exec_builtin(Shell *sh, const SimpleCommand *s, int argc, char **argv, BuiltinFn fn){
    bool keep = strcmp(argv[0], "exec") == 0;
    bool save = s->redirs.count > 0 && !keep;
    int saved[3];
    if (save && save_fds(saved) < 0)
        return ST_FAIL;
    int status = apply_redirections(sh, &s->redirs) < 0 ? ST_FAIL : fn(sh, argc, argv); // ТЗ: ошибка файла - код 1
    if (fflush(stdout) != 0 || ferror(stdout)) { // пока stdout ещё перенаправлен
        err("%s: write error: %s\n", argv[0], strerror(errno));
        clearerr(stdout);
        status = status ? status : ST_FAIL;
    }
    if (save)
        restore_fds(saved);
    return status;
}

// Что нужно знать дочернему процессу кроме самого узла.
typedef struct {
    int in_fd, out_fd; // станут его stdin / stdout (-1: не трогать)
    int unused;        // ненужный ему конец канала
    pid_t pgid;        // группа задания (0: процесс создаёт новую)
    bool bg;           // команда в фоне
    bool err_to_out;   // "|&": stderr туда же, куда stdout (после своих перенаправлений)
    char **pre;        // уже раскрытые слова простой команды или NULL
} Launch;

// Код дочернего процесса. Перенаправления первыми (они сильнее каналов). Подоболочка
// выполняет в этом процессе весь свой список, поэтому её cd и exit родителя не затрагивают.
[[noreturn]] static void child_run(Shell *sh, const Node *node, const Launch *l){
    char **argv = NULL;
    const RedirList *redirs = &node->subshell.redirs; // и для группы { }
    if (node->type == NODE_SIMPLE) {
        redirs = &node->simple.redirs;
        argv = l->pre;
        if (argv == NULL && expand_argv(sh, &node->simple, &argv) < 0)
            child_exit(ST_FAIL);
        } else if (node->type != NODE_SUBSHELL && node->type != NODE_GROUP) {
        child_exit(exec_node(sh, node)); // например "a && b &": цепочка целиком
    }
    if (apply_redirections(sh, redirs) < 0)
        child_exit(ST_FAIL);
    if (l->err_to_out && dup2(STDOUT_FILENO, STDERR_FILENO) < 0)
        child_exit(ST_FAIL);

    if (node->type != NODE_SIMPLE)
        child_exit(exec_node(sh, node->subshell.body));
    if (argv[0] == NULL) // слова раскрылись в ничто
        child_exit(0);
    int argc = 0;
    while (argv[argc] != NULL)
        argc++;
    BuiltinFn fn = find_builtin(argv[0]);
    if (fn != NULL) // встроенная в конвейере или в фоне работает в ребёнке
        child_exit(fn(sh, argc, argv));
    exec_external(sh, argv);
}

// Запускает node в дочернем процессе. in_fd / out_fd станут его stdin / stdout (-1: не
// Запускает node в дочернем процессе по описанию l. Возвращает pid или -1.
static pid_t spawn(Shell *sh, const Node *node, const Launch *l){
    fflush(NULL); // иначе несброшенный буфер stdio попадёт и в копию процесса
    pid_t pid = fork();
    if (pid != 0) {
        if (pid < 0)
            err("fork: %s\n", strerror(errno));
        return pid;
    }

    // дальше мы в дочернем процессе
    bool was_interactive = sh->interactive;
    if (was_interactive) { // setpgid и tcsetpgrp - и тут, и в родителе: кто успеет первым
        setpgid(0, l->pgid);
        if (!l->bg)
            tcsetpgrp(STDIN_FILENO, getpgrp());
    }
    sh->interactive = false;
    jobs_child_reset(); // сигналы по умолчанию, чужие задания не наши
    if (l->bg && !was_interactive) { // фоновая команда без терминала не слушает Ctrl-C
        signal(SIGINT, SIG_IGN);
        signal(SIGQUIT, SIG_IGN);
    }
    int in_fd = l->in_fd;
    if (l->bg && !was_interactive && in_fd < 0 && (in_fd = open("/dev/null", O_RDONLY)) < 0)
        child_exit(ST_FAIL);
    close_fd(l->unused);
    if ((in_fd >= 0 && move_fd(in_fd, STDIN_FILENO) < 0) ||
        (l->out_fd >= 0 && move_fd(l->out_fd, STDOUT_FILENO) < 0)) {
        err("dup2: %s\n", strerror(errno));
        child_exit(ST_FAIL);
    }
    child_run(sh, node, l);
}

// Запускает узел как задание: конвейер cmd1 | cmd2 | ... или одну команду. Процессы стартуют
// сразу, stdout каждого соединён через pipe со stdin следующего. Каждый процесс держит
// открытыми только свои концы каналов: иначе читающий не получит конец файла и конвейер
// зависнет. Все процессы - в одной группе. Код - у последней команды. bg: не ждать (код 0).
// pre - уже раскрытые слова простой команды (или NULL).
static int exec_job(Shell *sh, const Node *node, bool bg, char **pre){
    // в фоне конвейер с "!" или "time" идёт одной обёрткой (child_run -> exec_node)
    bool multi = node->type == NODE_PIPELINE && (!bg || (!node->seq.negate && !node->seq.timed));
    size_t n = multi ? node->seq.count : 1, started = 0;
    pid_t *pids = xmalloc(n * sizeof *pids);
    pid_t pgid = 0;
    int prev_read = -1; // читающий конец прошлого канала: stdin очередной команды
    for (size_t i = 0; i < n; i++) {
        int fds[2] = {-1, -1}; // канал к следующей команде: [0] чтение, [1] запись
        if (i + 1 < n && pipe(fds) < 0) {
            err("pipe: %s\n", strerror(errno));
            break;
        }
        // "|&" относится к ПИШУЩЕЙ команде: ей нужно 2>&1 в канал
        Launch l = {.in_fd = prev_read, .out_fd = fds[1], .unused = fds[0], .pgid = pgid,
                    .bg = bg, .pre = pre,
                    .err_to_out = multi && i + 1 < n && node->seq.ops[i] == OP_PIPE_ERR};
        pid_t pid = spawn(sh, multi ? node->seq.items[i] : node, &l);
        close_fd(prev_read); // родителю эти концы больше не нужны
        close_fd(fds[1]);
        prev_read = fds[0]; // его получит следующая команда
        if (pid < 0)
            break;
        if (pgid == 0)
            pgid = pid;
        if (sh->interactive) // дублирует вызов в дочернем процессе (порядок не определён)
            setpgid(pid, pgid);
        pids[started++] = pid;
    }
    close_fd(prev_read); // остался открpid_t pgid = 0;ытым, если вышли по ошибке
    if (started == 0) {
        free(pids);
        return ST_FAIL;
    }
    // таблица заданий владеет pids и текстом команды; ждёт задание jobs.c
    int id = jobs_add(pgid, pids, started, ast_format(node, bg), bg);
    if (id < 0)
        return ST_FAIL;
    if (bg)
        return started == n ? 0 : ST_FAIL;
    int status = jobs_wait_fg(id, false);
    return started == n ? status : ST_FAIL;
}

// Простая команда: раскрываем слова; встроенная - в самом shell, остальное - внешней программой.
static int exec_simple(Shell *sh, const Node *node){
    char **argv;
    int argc = expand_argv(sh, &node->simple, &argv);
    if (argc < 0)
        return ST_FAIL;
    int st = 0;
    if (argc > 0) {
        if (strcmp(argv[0], "exit") != 0)
            sh->exit_warned = false; // предупреждение действует на ближайший exit подряд
        BuiltinFn fn = find_builtin(argv[0]);
        st = fn ? exec_builtin(sh, &node->simple, argc, argv, fn) : exec_job(sh, node, false, argv);
    }
    argv_free(argv);
    return st;
}

// Пока без допов 6 и 7: конвейер выполняется как есть.
static int exec_pipeline(Shell *sh, const Node *node){
    return node->seq.count == 1 ? exec_node(sh, node->seq.items[0]) : exec_job(sh, node, false, NULL);
}
