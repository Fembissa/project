// history.c - загрузка, хранение и запись истории команд.
#include "history.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lexer.h" // xmalloc, xrealloc, xstrdup

#define HIST_FILE "/.mysh_history"

// пишет всё или сообщает об ошибке (write может записать часть и прерваться)
static bool write_all(int fd, const char *buf, size_t len) {
    while (len > 0) {
        ssize_t n = write(fd, buf, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        buf += n;
        len -= (size_t)n;
    }
    return true;
}

// убирает самую старую запись, если их больше HIST_MAX
static void trim(History *h) {
    while (h->count > HIST_MAX) {
        free(h->items[0]);
        memmove(h->items, h->items + 1, (h->count - 1) * sizeof *h->items);
        h->count--;
    }
}

static void push(History *h, const char *line) {
    h->items = xrealloc(h->items, (h->count + 1) * sizeof *h->items);
    h->items[h->count++] = xstrdup(line);
    trim(h);
}

void history_load(History *h, const char *home) {
    *h = (History){0};
    if (home == NULL)
        return;
    size_t plen = strlen(home) + sizeof HIST_FILE;
    h->path = xmalloc(plen);
    snprintf(h->path, plen, "%s" HIST_FILE, home);

    FILE *f = fopen(h->path, "r");
    if (f == NULL)
        return; // файла нет - это не ошибка
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    size_t total = 0;
    while ((n = getline(&line, &cap, f)) >= 0) {
        if (n > 0 && line[n - 1] == '\n')
            line[n - 1] = '\0';
        push(h, line);
        total++;
    }
    free(line);
    fclose(f);

    if (total > HIST_MAX) { // файл слишком длинный: переписываем хвост
        int fd = open(h->path, O_WRONLY | O_TRUNC | O_CLOEXEC);
        if (fd < 0)
            return;
        for (size_t i = 0; i < h->count; i++) {
            if (!write_all(fd, h->items[i], strlen(h->items[i])) || !write_all(fd, "\n", 1))
                break;
        }
        close(fd);
    }
}

void history_add(History *h, const char *line) {
    if (line[0] == '\0')
        return;
    push(h, line);
    if (h->path == NULL)
        return;
    int fd = open(h->path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0)
        return; // нет прав на файл: работаем только с памятью
    size_t len = strlen(line);
    char *rec = xmalloc(len + 2); // строка + '\n' одним write: записи не перемешаются
    memcpy(rec, line, len);
    rec[len] = '\n';
    write_all(fd, rec, len + 1);
    free(rec);
    close(fd);
}

void history_free(History *h) {
    for (size_t i = 0; i < h->count; i++)
        free(h->items[i]);
    free(h->items);
    free(h->path);
    *h = (History){0};
}