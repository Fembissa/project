// terminal.c - редактор строки: termios raw mode, чтение клавиш, перерисовка.
// Печатаемый символ вставляется в позицию курсора, стрелки влево/вправо двигают курсор, Backspace
// стирает символ слева, Enter завершает строку, Ctrl-C сбрасывает её, Ctrl-D на пустой строке -
// конец ввода. Ctrl-Z и Ctrl-\ игнорируются (задания переднего плана при вводе нет).
// Raw mode включён только пока читается строка: пока работают команды, терминал каноничен.

#include "terminal.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include "lexer.h" // xmalloc, xrealloc, xstrdup

enum {
    K_LEFT = 1000,
    K_RIGHT,
    K_OTHER,
    CTRL_C = 3,
    CTRL_D = 4,
    BACKSPACE = 127,
    ESC = 27,
    ESC_WAIT_MS = 50
};

// Пишет строку в stderr (там же приглашение); write может записать часть или прерваться.
static void put(const char *s) {
    size_t n = strlen(s);
    while (n > 0) {
        ssize_t w = write(STDERR_FILENO, s, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return;
        s += w;
        n -= (size_t)w;
    }
}

static int read_byte(void) {
    unsigned char c;
    ssize_t n;
    do
        n = read(STDIN_FILENO, &c, 1);
    while (n < 0 && errno == EINTR);
    return n == 1 ? c : -1;
}

// Клавиша: байт, K_LEFT / K_RIGHT для стрелок, K_OTHER для остальных escape-последовательностей.
static int read_key(void) {
    int c = read_byte();
    if (c != ESC)
        return c;
    struct pollfd p = {.fd = STDIN_FILENO, .events = POLLIN};
    if (poll(&p, 1, ESC_WAIT_MS) <= 0) // после ESC ничего нет - это клавиша Esc
        return K_OTHER;
    int c1 = read_byte(), c2 = read_byte(); // "ESC [ C" - стрелка вправо, "ESC [ D" - влево
    if (c1 == '[' && (c2 == 'C' || c2 == 'D'))
        return c2 == 'C' ? K_RIGHT : K_LEFT;
    while (c2 >= '0' && c2 <= '9') // "ESC [ 3 ~" и подобные: дочитать до конца
        c2 = read_byte();
    return K_OTHER;
}

// Перерисовывает приглашение и строку, ставит курсор на место.
static void redraw(const char *prompt, const char *buf, size_t pos) {
    char seq[32];
    put("\r");
    put(prompt);
    put(buf);
    put("\x1b[K\r"); // стереть остаток старой строки и вернуться в начало
    snprintf(seq, sizeof seq, "\x1b[%zuC", strlen(prompt) + pos);
    put(seq);
}

TermStatus term_read_line(const char *prompt, char **line) {
    struct termios orig, raw;
    if (tcgetattr(STDIN_FILENO, &orig) < 0)
        return TERM_EOF;
    raw = orig;
    raw.c_iflag &= ~(tcflag_t)(ICRNL | IXON);                  // Enter приходит как '\r'
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN); // Ctrl-C, Ctrl-Z - обычные байты
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSADRAIN, &raw) < 0)
        return TERM_EOF;

    char *buf = xstrdup("");
    size_t len = 0, pos = 0, cap = 1; // длина, позиция курсора, выделено
    TermStatus st = TERM_OK;
    for (int k = 0; k != '\r' && k != '\n'; k = read_key()) {
        if (k == CTRL_C || k < 0 || (k == CTRL_D && len == 0)) { // конец ввода или сброс строки
            put(k == CTRL_C ? "^C" : "");
            st = k == CTRL_C ? TERM_INTR : TERM_EOF;
            break;
        }
        if (k == K_LEFT && pos > 0) {
            pos--;
        } else if (k == K_RIGHT && pos < len) {
            pos++;
        } else if ((k == BACKSPACE || k == 8) && pos > 0) {
            memmove(buf + pos - 1, buf + pos, len - pos + 1);
            pos--;
            len--;
        } else if (k >= 32 && k < 127) { // печатаемый ASCII 
            if (len + 2 > cap)
                buf = xrealloc(buf, cap = (len + 2) * 2);
            memmove(buf + pos + 1, buf + pos, len - pos + 1);
            buf[pos++] = (char)k;
            len++;
        }
        redraw(prompt, buf, pos);
    }
    put("\r\n");
    tcsetattr(STDIN_FILENO, TCSADRAIN, &orig); // терминал снова каноничен
    if (st == TERM_OK)
        *line = buf;
    else
        free(buf);
    return st;
}