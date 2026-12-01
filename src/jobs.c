// jobs.c - реализация таблицы заданий и работы с группами процессов.
#include "jobs.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_JOBS 64
#define err(...) fprintf(stderr, "mysh: " __VA_ARGS__)

static Job g_jobs[MAX_JOBS];
static size_t g_job_count = 0;
static int g_current_job = -1;  // маркер '+'
static int g_previous_job = -1; // маркер '-'
static pid_t g_shell_pgid = -1;
static int g_term_fd = STDIN_FILENO;
static bool g_interactive = false;

// Ищет свободный номер задания начиная с 1
static int alloc_job_id(void)
{
    int id = 1;
    for (;;) {
        bool used = false;
        for (size_t i = 0; i < g_job_count; i++) {
            if (g_jobs[i].id == id) {
                used = true;
                break;
            }
        }
        if (!used)
            return id;
        id++;
    }
}

static int find_job_idx_by_id(int id)
{
    for (size_t i = 0; i < g_job_count; i++) {
        if (g_jobs[i].id == id)
            return (int)i;
    }
    return -1;
}

static void update_markers(int touched_id)
{
    if (touched_id < 0)
        return;
    if (g_current_job != touched_id) {
        g_previous_job = g_current_job;
        g_current_job = touched_id;
    }
}

static void remove_job_at(size_t idx)
{
    int removed_id = g_jobs[idx].id;
    free(g_jobs[idx].cmd);
    memmove(&g_jobs[idx], &g_jobs[idx + 1], (g_job_count - idx - 1) * sizeof(Job));
    g_job_count--;

    if (g_current_job == removed_id) {
        g_current_job = g_job_count > 0 ? g_jobs[g_job_count - 1].id : -1;
    }
    if (g_previous_job == removed_id) {
        g_previous_job = -1;
    }
}

void jobs_init(bool interactive)
{
    g_interactive = interactive;
    if (!g_interactive)
        return;

    g_term_fd = STDIN_FILENO;
    // Игнорируем сигналы управления терминалом/остановки в самом shell
    signal(SIGINT, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);
    signal(SIGTTOU, SIG_IGN);

    g_shell_pgid = getpid();
    if (setpgid(g_shell_pgid, g_shell_pgid) < 0) {
        perror("mysh: setpgid");
    }
    if (tcsetpgrp(g_term_fd, g_shell_pgid) < 0) {
        perror("mysh: tcsetpgrp");
    }
}

int jobs_add(pid_t pgid, const char *cmd, bool bg)
{
    if (g_job_count >= MAX_JOBS) {
        err("too many jobs\n");
        return -1;
    }
    int id = alloc_job_id();
    Job *j = &g_jobs[g_job_count++];
    j->id = id;
    j->pgid = pgid;
    j->cmd = strdup(cmd ? cmd : "");
    j->state = JOB_RUNNING;
    j->exit_code = 0;
    j->notified = !bg; // для фоновых заданий уведомление выведем позже

    if (bg) {
        update_markers(id);
        printf("[%d] %d\n", j->id, (int)j->pgid);
    }
    return id;
}

void jobs_update(void)
{
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG | WUNTRACED)) > 0) {
        for (size_t i = 0; i < g_job_count; i++) {
            // Упрощённо считаем pgid равным pid лидера группы
            if (g_jobs[i].pgid == pid) {
                if (WIFSTOPPED(status)) {
                    g_jobs[i].state = JOB_STOPPED;
                    g_jobs[i].notified = false;
                    update_markers(g_jobs[i].id);
                } else {
                    g_jobs[i].state = JOB_DONE;
                    g_jobs[i].exit_code = WIFSIGNALED(status)
                        ? 128 + WTERMSIG(status)
                        : WEXITSTATUS(status);
                    g_jobs[i].notified = false;
                }
                break;
            }
        }
    }
    if (pid < 0 && errno != ECHILD && errno != EINTR) {
        perror("mysh: waitpid");
    }
}

int jobs_print_list(void)
{
    jobs_update();
    for (size_t i = 0; i < g_job_count; i++) {
        const Job *j = &g_jobs[i];
        char mark = ' ';
        if (j->id == g_current_job)
            mark = '+';
        else if (j->id == g_previous_job)
            mark = '-';

        const char *st_str = "Running";
        if (j->state == JOB_STOPPED)
            st_str = "Stopped";
        else if (j->state == JOB_DONE)
            st_str = "Done";

        printf("[%d]%c  %-24s %s\n", j->id, mark, st_str, j->cmd);
        if (j->state == JOB_DONE) {
            remove_job_at(i);
            i--;
        }
    }
    return 0;
}

static int resolve_job_spec(const char *spec)
{
    if (!spec || strcmp(spec, "%+") == 0)
        return g_current_job;
    if (strcmp(spec, "%-") == 0)
        return g_previous_job;
    if (spec[0] == '%') {
        char *end = NULL;
        long id = strtol(spec + 1, &end, 10);
        if (spec[1] == '\0' || *end != '\0' || id <= 0)
            return -1;
        return (int)id;
    }
    return -1;
}

