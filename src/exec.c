// exec.c - исполнитель: обходит дерево команд и запускает процессы.

// Внешняя программа: fork создаёт копию процесса, в копии execve заменяет образ на программу,
// родитель регистрирует задание и ждёт его. Встроенные команды (cd, exit ...)
// выполняются в самом shell: иначе изменился бы только дочерний процесс.

#include "exec.h"
#include "builtins.h"
#include "glob.h"
#include "jobs.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include "lexer.h"

extern char **environ; // окружение: дочерний процесс получает такое же
// коды возврата
enum { ST_FAIL = 1, ST_CANNOT_EXEC = 126, ST_NOT_FOUND = 127 };
#define DEFAULT_PATH "/usr/local/bin:/usr/bin:/bin" // если PATH не задан
#define err(...) fprintf(stderr, "mysh: " __VA_ARGS__)

// вспомогательные функции определены ниже
static int exec_simple(Shell *sh, const Node *node);
static int exec_job(Shell *sh, const Node *node, bool bg);
static int exec_group(Shell *sh, const Node *node);
static int expand_argv(const SimpleCommand *s, char ***out);
static void argv_free(char **argv);
static int exec_pipeline(Shell *sh, const Node *node);

// главная функция
int exec_node(Shell *sh, const Node *node) {
    const Sequence *s = &node->seq; // для ANDOR и LIST
    int st;
    switch (node->type) {
    case NODE_SIMPLE:
        return exec_simple(sh, node);
    case NODE_SUBSHELL: // ( список ) всегда в отдельном процессе
        return exec_job(sh, node, false);
    case NODE_GROUP: // { список; } - в самом shell (доп 6)
        return exec_group(sh, node);
    case NODE_PIPELINE: // cmd1 | cmd2 ...; "!" и "time" (допы 6 и 7)
        return exec_pipeline(sh, node);
    case NODE_ANDOR: // слева направо; следующая команда пропускается, если по коду не нужна
        st = exec_node(sh, s->items[0]);
        for (size_t i = 0; i + 1 < s->count && !sh->exit_requested; i++) {
            sh->last_status = st; // нужно встроенной exit без аргумента
            if (s->ops[i] == OP_AND ? st == 0 : st != 0)
                st = exec_node(sh, s->items[i + 1]);
        }
        return st;
    case NODE_LIST: // команды по очереди; пустой список код не меняет
        st = sh->last_status;
        for (size_t i = 0; i < s->count && !sh->exit_requested; i++) {
            jobs_update(); // подбираем завершившиеся фоновые процессы
            st = s->ops[i] == OP_BG ? exec_job(sh, s->items[i], true) : exec_node(sh, s->items[i]);
            sh->last_status = st;
        }
        return st;
    }
    return ST_FAIL;
}

// перенаправления и дескрипторы

// закрывает дескриптор (отрицательный пропускается), об ошибке сообщает
static void close_fd(int fd) {
    if (fd >= 0 && close(fd) < 0)
        err("close: %s\n", strerror(errno));
}

// dup2 с повтором при EINTR; 0 или -1
static int dup_to(int from, int to) {
    while (dup2(from, to) < 0) {
        if (errno != EINTR)
            return -1;
    }
    return 0;
}

// делает дескриптор to копией from и закрывает from; 0 или -1
static int move_fd(int from, int to) {
    if (from == to) // уже на месте: закрывать нельзя
        return 0;
    int rc = dup_to(from, to);
    close_fd(from);
    return rc;
}

