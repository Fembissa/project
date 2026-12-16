// Идём по строке слева направо индексом i. На каждом шаге пропускаем
// пробелы и комментарий, затем смотрим на текущий символ:
//   конец строки -> TOK_EOF;  '\n' -> TOK_NEWLINE;
//-   | & ; ( ) < > -> оператор;  всё остальное -> слово.
#include "lexer.h"

#include <stdlib.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static bool is_meta(char c);
static void skip_blanks(const char *s, size_t *i, size_t *cont_end);
static size_t read_operator(const char *s, TokenType *type);
static LexStatus read_word(const char *s, size_t *pos, char *out, char *mk, size_t *cont_end,
                           bool *quoted);

// главная функция
LexStatus lex(const char *s, TokenList *out) {

    *out = (TokenList){0};

    char *word = xmalloc(strlen(s) + 1); // буфер для текста слова
    char *mask = xmalloc(strlen(s) + 2); // и для его карты (на 1 длиннее)

    size_t i = 0;
    size_t cont_end = (size_t)-1; // "склеек ещё не было"
    size_t prev_end = 0;          // где закончилась предыдущая лексема
    LexStatus st = LEX_OK;

    for (;;) {
        skip_blanks(s, &i, &cont_end);
        if (out->count > 0) // ничего не пропущено - значит, лексемы вплотную
            out->items[out->count - 1].glued = (i == prev_end);
        if (s[i] == '#') { // комментарий; '\n' не трогаем
            while (s[i] != '\0' && s[i] != '\n')
                i++;
        }

        TokenType type = TOK_WORD;
        char *text = NULL;
        char *tmask = NULL;
        bool quoted = false;

        if (s[i] == '\0') {
            if (cont_end == i) { // ввод оборвался на "\<перевод строки>"
                st = LEX_CONTINUATION;
                break;
            }
            type = TOK_EOF;
        } else if (s[i] == '\n') {
            type = TOK_NEWLINE;
            i++;

        } else if (is_meta(s[i])) {
            i += read_operator(s + i, &type);
        } else {
            st = read_word(s, &i, word, mask, &cont_end, &quoted);
            if (st != LEX_OK)
                break;
            text = xstrdup(word);
            tmask = xstrdup(mask);
        }
        token_list_push(out, type, text, tmask);
        out->items[out->count - 1].quoted = quoted;
        prev_end = i;
        if (type == TOK_EOF)
            break;
    }
    free(word);
    free(mask);
    if (st != LEX_OK)
        token_list_free(out);
    return st;
}

bool lex_status_is_incomplete(LexStatus status) {
    return status == LEX_UNCLOSED_QUOTE || status == LEX_CONTINUATION ||
           status == LEX_UNCLOSED_SUBST;
}

const char *lex_status_message(LexStatus status) {
    switch (status) {
    case LEX_OK:
        return "no error";
    case LEX_UNCLOSED_QUOTE:
        return "syntax error: unexpected EOF while looking for matching quote";
    case LEX_CONTINUATION:
        return "syntax error: unexpected EOF after line continuation";
    case LEX_UNCLOSED_SUBST:
        return "syntax error: unexpected EOF while looking for matching `)'";
    }
    return "unknown error";
}

// символы и пробелы

static bool is_blank(char c) {
    return c == ' ' || c == '\t';
}

// метасимволы: вне кавычек разделяют слова
static bool is_meta(char c) {
    return c != '\0' && (is_blank(c) || strchr("\n|&;()<>", c) != NULL);
}

// Пропускает пробелы, табуляции и "\<перевод строки>" (склейка строк)
// *cont_end запоминает, где закончилась последняя склейка
static void skip_blanks(const char *s, size_t *i, size_t *cont_end) {
    for (;;) {
        if (is_blank(s[*i])) {
            (*i)++;
        } else if (s[*i] == '\\' && s[*i + 1] == '\n') {
            *i += 2;
            *cont_end = *i;
        } else {
            return;
        }
    }
}

// операторы

// операторы базы. Двухсимвольные стоят первыми - так выполняется
// правило максимального совпадения ("&&" раньше, чем "&")
static const struct {
    const char *text;
    TokenType type;
} OPS[] = {
    {"&>>", TOK_AMPDGREAT}, {"&&", TOK_AND},       {"||", TOK_OR},       {"|&", TOK_PIPE_AMP},
    {">>", TOK_DGREAT},     {"<>", TOK_LESSGREAT}, {"&>", TOK_AMPGREAT}, {"|", TOK_PIPE},
    {"&", TOK_AMP},         {";", TOK_SEMI},       {"(", TOK_LPAREN},    {")", TOK_RPAREN},
    {"<", TOK_LESS},        {">", TOK_GREAT},
};

// Читает оператор в начале s: возвращает его длину и вид в *type.
static size_t read_operator(const char *s, TokenType *type) {
    for (size_t k = 0; k < COUNT(OPS); k++) {
        size_t n = strlen(OPS[k].text);
        if (strncmp(s, OPS[k].text, n) == 0) {
            *type = OPS[k].type;
            return n;
        }
    }
    return 0;
}

/// слова
// Состояния при чтении слова

