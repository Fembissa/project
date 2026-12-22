// terminal.h - ввод строки с терминала: собственный редактор на termios.
// Стрелки, Backspace, Home/End/Delete, Ctrl-A/E/W/U/K/L, история (доп 2), Ctrl-R, Tab (доп 5).
#ifndef MY_TERMINAL_H
#define MY_TERMINAL_H

#include "history.h"

typedef enum {
    TERM_OK,  // строка введена (без '\n')
    TERM_EOF, // Ctrl-D на пустой строке или конец ввода
    TERM_INTR // Ctrl-C: строка отброшена
} TermStatus;

// Читает строку со стандартного ввода (терминала). Приглашение и эхо выводятся в stderr.
// Терминал неканонический только пока строка вводится. При TERM_OK *line - malloc-строка.
// hist - история для стрелок вверх/вниз и Ctrl-R.
TermStatus term_read_line(const char *prompt, const History *hist, char **line);

#endif