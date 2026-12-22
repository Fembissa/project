// builtins.h - встроенные команды
#ifndef MY_BUILTINS_H
#define MY_BUILTINS_H

#include <stdbool.h>
#include <stddef.h>
#include "exec.h"

// Обработчик встроенной команды: argv[0] - имя, возвращает код возврата.
typedef int (*BuiltinFn)(Shell *sh, int argc, char **argv);

// Обработчик по имени команды или NULL (команда внешняя).
BuiltinFn find_builtin(const char *name);

// Можно ли выйти? При остановленных заданиях первая попытка только предупреждает
// (используют встроенная exit и Ctrl-D в main).
bool shell_may_exit(Shell *sh);

// i-е имя встроенной команды (для автодополнения Tab) или NULL после последней.
const char *builtin_name(size_t i);

#endif