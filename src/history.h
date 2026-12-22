// history.h - история команд (доп 2): память + файл $HOME/.mysh_history.
#ifndef MY_HISTORY_H
#define MY_HISTORY_H

#include <stdbool.h>
#include <stddef.h>

#define HIST_MAX 1000 // сколько последних записей хранится

typedef struct {
    char **items; // от старых к новым
    size_t count;
    char *path; // файл истории или NULL, если HOME не задан
} History;

// читает файл (его отсутствие не ошибка), обрезает его до HIST_MAX записей
void history_load(History *h, const char *home);
// запоминает строку и сразу дописывает её в файл (O_APPEND)
void history_add(History *h, const char *line);
void history_free(History *h);

#endif