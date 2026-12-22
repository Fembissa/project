// terminal.c - редактор строки: raw mode, обработка клавиш, перерисовка строки.
#include "terminal.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "complete.h"
#include "lexer.h" // xrealloc, xstrdup

enum {
    K_NONE = 0, // неизвестная клавиша: игнорируем
    K_UP = 1000,
    K_DOWN,
    K_LEFT,
    K_RIGHT,
    K_HOME,
    K_END,
    K_DEL,
    K_ESC,
    CTRL_A = 1,
    CTRL_C = 3,
    CTRL_D = 4,
    CTRL_E = 5,
    CTRL_K = 11,
    CTRL_L = 12,
    CTRL_R = 18,
    CTRL_U = 21,
    CTRL_W = 23,
    TAB = 9,
    BACKSPACE = 127,
    ESC_WAIT_MS = 50,
    LIST_WIDTH = 80 // ширина терминала для списка кандидатов
};

typedef struct {
    char *buf;
    size_t len, cap, pos;
} Line;

// вывод и терминал 

static void put(const char *s, size_t n) {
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

static void puts_err(const char *s) {
    put(s, strlen(s));
}

static struct termios g_orig;

static bool raw_on(void) {
    struct termios raw;
    if (tcgetattr(STDIN_FILENO, &g_orig) < 0)
        return false;
    raw = g_orig;
    raw.c_iflag &= ~(tcflag_t)(ICRNL | IXON | BRKINT | INPCK | ISTRIP);
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN); // Ctrl-C, Ctrl-Z - обычные байты
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    return tcsetattr(STDIN_FILENO, TCSADRAIN, &raw) == 0;
}

static void raw_off(void) {
    tcsetattr(STDIN_FILENO, TCSADRAIN, &g_orig);
}

// клавиши 

static int read_byte(void) {
    unsigned char c;
    ssize_t n;
    do
        n = read(STDIN_FILENO, &c, 1);
    while (n < 0 && errno == EINTR);
    return n == 1 ? c : -1;
}

// Читает клавишу: байт, K_* для стрелок и escape-последовательностей xterm, -1 - конец ввода.
static int read_key(void) {
    int c = read_byte();
    if (c != 27)
        return c;
    struct pollfd p = {.fd = STDIN_FILENO, .events = POLLIN};
    if (poll(&p, 1, ESC_WAIT_MS) <= 0) // после ESC ничего нет - это сама клавиша Esc
        return K_ESC;
    int c1 = read_byte(), c2 = read_byte();
    if (c1 == 'O' || c1 == '[') {
        if (c2 >= '0' && c2 <= '9') { // ESC [ число ~
            int num = c2 - '0', c3;
            while ((c3 = read_byte()) >= '0' && c3 <= '9')
                num = num * 10 + c3 - '0';
            return c3 != '~'                ? K_NONE
                   : num == 3               ? K_DEL
                   : (num == 1 || num == 7) ? K_HOME
                   : (num == 4 || num == 8) ? K_END
                                            : K_NONE;
        }
        switch (c2) {
        case 'A':
            return K_UP;
        case 'B':
            return K_DOWN;
        case 'C':
            return K_RIGHT;
        case 'D':
            return K_LEFT;
        case 'H':
            return K_HOME;
        case 'F':
            return K_END;
        default:
            return K_NONE;
        }
    }
    return K_ESC;
}

//буфер строки

static void line_replace(Line *l, size_t from, size_t to, const char *s, size_t n) {
    size_t newlen = l->len - (to - from) + n;
    if (newlen + 1 > l->cap) {
        l->cap = newlen + 64;
        l->buf = xrealloc(l->buf, l->cap);
    }
    memmove(l->buf + from + n, l->buf + to, l->len - to);
    memcpy(l->buf + from, s, n);
    l->len = newlen;
    l->buf[l->len] = '\0';
    l->pos = from + n;
}

static void line_set(Line *l, const char *s) {
    line_replace(l, 0, l->len, s, strlen(s));
}

