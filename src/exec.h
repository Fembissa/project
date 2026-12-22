#ifndef MY_EXEC_H
#define MY_EXEC_H

#include <stdbool.h>
#include "ast.h"
#include "history.h"

// Состояние интерпретатора
typedef struct {
    int last_status;     // код возврата последней выполненной команды
    bool exit_requested; // встроенная exit просит завершить интерпретатор
    bool exit_warned;    // предупреждение об остановленных заданиях уже показано
    bool interactive;    // true, если stdin — терминал и не задан -c
    History hist;        // история команд (доп 2)
} Shell;

// Выполняет узел дерева (для корня - NODE_LIST), возвращает код последней команды.
int exec_node(Shell *sh, const Node *node);

int exec_program(char **argv);

#endif