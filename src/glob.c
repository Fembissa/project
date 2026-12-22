// glob.c - поиск файлов по шаблонам * ? [abc] [a-z] [!abc].
// Шаблон делится по '/', каждая часть сопоставляется с именами каталога.
#include "glob.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lexer.h" // xmalloc, xrealloc, xstrdup

typedef struct {
    char **items;
    size_t count;
} List;

static void list_push(List *l, char *s) {
    l->items = xrealloc(l->items, (l->count + 1) * sizeof *l->items);
    l->items[l->count++] = s;
}

static bool is_magic(char c) {
    return c == '*' || c == '?' || c == '[';
}

// есть ли в части шаблона спецсимвол вне кавычек
static bool has_magic(const char *p, const char *q, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (!q[i] && is_magic(p[i]))
            return true;
    }
    return false;
}

// Разбирает класс [...] , который начинается в p[0] == '['. Возвращает длину
// класса вместе со скобками (0, если закрывающей ']' нет) и в *ok - подходит ли c.
static size_t match_class(const char *p, const char *q, size_t len, char c, bool *ok) {
    size_t i = 1;
    bool negate = i < len && !q[i] && (p[i] == '!' || p[i] == '^');
    bool found = false;
    if (negate)
        i++;
    for (size_t start = i; i < len; i++) {
        if (p[i] == ']' && !q[i] && i > start) {
            *ok = found != negate;
            return i + 1;
        }
        bool range = i + 2 < len && p[i + 1] == '-' && p[i + 2] != ']';
        if (range) {
            found |= (unsigned char)p[i] <= (unsigned char)c &&
                     (unsigned char)c <= (unsigned char)p[i + 2];
            i += 2;
        } else {
            found |= p[i] == c;
        }
    }
    return 0;
}

// сопоставляет часть шаблона p[0..len) с именем name
static bool match(const char *p, const char *q, size_t len, const char *name) {
    if (len == 0)
        return *name == '\0';
    if (!q[0] && p[0] == '*') { // '*' пробует съесть 0, 1, 2 ... символов
        for (const char *s = name;; s++) {
            if (match(p + 1, q + 1, len - 1, s))
                return true;
            if (*s == '\0')
                return false;
        }
    }
    if (*name == '\0')
        return false;
    if (!q[0] && p[0] == '[') {
        bool ok = false;
        size_t cl = match_class(p, q, len, *name, &ok);
        if (cl > 0)
            return ok && match(p + cl, q + cl, len - cl, name + 1);
    }
    if ((!q[0] && p[0] == '?') || p[0] == *name)
        return match(p + 1, q + 1, len - 1, name + 1);
    return false;
}

static int cmp(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void walk(const char *pat, const char *q, size_t start, const char *base, List *res);

static bool is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static char *join(const char *base, const char *name) {
    size_t bl = strlen(base), nl = strlen(name);
    char *s = xmalloc(bl + nl + 2);
    memcpy(s, base, bl);
    if (bl > 0 && base[bl - 1] != '/')
        s[bl++] = '/';
    memcpy(s + bl, name, nl + 1);
    return s;
}

// добавляет '/' в конец (путь освобождается): так выглядят каталоги из "*/"
static char *dir_slash(char *path) {
    size_t len = strlen(path);
    path = xrealloc(path, len + 2);
    path[len] = '/';
    path[len + 1] = '\0';
    return path;
}

// path - найденный каталог или файл. Если шаблон ещё не кончился - идём
// вглубь, если кончился на "/" - добавляем каталог со слэшем.
static void descend(const char *pat, const char *q, size_t end, char *path, List *res) {
    if (pat[end] == '\0') { // последняя часть: это результат
        list_push(res, path);
    } else if (!is_dir(path)) {
        free(path);
    } else if (pat[end + 1] == '\0') { // шаблон оканчивается на '/'
        list_push(res, dir_slash(path));
    } else {
        walk(pat, q, end, path, res);
        free(path);
    }
}

// Обрабатывает часть pat[start..] для каталога base ("" - текущий).
static void walk(const char *pat, const char *q, size_t start, const char *base, List *res) {
    while (pat[start] == '/')
        start++;
    size_t end = start;
    while (pat[end] != '\0' && pat[end] != '/')
        end++;
    size_t len = end - start;

    if (len == 0) { // пустой хвост: base уже готовый результат
        if (*base != '\0')
            list_push(res, xstrdup(base));
        return;
    }
    if (!has_magic(pat + start, q + start, len)) { // обычное имя: просто добавляем
        char *name = xmalloc(len + 1);
        memcpy(name, pat + start, len);
        name[len] = '\0';
        char *path = join(base, name);
        free(name);
        if (access(path, F_OK) == 0)
            descend(pat, q, end, path, res);
        else
            free(path);
        return;
    }
    DIR *d = opendir(*base != '\0' ? base : ".");
    if (d == NULL)
        return;
    bool dot = pat[start] == '.' && !q[start]; // точка в шаблоне явная?
    List found = {0};
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
        if ((e->d_name[0] == '.' && !dot) || strcmp(e->d_name, ".") == 0 ||
            strcmp(e->d_name, "..") == 0) // "." и ".." шаблоном не выбираются (как в bash 5.2)
            continue;
        if (match(pat + start, q + start, len, e->d_name))
            list_push(&found, xstrdup(e->d_name));
    }
    closedir(d);
    for (size_t i = 0; i < found.count; i++) {
        descend(pat, q, end, join(base, found.items[i]), res);
        free(found.items[i]);
    }
    free(found.items);
}

bool glob_expand(const char *pat, const char *quoted, char ***out, size_t *n) {
    if (!has_magic(pat, quoted, strlen(pat)))
        return false;
    List res = {0};
    walk(pat, quoted, 0, pat[0] == '/' ? "/" : "", &res);
    if (res.count == 0) {
        free(res.items);
        return false;
    }
    qsort(res.items, res.count, sizeof *res.items, cmp);
    *out = res.items;
    *n = res.count;
    return true;
}

void glob_free(char **list, size_t n) {
    for (size_t i = 0; i < n; i++)
        free(list[i]);
    free(list);
}