// terminal.h - ввод строки с терминала: собственный редактор на termios (без readline).
#ifndef MY_TERMINAL_H
#define MY_TERMINAL_H

typedef enum {
    TERM_OK,   // строка введена (без '\n')
    TERM_EOF,  // Ctrl-D на пустой строке или конец ввода
    TERM_INTR  // Ctrl-C: строка отброшена
} TermStatus;

// Читает строку со стандартного ввода (терминала). Приглашение и эхо выводятся в stderr.
// Терминал неканонический только пока строка вводится. При TERM_OK *line - malloc-строка.
TermStatus term_read_line(const char *prompt, char **line);

#endif