typedef enum {
    WORD_PLAIN,  // вне кавычек
    WORD_SINGLE, // внутри '...'
    WORD_DOUBLE  // внутри "..."
} WordState;

// Карта слова: для каждого символа текста один символ карты. Она нужна
// исполнителю, чтобы знать, что с символом можно делать при раскрытии:
#define M_PLAIN 'p'   // вне кавычек: можно подставлять, делить на слова, раскрывать шаблон
#define M_DQUOTE 'd'  // в "...": можно подставлять, но не делить и не раскрывать
#define M_LITERAL 's' // в '...' или после '\': только буквально
#define M_RAW 'r'     // внутри $( ... ): исходный текст команды, не трогаем
// После символов слова в карте стоит ещё один: 'q' - в слове были кавычки
// (пустое "" - тоже слово), 'n' - не было.

#define NPOS ((size_t)-1)

// s[i] == '(' после '$'. Возвращает индекс после парной ')' или NPOS.
// Учитывает вложенные скобки, кавычки и экранирование (грамматика balanced).
static size_t scan_subst(const char *s, size_t i) {
    int depth = 0;
    for (; s[i] != '\0'; i++) {
        char c = s[i];
        if (c == '(') {
            depth++;
        } else if (c == ')') {
            if (--depth == 0)
                return i + 1;
        } else if (c == '\\' && s[i + 1] != '\0') {
            i++;
        } else if (c == '\'') {
            for (i++; s[i] != '\0' && s[i] != '\''; i++)
                ;
            if (s[i] == '\0')
                return NPOS;
        } else if (c == '"') {
            for (i++; s[i] != '\0' && s[i] != '"'; i++) {
                if (s[i] == '\\' && s[i + 1] != '\0')
                    i++;
            }
            if (s[i] == '\0')
                return NPOS;
        }
    }
    return NPOS;
}

// Читает слово с позиции *pos и записывает его текст (без кавычек и
// экранирования) в out, а карту - в mk. Оба буфера должны быть не короче
// оставшегося ввода: слово не бывает длиннее исходного текста
// *quoted станет true, если в слове были кавычки или '\'
// В зависимости от состояния символы читаются по-разному:
// WORD_SINGLE : всё буквально до закрывающей кавычки;
// WORD_DOUBLE : буквально, кроме \" \\ \$ ; "\<перевод строки>" убирается;
// WORD_PLAIN  : '\' экранирует следующий символ; метасимвол кончает слово.
// "$(...)" (и в WORD_PLAIN, и в WORD_DOUBLE) копируется целиком как есть.

static LexStatus read_word(const char *s, size_t *pos, char *out, char *mk, size_t *cont_end,
                           bool *quoted) {
    size_t i = *pos;
    WordState state = WORD_PLAIN;

#define PUT(ch, m) (*out++ = (ch), *mk++ = (m))

    while (s[i] != '\0') {
        char c = s[i];
        char plain = state == WORD_DOUBLE ? M_DQUOTE : M_PLAIN;

        if (state == WORD_SINGLE) {
            if (c == '\'')
                state = WORD_PLAIN;
            else
                PUT(c, M_LITERAL);
        } else if (c == '\\' && s[i + 1] == '\n') { // склейка строк
            i++;

            *cont_end = i + 1;
        } else if (c == '$' && s[i + 1] == '(') { // подстановка команды
            size_t end = scan_subst(s, i + 1);
            if (end == NPOS)
                return LEX_UNCLOSED_SUBST;
            PUT('$', plain);
            for (i++; i < end; i++)
                PUT(s[i], M_RAW);
            continue; // i уже указывает за ')'
        } else if (state == WORD_DOUBLE) {
            if (c == '"')
                state = WORD_PLAIN;
            else if (c == '\\' && (s[i + 1] == '"' || s[i + 1] == '\\' || s[i + 1] == '$'))
                PUT(s[++i], M_LITERAL);
            else
                PUT(c, M_DQUOTE);
        } else if (is_meta(c)) {
            break;
        } else if (c == '\'') {
            state = WORD_SINGLE;
            *quoted = true;
        } else if (c == '"') {
            state = WORD_DOUBLE;
            *quoted = true;
        } else if (c == '\\' && s[i + 1] != '\0') {
            PUT(s[++i], M_LITERAL);
            *quoted = true;
        } else {
            PUT(c, M_PLAIN); // обычный символ (или '\' в самом конце ввода)
        }
        i++;
    }

    *out = '\0';
    *mk++ = *quoted ? 'q' : 'n';
    *mk = '\0';
#undef PUT
    *pos = i;

    return state == WORD_PLAIN ? LEX_OK : LEX_UNCLOSED_QUOTE;
}
static void *or_die(void *p) {
    if (p == NULL) {
        fputs("mysh: out of memory\n", stderr);
        exit(EXIT_FAILURE);
    }
    return p;
}

void *xmalloc(size_t size) {
    return or_die(malloc(size));
}

void *xrealloc(void *ptr, size_t size) {
    return or_die(realloc(ptr, size));
}

char *xstrdup(const char *s) {
    return or_die(strdup(s));
}