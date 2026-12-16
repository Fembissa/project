// jobs.c - таблица заданий, группы процессов, терминал и сигналы.
#include "jobs.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "lexer.h"

#define MAX_JOBS 64
#define err(...) fprintf(stderr, "mysh: " __VA_ARGS__)
#define EXIT_SIGINT (128 + SIGINT)

static Job g_jobs[MAX_JOBS];
static size_t g_count;
static int g_cur = -1;  // номер текущего задания (+)
static int g_prev = -1; // и предыдущего (-)
static pid_t g_shell_pgid;
static bool g_interactive;
static volatile sig_atomic_t g_sigint; // единственные данные обработчика сигнала

static void on_sigint(int sig) {
    (void)sig;
    g_sigint = 1; // Ctrl-C не убивает shell, но и не игнорируется
}

void jobs_signals(bool shell) {
    static const int IGNORED[] = {SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU};
    struct sigaction sa = {.sa_handler = shell ? on_sigint
                                               : SIG_DFL}; // без SA_RESTART: read/wait прерываются
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    for (size_t i = 0; i < sizeof IGNORED / sizeof *IGNORED; i++)
        signal(IGNORED[i], shell ? SIG_IGN : SIG_DFL);
}

void jobs_init(bool interactive) {
    g_interactive = interactive;
    if (!interactive)
        return;
    pid_t fg;
    while ((fg = tcgetpgrp(STDIN_FILENO)) >= 0 && fg != getpgrp())
        kill(0, SIGTTIN); // запущены в фоне - ждём, пока терминал отдадут
    jobs_signals(true);
    g_shell_pgid = getpid();
    if (setpgid(g_shell_pgid, g_shell_pgid) < 0 && errno != EACCES)
        err("setpgid: %s\n", strerror(errno));
    if (tcsetpgrp(STDIN_FILENO, g_shell_pgid) < 0)
        err("tcsetpgrp: %s\n", strerror(errno));
}
static void free_job(Job *j) {
    free(j->cmd);
    free(j->pids);
}

void jobs_child_reset(void) {
    for (size_t i = 0; i < g_count; i++)
        free_job(&g_jobs[i]);
    g_count = 0;
    g_interactive = false;
    jobs_signals(false);
}

// поиск и удалениe

static int find_idx_by_id(int id) {
    for (size_t i = 0; i < g_count; i++) {
        if (g_jobs[i].id == id)
            return (int)i;
    }
    return -1;
}

static void touch_job(int id) {
    if (g_cur != id) {
        g_prev = g_cur;
        g_cur = id;
    }
}

static void remove_job(size_t idx) {
    int id = g_jobs[idx].id;
    free_job(&g_jobs[idx]);
    memmove(&g_jobs[idx], &g_jobs[idx + 1], (g_count - idx - 1) * sizeof(Job));
    g_count--;
    if (g_prev == id)
        g_prev = -1;
    if (g_cur == id) {
        g_cur = g_prev;
        g_prev = -1;
        if (g_cur < 0 && g_count > 0)
            g_cur = g_jobs[g_count - 1].id;
    }
}

// "%n", "%+", "%-", NULL (= текущее) -> индекс в таблице или -1
static int resolve_job_idx(const char *spec) {
    int id = g_cur;
    if (spec != NULL && strcmp(spec, "%-") == 0) {
        id = g_prev;
    } else if (spec != NULL && strcmp(spec, "%+") != 0) {
        char *end = NULL;
        long v = spec[0] == '%' ? strtol(spec + 1, &end, 10) : 0;
        id = (spec[0] == '%' && spec[1] != '\0' && *end == '\0' && v > 0) ? (int)v : -1;
    }
    return id > 0 ? find_idx_by_id(id) : -1;
}

// состояние процессов

static int status_code(int ws) {
    return WIFSIGNALED(ws) ? 128 + WTERMSIG(ws) : WEXITSTATUS(ws);
}

static void record_status(pid_t pid, int ws) {
    for (size_t i = 0; i < g_count; i++) {
        Job *j = &g_jobs[i];
        for (size_t k = 0; k < j->nproc; k++) {
            if (j->pids[k] != pid)
                continue;
            if (WIFSTOPPED(ws)) {
                j->state = JOB_STOPPED;
                j->sig = WSTOPSIG(ws);
                j->notified = false;
                touch_job(j->id);
                return;
            }
            j->pids[k] = 0;
            if (pid == j->last) {
                j->exit_code = status_code(ws);
                j->sig = WIFSIGNALED(ws) ? WTERMSIG(ws) : 0;
            }
            if (--j->left == 0)
                j->state = JOB_DONE;
            return;
        }
    }
}
// одно ожидание любого дочернего процесса; pid или -1 (errno)
static pid_t reap(bool block) {
    int ws;
    pid_t pid = waitpid(-1, &ws, WUNTRACED | (block ? 0 : WNOHANG));
    if (pid > 0)
        record_status(pid, ws);
    return pid;
}