int jobs_fg(const char *spec, bool interactive)
{
    if (!interactive) {
        err("fg: no job control\n");
        return 1;
    }
    jobs_update();
    int id = resolve_job_spec(spec);
    int idx = id > 0 ? find_job_idx_by_id(id) : -1;
    if (idx < 0) {
        err("fg: %s: no such job\n", spec ? spec : "current");
        return 1;
    }

    Job *j = &g_jobs[idx];
    printf("%s\n", j->cmd);
    j->state = JOB_RUNNING;
    j->notified = true;
    update_markers(j->id);

    if (tcsetpgrp(g_term_fd, j->pgid) < 0)
        perror("mysh: tcsetpgrp");
    if (kill(-j->pgid, SIGCONT) < 0)
        perror("mysh: kill(SIGCONT)");

    int status;
    pid_t w;
    do {
        w = waitpid(-j->pgid, &status, WUNTRACED);
    } while (w < 0 && errno == EINTR);

    if (tcsetpgrp(g_term_fd, g_shell_pgid) < 0)
        perror("mysh: tcsetpgrp");

    int code = 0;
    if (w > 0 && WIFSTOPPED(status)) {
        j->state = JOB_STOPPED;
        j->notified = false;
        code = 128 + WSTOPSIG(status);
    } else {
        code = (w > 0 && WIFSIGNALED(status))
            ? 128 + WTERMSIG(status)
            : (w > 0 ? WEXITSTATUS(status) : 0);
        remove_job_at((size_t)idx);
    }
    return code;
}

int jobs_bg(const char *spec, bool interactive)
{
    if (!interactive) {
        err("bg: no job control\n");
        return 1;
    }
    jobs_update();
    int id = resolve_job_spec(spec);
    int idx = id > 0 ? find_job_idx_by_id(id) : -1;
    if (idx < 0) {
        err("bg: %s: no such job\n", spec ? spec : "current");
        return 1;
    }

    Job *j = &g_jobs[idx];
    j->state = JOB_RUNNING;
    j->notified = false;
    update_markers(j->id);

    if (kill(-j->pgid, SIGCONT) < 0) {
        err("bg: kill: %s\n", strerror(errno));
        return 1;
    }
    printf("[%d]+ %s &\n", j->id, j->cmd);
    return 0;
}

int jobs_wait(const char *spec)
{
    if (!spec) {
        int status;
        while (waitpid(-1, &status, 0) > 0 || errno == EINTR)
            ;
        jobs_update();
        for (size_t i = 0; i < g_job_count; ) {
            if (g_jobs[i].state == JOB_DONE)
                remove_job_at(i);
            else
                i++;
        }
        return 0;
    }

    if (spec[0] == '%') {
        int id = resolve_job_spec(spec);
        int idx = id > 0 ? find_job_idx_by_id(id) : -1;
        if (idx < 0) {
            err("wait: %s: no such job\n", spec);
            return 127;
        }
        Job *j = &g_jobs[idx];
        int status;
        pid_t w;
        do {
            w = waitpid(-j->pgid, &status, 0);
        } while (w < 0 && errno == EINTR);
        int code = (w > 0 && WIFSIGNALED(status))
            ? 128 + WTERMSIG(status)
            : (w > 0 ? WEXITSTATUS(status) : 0);
        remove_job_at((size_t)idx);
        return code;
    }

    char *end = NULL;
    errno = 0;
    long pid = strtol(spec, &end, 10);
    if (*spec == '\0' || *end != '\0' || errno == ERANGE || pid <= 0) {
        err("wait: `%s': not a pid or valid job spec\n", spec);
        return 1;
    }
    int status;
    pid_t w;
    do {
        w = waitpid((pid_t)pid, &status, 0);
    } while (w < 0 && errno == EINTR);
    if (w < 0) {
        err("wait: pid %ld is not a child of this shell\n", pid);
        return 127;
    }
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
}

bool jobs_has_stopped(void)
{
    jobs_update();
    for (size_t i = 0; i < g_job_count; i++) {
        if (g_jobs[i].state == JOB_STOPPED)
            return true;
    }
    return false;
}

void jobs_notify(void)
{
    jobs_update();
    for (size_t i = 0; i < g_job_count; i++) {
        Job *j = &g_jobs[i];
        if (!j->notified && j->state != JOB_RUNNING) {
            const char *st_str = j->state == JOB_STOPPED ? "Stopped" : "Done";
            printf("[%d]  %-24s %s\n", j->id, st_str, j->cmd);
            j->notified = true;
            if (j->state == JOB_DONE) {
                remove_job_at(i);
                i--;
            }
        }
    }
}

void jobs_cleanup(void)
{
    for (size_t i = 0; i < g_job_count; i++) {
        free(g_jobs[i].cmd);
    }
    g_job_count = 0;
}