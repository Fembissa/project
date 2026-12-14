#ifndef MY_EXEC_H
#define MY_EXEC_H

#include <stdbool.h>
#include <stddef.h>
#include "ast.h"

// Состояние интерпретатора (глобальных переменных нет - ТЗ). В main: "Shell sh = {0};"
typedef struct {
    int last_status; // код возврата последней выполненной команды
    bool exit_requested; // встроенная exit просит завершить интерпретатор
    bool exit_warned;    // предупреждение об остановленных заданиях уже показано
    bool interactive;    // true, если stdin — терминал и не задан -c
} Shell;

// Выполняет узел дерева (для корня - NODE_LIST), возвращает код последней команды.
// main после вызова: sh.last_status = exec_node(&sh, root);
// если sh.exit_requested - выйти с кодом sh.last_status.
int exec_node(Shell *sh, const Node *node);

// Заменяет процесс программой argv[0] (поиск по path, окружение envp). Возвращает управление
// только при ошибке: печатает причину, результат - код 126 или 127.
int exec_program(char **argv, char **envp, const char *path);

// Можно ли выйти? При остановленных заданиях первая попытка только предупреждает.
bool shell_may_exit(Shell *sh);

#endif