// complete.c - поиск кандидатов для Tab: встроенные команды, программы из PATH, файлы.
#include "complete.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "builtins.h"
#include "lexer.h" // xrealloc, xstrdup

static void add(Candidates *c, char *s) {
    c->items = xrealloc(c->items, (c->count + 1) * sizeof *c->items);
    c->items[c->count++] = s;
}

// a + b (+ '/' в конце, если slash)
static char *concat(const char *a, const char *b, bool slash) {
    size_t alen = strlen(a), blen = strlen(b);
    char *s = xmalloc(alen + blen + 2);
    memcpy(s, a, alen);
    memcpy(s + alen, b, blen);
    s[alen + blen] = slash ? '/' : '\0';
    s[alen + blen + (slash ? 1 : 0)] = '\0';
    return s;
}

// Файлы каталога dir ("" - текущий; с '/' на конце, если не пуст), имя которых
// начинается с base; в список попадает shown + имя (каталоги - со '/').
static void add_files(Candidates *c, const char *dir, const char *shown, const char *base,
                      bool only_exec) {
    DIR *d = opendir(*dir != '\0' ? dir : ".");
    if (d == NULL)
        return;
    size_t blen = strlen(base);
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
        if (strncmp(e->d_name, base, blen) != 0 || (e->d_name[0] == '.' && base[0] != '.'))
            continue;
        char *full = concat(dir, e->d_name, false);
        struct stat st;
        bool ok = stat(full, &st) == 0;
        bool isdir = ok && S_ISDIR(st.st_mode);
        bool exec = ok && S_ISREG(st.st_mode) && access(full, X_OK) == 0;
        free(full);
        if (!only_exec || exec)
            add(c, concat(shown, e->d_name, isdir));
    }
    closedir(d);
}

static int cmp(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

void complete_find(const char *prefix, bool command, const char *path, Candidates *out) {
    *out = (Candidates){0};
    const char *slash = strrchr(prefix, '/');
    if (command && slash == NULL) {
        size_t plen = strlen(prefix);
        for (size_t i = 0; builtin_name(i) != NULL; i++) {
            if (strncmp(builtin_name(i), prefix, plen) == 0)
                add(out, xstrdup(builtin_name(i)));
        }
        const char *dir = path != NULL ? path : "/usr/local/bin:/usr/bin:/bin";
        while (dir != NULL) {
            const char *colon = strchr(dir, ':');
            size_t len = colon ? (size_t)(colon - dir) : strlen(dir);
            char *one = strndup(dir, len);
            char *with_slash = one ? concat(one, "/", false) : NULL;
            if (with_slash != NULL && len > 0)
                add_files(out, with_slash, "", prefix, true);
            free(one);
            free(with_slash);
            dir = colon ? colon + 1 : NULL;
        }
    } else {
        size_t dlen = slash ? (size_t)(slash - prefix) + 1 : 0; // "src/" - каталог вместе с '/'
        char *dir = strndup(prefix, dlen); // "src/"; для слова без '/' - пустая строка
        char *shown = dir;                 // так же выглядит начало кандидатов
        if (dir != NULL)
            add_files(out, dir, shown, prefix + dlen, false);
        free(dir);
    }
    if (out->count > 1 && out->items != NULL)
        qsort(out->items, out->count, sizeof *out->items, cmp);
    size_t w = 0; // убираем повторы (одна программа в нескольких каталогах PATH)
    for (size_t i = 0; i < out->count; i++) {
        if (w > 0 && strcmp(out->items[w - 1], out->items[i]) == 0)
            free(out->items[i]);
        else
            out->items[w++] = out->items[i];
    }
    out->count = w;
}

void complete_free(Candidates *c) {
    for (size_t i = 0; i < c->count; i++)
        free(c->items[i]);
    free(c->items);
    *c = (Candidates){0};
}