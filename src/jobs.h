// jobs.h - таблица заданий, группы процессов, управление терминалом и сигналы.
// Единственный модуль с глобальным состоянием
#ifndef MY_JOBS_H
#define MY_JOBS_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

typedef enum { JOB_RUNNING, JOB_STOPPED, JOB_DONE } JobState;

typedef struct {
    int id;          // номер задания [1], [2], ... (после удаления переиспользуется)
    pid_t pgid;      // группа процессов задания (= pid первого процесса)
    pid_t *pids;     // процессы задания; у завершившегося (уже waitpid) - 0
    size_t nproc;    // сколько процессов было запущено
    size_t left;     // сколько ещё не завершилось
    pid_t last;      // последний процесс конвейера: его код - код задания
    char *cmd;       // текст команды для jobs и fg
    JobState state;
    int sig;         // сигнал, остановивший задание (или убивший последний процесс)
    int exit_code;   // код возврата завершённого задания
    bool notified;   // уведомление о смене состояния уже показано
} Job;

// interactive: терминал, свой pgid, игнорирование сигналов управления
 void jobs_init(bool interactive);
// сигналы shell (true) или значения по умолчанию (false) - перед exec
void jobs_signals(bool shell);
// после fork в дочернем процессе: таблица пуста, сигналы по умолчанию, без терминала
void jobs_child_reset(void);

// Регистрирует задание; pids и cmd (malloc) переходят во владение таблицы.
// bg - фоновое: печатается "[n] pgid" (только в интерактивном режиме).
int jobs_add(pid_t pgid, pid_t *pids, size_t n, char *cmd, bool bg);
void jobs_update(void);
int jobs_print_list(void);
// Ждёт задание переднего плана (cont - сначала разбудить SIGCONT), отдаёт ему
// терминал: код возврата или 128+сигнал
// остановки (задание остаётся в таблице как Stopped).
int jobs_wait_fg(int id, bool cont);

int jobs_fg(const char *spec);
int jobs_bg(const char *spec);
int jobs_wait(const char *spec);
int jobs_disown(const char *spec);

bool jobs_has_stopped(void);
void jobs_notify(void);  // уведомления о сменах состояния перед приглашением

int jobs_signal(const char *spec, int sig); // для kill: 0, -1 нет задания, -2 ошибка kill
void jobs_cleanup(void); // выход: SIGHUP (+SIGCONT) заданиям, освобождение памяти

#endif