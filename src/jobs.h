// jobs.h - таблица заданий, группы процессов, управление терминалом и сигналы.
#ifndef MY_JOBS_H
#define MY_JOBS_H

#include <stdbool.h>
#include <sys/types.h>

typedef enum {
    JOB_RUNNING,
    JOB_STOPPED,
    JOB_DONE
} JobState;

typedef struct {
    int id;          // номер задания [1], [2], ... (переиспользуется)
    pid_t pgid;      // ID группы процессов задания
    char *cmd;       // исходная команда для вывода в jobs / fg
    JobState state;  // текущее состояние
    int exit_code;   // код возврата (для завершённых)
    bool notified;   // уже выводилось ли уведомление об изменении состояния
} Job;

void jobs_init(bool interactive);
int jobs_add(pid_t pgid, const char *cmd, bool bg);
void jobs_update(void);
int jobs_print_list(void);
int jobs_fg(const char *spec, bool interactive);
int jobs_bg(const char *spec, bool interactive);
int jobs_wait(const char *spec);
bool jobs_has_stopped(void);
void jobs_notify(void);
int jobs_kill(int argc, char **argv);
void jobs_cleanup(void);

#endif