static void redraw(const char *prompt, const Line *l) {
    puts_err("\r");
    puts_err(prompt);
    put(l->buf, l->len);
    puts_err("\x1b[K\r"); // стереть остаток и вернуться в начало
    char seq[32];
    size_t col = strlen(prompt) + l->pos;
    if (col > 0) {
        snprintf(seq, sizeof seq, "\x1b[%zuC", col);
        puts_err(seq);
    }
}

// Ctrl-R: инкрементный поиск назад 

static long search_back(const History *h, const char *q, size_t before) {
    for (size_t i = before; i-- > 0;) {
        if (strstr(h->items[i], q) != NULL)
            return (long)i;
    }
    return -1;
}

typedef enum { SEARCH_RUN, SEARCH_EDIT, SEARCH_CANCEL } SearchResult;

static SearchResult isearch(const History *h, Line *l) {
    char q[256] = "";
    size_t qlen = 0;
    long m = -1;
    for (;;) {
        char head[300];
        snprintf(head, sizeof head, "(reverse-i-search)'%s': ", q);
        puts_err("\r");
        puts_err(head);
        puts_err(m >= 0 ? h->items[m] : "");
        puts_err("\x1b[K");
        int k = read_key();
        if (k == '\r' || k == '\n') {
            if (m < 0)
                return SEARCH_CANCEL;
            line_set(l, h->items[m]);
            return SEARCH_RUN;
        }
        if (k == CTRL_C || k < 0)
            return SEARCH_CANCEL;
        if (k >= K_UP || k == K_NONE || k == 27) { // Esc и стрелки: оставить для правки
            if (m >= 0)
                line_set(l, h->items[m]);
            return SEARCH_EDIT;
        }
        if (k == CTRL_R) { // следующее, более раннее совпадение
            long next = search_back(h, q, m >= 0 ? (size_t)m : h->count);
            m = next >= 0 ? next : m;
        } else if (k == BACKSPACE || k == 8) {
            if (qlen > 0)
                q[--qlen] = '\0';
            m = search_back(h, q, h->count);
        } else if (k >= 32 && k < 127 && qlen + 1 < sizeof q) {
            q[qlen++] = (char)k;
            q[qlen] = '\0';
            long next = search_back(h, q, m >= 0 ? (size_t)m + 1 : h->count);
            m = next;
        }
    }
}

//  Tab 

static bool is_word_break(char c) {
    return c == ' ' || c == '\t' || strchr("|&;()<>", c) != NULL;
}

// Дополняет слово под курсором. again - Tab нажат повторно подряд.
static void complete(const char *prompt, Line *l, const char *path, bool again) {
    size_t start = l->pos;
    while (start > 0 && !is_word_break(l->buf[start - 1]))
        start--;
    size_t b = start; // первое слово команды: перед ним только пробелы или | ; & (
    while (b > 0 && (l->buf[b - 1] == ' ' || l->buf[b - 1] == '\t'))
        b--;
    bool command = b == 0 || strchr("|;&(", l->buf[b - 1]) != NULL;

    char *prefix = strndup(l->buf + start, l->pos - start);
    Candidates c;
    complete_find(prefix, command, path, &c);
    size_t plen = strlen(prefix);
    if (c.count == 1) {
        const char *s = c.items[0];
        bool dir = s[strlen(s) - 1] == '/';
        char *ins = xmalloc(strlen(s) + 2);
        sprintf(ins, "%s%s", s, dir ? "" : " ");
        line_replace(l, start, l->pos, ins, strlen(ins));
        free(ins);
    } else if (c.count > 1) {
        size_t common = strlen(c.items[0]); // общий префикс всех кандидатов
        for (size_t i = 1; i < c.count; i++) {
            size_t k = 0;
            while (k < common && c.items[i][k] == c.items[0][k])
                k++;
            common = k;
        }
        if (common > plen) {
            line_replace(l, start, l->pos, c.items[0], common);
        } else if (again) { // повторный Tab: список кандидатов
            size_t w = 0;
            for (size_t i = 0; i < c.count; i++)
                w = strlen(c.items[i]) > w ? strlen(c.items[i]) : w;
            size_t cols = LIST_WIDTH / (w + 2) > 0 ? LIST_WIDTH / (w + 2) : 1;
            puts_err("\r\n");
            for (size_t i = 0; i < c.count; i++) {
                char cell[256];
                snprintf(cell, sizeof cell, "%-*s", (int)(w + 2), c.items[i]);
                puts_err(cell);
                if ((i + 1) % cols == 0 || i + 1 == c.count)
                    puts_err("\r\n");
            }
        }
    }
    complete_free(&c);
    free(prefix);
    redraw(prompt, l);
}