// Применяет перенаправления слева направо; 0 или -1 (сообщение уже напечатано).
static int apply_redirections(const RedirList *redirs) {
    for (size_t i = 0; i < redirs->count; i++) {
        const Redir *r = &redirs->items[i];
        int flags = O_WRONLY | O_CREAT | O_TRUNC; // > и &>
        switch (r->type) {
        case REDIR_IN:
            flags = O_RDONLY;
            break;
        case REDIR_RDWR:
            flags = O_RDWR | O_CREAT;
            break; // создать, но не обрезать
        case REDIR_APPEND:
        case REDIR_APPEND_ERR:
            flags = O_WRONLY | O_CREAT | O_APPEND;
            break;
        default:
            break;
        }
        int fd;
        do
            fd = open(r->file, flags | O_CLOEXEC, 0666); // права 0666 с учётом umask
        while (fd < 0 && errno == EINTR);
        if (fd < 0) {
            err("%s: %s\n", r->file, strerror(errno));
            return -1;
        }
        bool in = r->type == REDIR_IN || r->type == REDIR_RDWR;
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
static int save_fds(int saved[3]) {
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

static void restore_fds(int saved[3]) {
    for (int i = 0; i < 3; i++) {
        if (saved[i] >= 0 && move_fd(saved[i], i) < 0)
            err("restoring descriptor %d: %s\n", i, strerror(errno));
    }
}

// запуск программы

// Завершает дочерний процесс: возврата в цикл shell быть не должно.
[[noreturn]] static void child_exit(int status) {
    fflush(NULL); // _exit сам не сбрасывает буферы stdio
    _exit(status);
}

// Заменяет процесс программой argv[0]. Свой поиск по PATH и execve вместо execvp: тот при
// неверном формате файла запустил бы его через /bin/sh и вернул 0, а ТЗ требует 126.
// Возвращает управление только при ошибке: причина напечатана, результат - код 126 (найдена,
// но не запускается) или 127 (не найдена).
int exec_program(char **argv) {
    const char *name = argv[0], *path = getenv("PATH");
    if (*name == '\0') { // пустое имя ('' или ""): как в bash - "command not found"
        err(": command not found\n");
        return ST_NOT_FOUND;
    }
    bool slash = strchr(name, '/') != NULL; // имя с "/" ищется без PATH
    int fail = ENOENT;                      // ENOENT - нигде не нашли
    char file[PATH_MAX];

    for (const char *dir = path ? path : DEFAULT_PATH; dir != NULL;) {
        const char *colon = slash ? NULL : strchr(dir, ':');
        int len = slash ? 0 : colon ? (int)(colon - dir) : (int)strlen(dir);
        snprintf(file, sizeof file, "%.*s%s%s", len, dir, len ? "/" : "", name); // len 0 - само имя
        execve(file, argv, environ);
        if (errno != ENOENT && (slash || errno != ENOTDIR))
            fail = errno; // файл есть, но не запустился - запоминаем причину
        dir = colon ? colon + 1 : NULL;
    }
    err("%s: %s\n", name, fail == ENOENT && !slash ? "command not found" : strerror(fail));
    return fail == ENOENT ? ST_NOT_FOUND : ST_CANNOT_EXEC;
}

// процессы заданий

// Встроенная команда выполняется в самом shell (без fork). Перенаправления применяются
// здесь же: stdin, stdout и stderr сохраняются и после команды ВСЕГДА возвращаются.
// Исключение - exec: её перенаправления остаются навсегда (ТЗ).
static int exec_builtin(Shell *sh, const SimpleCommand *s, int argc, char **argv, BuiltinFn fn) {
    bool save = s->redirs.count > 0 && fn != find_builtin("exec");
    int saved[3];
    if (save && save_fds(saved) < 0)
        return ST_FAIL;
    int status = apply_redirections(&s->redirs) < 0 ? ST_FAIL : fn(sh, argc, argv);
    if (fflush(stdout) != 0 || ferror(stdout)) {
        err("%s: write error: %s\n", argv[0], strerror(errno));
        clearerr(stdout);
        status = status ? status : ST_FAIL;
    }
    if (save)
        restore_fds(saved);
    return status;
}

// Простая команда: встроенная - в самом shell, остальное - внешней программой как задание.
static int exec_simple(Shell *sh, const Node *node) {
    const char *name = node->simple.argv[0];
    if (strcmp(name, "exit") != 0)
        sh->exit_warned = false; // предупреждение действует на ближайший exit подряд
    BuiltinFn fn = find_builtin(name);
    if (fn == NULL) // внешняя: слова раскроются в дочернем процессе (child_run)
        return exec_job(sh, node, false);
    char **argv;
    int argc = expand_argv(&node->simple, &argv);
    int st = exec_builtin(sh, &node->simple, argc, argv, fn);
    argv_free(argv);
    return st;
}

// Код дочернего процесса: перенаправления (они сильнее каналов), затем сама команда.
// Подоболочка выполняет в этом процессе весь свой список, поэтому её cd и exit родителя
// не затрагивают; встроенная в конвейере или в фоне тоже работает здесь, а не в shell.
// err_to_out - оператор "|&": stderr туда же, куда stdout (после своих перенаправлений).
[[noreturn]] static void child_run(Shell *sh, const Node *node, bool err_to_out) {
    bool simple = node->type == NODE_SIMPLE;
    if (!simple && node->type != NODE_SUBSHELL && node->type != NODE_GROUP)
        child_exit(exec_node(sh, node)); // например "a && b &": цепочка целиком
    if (apply_redirections(simple ? &node->simple.redirs : &node->subshell.redirs) < 0)
        child_exit(ST_FAIL);
    if (err_to_out && dup2(STDOUT_FILENO, STDERR_FILENO) < 0)
        child_exit(ST_FAIL);
    if (!simple)
        child_exit(exec_node(sh, node->subshell.body));
    char **argv;
    int argc = expand_argv(&node->simple, &argv); // раскрытие имён файлов (доп 4)
    BuiltinFn fn = find_builtin(argv[0]);
    if (fn != NULL)
        child_exit(fn(sh, argc, argv));
    child_exit(exec_program(argv));
}

// Запускает node в дочернем процессе. in_fd / out_fd станут его stdin / stdout (-1: не трогать),
// unused - ненужный ему конец канала, pgid - группа задания (0: создать новую), bg - фон.
static pid_t spawn(Shell *sh, const Node *node, int in_fd, int out_fd, int unused, pid_t pgid,
                   bool bg, bool err_to_out) {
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
        setpgid(0, pgid);
        if (!bg)
            tcsetpgrp(STDIN_FILENO, getpgrp());
    }
    sh->interactive = false;
    jobs_child_reset();           // сигналы по умолчанию, чужие задания не наши
    if (bg && !was_interactive) { // фоновая команда без терминала не слушает Ctrl-C и stdin
        signal(SIGINT, SIG_IGN);
        signal(SIGQUIT, SIG_IGN);
        if (in_fd < 0 && (in_fd = open("/dev/null", O_RDONLY)) < 0)
            child_exit(ST_FAIL);
    }
    close_fd(unused);
    if ((in_fd >= 0 && move_fd(in_fd, STDIN_FILENO) < 0) ||
        (out_fd >= 0 && move_fd(out_fd, STDOUT_FILENO) < 0)) {
        err("dup2: %s\n", strerror(errno));
        child_exit(ST_FAIL);
    }
    child_run(sh, node, err_to_out);
}

// Запускает узел как задание: конвейер cmd1 | cmd2 | ... или одну команду. Процессы стартуют
// сразу, stdout каждого соединён через pipe со stdin следующего. Каждый процесс держит
// открытыми только свои концы каналов: иначе читающий не получит конец файла и конвейер
// зависнет. Все процессы - в одной группе. Код - у последней команды. bg: не ждать (код 0).
static int exec_job(Shell *sh, const Node *node, bool bg) {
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
        bool both = multi && i + 1 < n && node->seq.ops[i] == OP_PIPE_ERR;
        pid_t pid =
            spawn(sh, multi ? node->seq.items[i] : node, prev_read, fds[1], fds[0], pgid, bg, both);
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
    close_fd(prev_read); // остался открытым, если вышли по ошибке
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

// { список; } и конвейер с "!" и "time" (допы 6 и 7)

// { список; } выполняется в самом shell: перенаправления группы применяются с сохранением и
// восстановлением дескрипторов (как у встроенной команды). В конвейере или в фоне группа
// запускается в дочернем процессе (child_run).
static int exec_group(Shell *sh, const Node *node) {
    int saved[3];
    bool save = node->subshell.redirs.count > 0;
    if (save && save_fds(saved) < 0)
        return ST_FAIL;
    int st = apply_redirections(&node->subshell.redirs) < 0 ? ST_FAIL
                                                            : exec_node(sh, node->subshell.body);
    fflush(stdout); // пока stdout ещё перенаправлен
    if (save)
        restore_fds(saved);
    return st;
}

// секунды между двумя моментами / из struct timeval
static double elapsed(const struct timespec *a, const struct timespec *b) {
    return (double)(b->tv_sec - a->tv_sec) + (double)(b->tv_nsec - a->tv_nsec) / 1e9;
}

static double tv_sec(const struct timeval *tv) {
    return (double)tv->tv_sec + (double)tv->tv_usec / 1e6;
}

// время в формате bash: "1m02.345s" (округление до миллисекунд)
static void print_clock(const char *label, double sec) {
    long ms = (long)(sec * 1000.0 + 0.5);
    fprintf(stderr, "%s\t%ldm%ld.%03lds\n", label, ms / 60000, (ms / 1000) % 60, ms % 1000);
}

// Конвейер: "!" инвертирует код (0 -> 1, иначе -> 0); "time" измеряет конвейер целиком и печатает
// real / user / sys в stderr: user и sys - суммарно по всем завершённым потомкам (getrusage).
static int exec_pipeline(Shell *sh, const Node *node) {
    const Sequence *s = &node->seq;
    struct timespec t0, t1;
    struct rusage r0, r1;
    if (s->timed) {
        clock_gettime(CLOCK_MONOTONIC, &t0);
        getrusage(RUSAGE_CHILDREN, &r0);
    }
    // одна команда: не процесс-обёртка, встроенная остаётся в shell (например "! cd /tmp")
    int st = s->count == 1 ? exec_node(sh, s->items[0]) : exec_job(sh, node, false);
    if (s->negate)
        st = st == 0 ? 1 : 0;
    if (s->timed) {
        clock_gettime(CLOCK_MONOTONIC, &t1);
        getrusage(RUSAGE_CHILDREN, &r1);
        fprintf(stderr, "\n");
        print_clock("real", elapsed(&t0, &t1));
        print_clock("user", tv_sec(&r1.ru_utime) - tv_sec(&r0.ru_utime));
        print_clock("sys", tv_sec(&r1.ru_stime) - tv_sec(&r0.ru_stime));
    }
    return st;
}
// раскрытие имён файлов (доп 4)

// Слова простой команды -> argv: слово с * ? [ вне кавычек заменяется отсортированным списком
// подходящих путей, нет совпадений - остаётся как есть. Что было в кавычках, говорит карта слова
// : метка 'p' - символ вне кавычек, остальные ('d', 's') - в кавычках или после "\".
// Возвращает argc; *out оканчивается NULL (освободить: argv_free).
static int expand_argv(const SimpleCommand *s, char ***out) {
    char **v = xmalloc((s->argc + 1) * sizeof *v);
    size_t n = 0, cap = s->argc + 1;
    for (size_t i = 0; i < s->argc; i++) {
        size_t len = strlen(s->argv[i]);
        char *quoted = xmalloc(len + 1); // quoted[k] != 0 - символ в кавычках, шаблоном не является
        for (size_t k = 0; k < len; k++)
            quoted[k] = s->masks[i][k] != 'p';
        char **found;
        size_t cnt = 0;
        bool globbed = glob_expand(s->argv[i], quoted, &found, &cnt);
        free(quoted);
        if (n + (globbed ? cnt : 1) + 1 > cap) {
            cap = (n + (globbed ? cnt : 1) + 1) * 2;
            v = xrealloc(v, cap * sizeof *v);
        }
        if (globbed) {
            memcpy(v + n, found, cnt * sizeof *v); // строки теперь принадлежат v
            n += cnt;
            free(found);
        } else {
            v[n++] = xstrdup(s->argv[i]);
        }
    }
    v[n] = NULL;
    *out = v;
    return (int)n;
}

static void argv_free(char **argv) {
    for (size_t i = 0; argv[i] != NULL; i++)
        free(argv[i]);
    free(argv);
}