void jobs_update(void) {
    while (reap(false) > 0)
        ;
}

// Ждёт, пока задание id перестанет быть Running. false - прервано Ctrl-C.
static bool wait_state(int id) {
    for (int idx; (idx = find_idx_by_id(id)) >= 0 && g_jobs[idx].state == JOB_RUNNING;) {
        if (reap(true) >= 0)
            continue;
        if (errno == EINTR && g_sigint) {
            g_sigint = 0;
            return false;
        }
        if (errno != EINTR) { // детей больше нет, а задание "бежит": считаем завершённым
            g_jobs[idx].state = JOB_DONE;
            g_jobs[idx].left = 0;
        }
    }
    return true;
}

// добавление и ожидание заданий
int jobs_add(pid_t pgid, pid_t *pids, size_t n, char *cmd, bool bg) {
    for (size_t i = 0; i < g_count && g_count >= MAX_JOBS; i++) { // место освободят завершённые
        if (g_jobs[i].state == JOB_DONE && g_jobs[i].notified)
            remove_job(i--);
    }
    if (g_count >= MAX_JOBS) {
        err("too many jobs\n");
        free(pids);
        free(cmd);
        return -1;
    }
    int id = 1;
    while (find_idx_by_id(id) >= 0)
        id++;
    g_jobs[g_count++] = (Job){.id = id,
                              .pgid = pgid,
                              .pids = pids,
                              .nproc = n,
                              .left = n,
                              .last = pids[n - 1],
                              .cmd = cmd,
                              .state = JOB_RUNNING,
                              .notified = !(bg && g_interactive)};
    if (bg) {
        touch_job(id);
        if (g_interactive)
            fprintf(stderr, "[%d] %d\n", id, (int)pgid);
    }
    return id;
}

// строка задания "[1]+  Running                 sleep 10 &" - для jobs и уведомлений
static void print_job(FILE *out, const Job *j) {
    static const char *const NAMES[] = {"Running", "Stopped", "Done"};
    char mark = j->id == g_cur ? '+' : (j->id == g_prev ? '-' : ' ');
    fprintf(out, "[%d]%c  %-24s %s\n", j->id, mark, NAMES[j->state], j->cmd);
}

// Выводит терминал на задание, при cont - будит его, ждёт остановки или конца,
// возвращает терминал shell. Законченное задание удаляется из таблицы.
int jobs_wait_fg(int id, bool cont) {
    pid_t pgid = g_jobs[find_idx_by_id(id)].pgid;
    if (g_interactive)
        tcsetpgrp(STDIN_FILENO, pgid);
    if (cont && kill(-pgid, SIGCONT) < 0)
        err("kill(SIGCONT): %s\n", strerror(errno));
    wait_state(id);
    if (g_interactive)
        tcsetpgrp(STDIN_FILENO, g_shell_pgid);

    int idx = find_idx_by_id(id);
    Job *j = &g_jobs[idx];
    int code = j->exit_code;
    if (j->state == JOB_STOPPED) {
        code = 128 + j->sig;
        fputc('\n', stderr);
        print_job(stderr, j);
        j->notified = true;
    } else {
        if (g_interactive && j->sig == SIGINT)
            fputc('\n', stderr); // терминал показал "^C", переходим на новую строку
        remove_job((size_t)idx);
    }
    return code;
}

// задание по спецификатору для встроенной name; NULL с сообщением, если не найдено
static Job *pick(const char *name, const char *spec) {
    jobs_update();
    int idx = resolve_job_idx(spec);
    if (idx < 0)
        err("%s: %s: no such job\n", name, spec ? spec : "current");
    return idx < 0 ? NULL : &g_jobs[idx];
}

int jobs_fg(const char *spec) {
    Job *j = g_interactive ? pick("fg", spec) : NULL;
    if (!g_interactive)
        err("fg: no job control\n");
    if (j == NULL)
        return 1;
    printf("%s\n", j->cmd);
    fflush(stdout);
    j->state = JOB_RUNNING;
    j->notified = true;
    touch_job(j->id);

    return jobs_wait_fg(j->id, true);
}

