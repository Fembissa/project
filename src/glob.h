// glob.h - раскрытие имён файлов по шаблону (доп 4)
#ifndef MY_GLOB_H
#define MY_GLOB_H

#include <stdbool.h>
#include <stddef.h>

// Шаблон - строка pat и параллельный массив quoted: quoted[i] != 0 означает,
// что символ pat[i] был в кавычках или экранирован и шаблоном не является.
// Если шаблон кого-то нашёл, возвращает true, а в *out - отсортированный
// (побайтово) массив строк из *n элементов (освободить: glob_free).
// Если совпадений нет или в шаблоне нет спецсимволов - false (слово остаётся).
bool glob_expand(const char *pat, const char *quoted, char ***out, size_t *n);
void glob_free(char **list, size_t n);

#endif