// основной цикл 

TermStatus term_read_line(const char *prompt, const History *hist, char **line) {
    const char *path = getenv("PATH"); // для автодополнения команд (доп 5)
    Line l = {0};
    l.buf = xstrdup("");
    char *draft = NULL; // то, что печаталось до перехода по истории
    size_t hpos = hist->count;
    TermStatus st = TERM_OK;
    bool last_tab = false;

    if (!raw_on()) {
        free(l.buf);
        return TERM_EOF;
    }
    redraw(prompt, &l);
    for (;;) {
        int k = read_key();
        bool tab = false;
        if (k < 0) {
            st = TERM_EOF;
            break;
        }
        if (k == '\r' || k == '\n') {
            puts_err("\r\n");
            break;
        }
        if (k == CTRL_C) {
            puts_err("^C\r\n");
            st = TERM_INTR;
            break;
        }
        if (k == CTRL_D && l.len == 0) {
            puts_err("\r\n");
            st = TERM_EOF;
            break;
        }
        switch (k) {
        case CTRL_D:
        case K_DEL:
            if (l.pos < l.len)
                line_replace(&l, l.pos, l.pos + 1, "", 0);
            break;
        case BACKSPACE:
        case 8:
            if (l.pos > 0)
                line_replace(&l, l.pos - 1, l.pos, "", 0);
            break;
        case K_LEFT:
            l.pos -= l.pos > 0;
            break;
        case K_RIGHT:
            l.pos += l.pos < l.len;
            break;
        case CTRL_A:
        case K_HOME:
            l.pos = 0;
            break;
        case CTRL_E:
        case K_END:
            l.pos = l.len;
            break;
        case CTRL_K:
            line_replace(&l, l.pos, l.len, "", 0);
            break;
        case CTRL_U:
            line_replace(&l, 0, l.pos, "", 0);
            break;
        case CTRL_W: { // слово перед курсором (до ближайшего пробела)
            size_t s = l.pos;
            while (s > 0 && l.buf[s - 1] == ' ')
                s--;
            while (s > 0 && l.buf[s - 1] != ' ')
                s--;
            line_replace(&l, s, l.pos, "", 0);
            break;
        }
        case CTRL_L:
            puts_err("\x1b[H\x1b[2J");
            break;
        case K_UP:
            if (hpos > 0) {
                if (hpos == hist->count) {
                    free(draft);
                    draft = xstrdup(l.buf);
                }
                line_set(&l, hist->items[--hpos]);
            }
            break;
        case K_DOWN:
            if (hpos < hist->count) {
                hpos++;
                line_set(&l, hpos == hist->count ? (draft ? draft : "") : hist->items[hpos]);
            }
            break;
        case TAB:
            complete(prompt, &l, path, last_tab);
            tab = true;
            break;
        case CTRL_R: {
            SearchResult r = isearch(hist, &l);
            if (r == SEARCH_RUN) {
                redraw(prompt, &l);
                puts_err("\r\n");
                goto done;
            }
            break;
        }
        default:
            if (k >= 32 && k < 127) {
                char ch = (char)k;
                line_replace(&l, l.pos, l.pos, &ch, 1);
            }
        }
        last_tab = tab;
        redraw(prompt, &l);
    }
done:
    raw_off();
    free(draft);
    if (st == TERM_OK)
        *line = l.buf;
    else
        free(l.buf);
    return st;
}