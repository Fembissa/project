// complete.h - кандидаты для автодополнения по Tab (доп 5).
#ifndef MY_COMPLETE_H
#define MY_COMPLETE_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char **items; // отсортированы, без повторов; каталоги оканчиваются на '/'
    size_t count;
} Candidates;

// prefix - слово под курсором; command - это первое слово команды имена
// встроенных и программ из PATH), иначе имена файлов
void complete_find(const char *prefix, bool command, const char *path, Candidates *out);
void complete_free(Candidates *c);

#endif