int jobs_bg(const char *spec) {
    Job *j = g_interactive ? pick("bg", spec) : NULL;
    if (!g_interactive)
        err("bg: no job control\n");
    if (j == NULL)
        return 1;
    if (kill(-j->pgid, SIGCONT) < 0) {
        err("bg: kill: %s\n", strerror(errno));
        return 1;
    }

    j->state = JOB_RUNNING;
    j->notified = false;
    touch_job(j->id);
    printf("[%d]+ %s &\n", j->id, j->cmd);
    return 0;
}

// wait без аргумента - все задания; с pid или %n - одно (код возврата - его)
int jobs_wait(const char *spec) {
    int id = 0;
    if (spec == NULL) {
        for (size_t i = 0; i < g_count; i++) {
            if (g_jobs[i].state == JOB_RUNNING && !wait_state(g_jobs[i].id))
                return EXIT_SIGINT;
        }
        for (size_t i = 0; i < g_count; i++) {
            if (g_jobs[i].state == JOB_DONE)
                remove_job(i--);
        }
        return 0;
    }
    if (spec[0] == '%') {
        Job *j = pick("wait", spec);
        if (j == NULL)
            return 127;
        id = j->id;
    } else {
        char *end;
        long pid = strtol(spec, &end, 10);
        if (*spec == '\0' || *end != '\0' || pid <= 0) {
            err("wait: `%s': not a pid or valid job spec\n", spec);
            return 1;
        }
        for (size_t i = 0; i < g_count; i++) {
            for (size_t k = 0; k < g_jobs[i].nproc; k++)
                id = g_jobs[i].pids[k] == pid ? g_jobs[i].id : id;
        }
        if (id == 0) {
            err("wait: pid %ld is not a child of this shell\n", pid);
            return 127;
        }
    }
    if (!wait_state(id))
        return EXIT_SIGINT;
    int idx = find_idx_by_id(id), code = g_jobs[idx].exit_code;
    if (g_jobs[idx].state == JOB_DONE)
        remove_job((size_t)idx);
    return code;
}

int jobs_disown(const char *spec) {
    Job *j = pick("disown", spec);
    if (j != NULL)
        remove_job((size_t)(j - g_jobs)); // процессы живут дальше; их подберёт waitpid(-1)
    return j == NULL;
}

// вывод

int jobs_print_list(void) {
    jobs_update();
    for (size_t i = 0; i < g_count; i++) {
        print_job(stdout, &g_jobs[i]);
        if (g_jobs[i].state == JOB_DONE)
            remove_job(i--);
    }
    return 0;
}

void jobs_notify(void) {
    jobs_update();
    for (size_t i = 0; i < g_count; i++) {
        Job *j = &g_jobs[i];
        if (j->notified || j->state == JOB_RUNNING)
            continue;
        print_job(stderr, j);
        j->notified = true;
        if (j->state == JOB_DONE)
            remove_job(i--);
    }
}

bool jobs_has_stopped(void) {
    jobs_update();
    for (size_t i = 0; i < g_count; i++) {
        if (g_jobs[i].state == JOB_STOPPED)
            return true;
    }
    return false;
}

// kill

// сигнал заданию spec: группе целиком (интерактивно) или каждому живому процессу.
// 0 - успех, -1 - нет такого задания, -2 - ошибка kill (errno)
int jobs_signal(const char *spec, int sig) {
    int idx = resolve_job_idx(spec);
    if (idx < 0)
        return -1;
    const Job *j = &g_jobs[idx];
    if (g_interactive)
        return kill(-j->pgid, sig) < 0 ? -2 : 0;
    int rc = 0;
    for (size_t k = 0; k < j->nproc; k++)
        rc |= j->pids[k] != 0 ? kill(j->pids[k], sig) : 0;
    return rc < 0 ? -2 : 0;
}

void jobs_cleanup(void) {
    for (size_t i = 0; i < g_count; i++) {
        if (g_interactive && g_jobs[i].state != JOB_DONE) {
            kill(-g_jobs[i].pgid, SIGHUP);
            if (g_jobs[i].state == JOB_STOPPED)
                kill(-g_jobs[i].pgid, SIGCONT); // иначе остановленное не получит SIGHUP
        }
        free_job(&g_jobs[i]);
    }
    g_count = 0;
}