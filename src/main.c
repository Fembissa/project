// main.c - точка входа: разбор аргументов и главный цикл чтения команд.
// Режимы: mysh (интерактивный), mysh -c 'команда', mysh < файл, а также отладочные
// --dump-tokens и --dump-ast.
// В интерактивном режиме строку читает редактор из terminal.c.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lexer.h"
#include "parser.h"
#include "exec.h"
#include "builtins.h"
#include "jobs.h"
#include "terminal.h"

#define EXIT_SYNTAX 2 // код возврата при синтаксической ошибке
#define ERROR_LEN 160 // место под текст ошибки
#define err(...) fprintf(stderr, "mysh: " __VA_ARGS__)

typedef enum { MODE_NONE, MODE_DUMP_TOKENS, MODE_DUMP_AST } Mode;

// итог обработки одной команды
typedef enum {
    CMD_OK,
    CMD_INCOMPLETE, // ввод не закончен (кавычка, '\' в конце строки, скобка)
    CMD_ERROR       // синтаксическая ошибка
} CmdStatus;

// Обрабатывает одну команду: лексер -> (парсер) -> печать или исполнитель.
// При CMD_INCOMPLETE и CMD_ERROR в err лежит текст ошибки.
static CmdStatus process_command(const char *text, Mode mode, char *err, Shell *sh) {
    TokenList tokens;
    LexStatus ls = lex(text, &tokens);
    if (ls != LEX_OK) {
        snprintf(err, ERROR_LEN, "%s", lex_status_message(ls));
        return lex_status_is_incomplete(ls) ? CMD_INCOMPLETE : CMD_ERROR;
    }

    if (mode == MODE_DUMP_TOKENS) {
        token_list_dump(&tokens, stdout);
        token_list_free(&tokens);
        return CMD_OK;
    }
    Node *root = NULL;
    ParseError perr;
    bool ok = parse(&tokens, &root, &perr);
    token_list_free(&tokens);
    if (!ok) {
        snprintf(err, ERROR_LEN, "%s", perr.message);
        return perr.incomplete ? CMD_INCOMPLETE : CMD_ERROR;
    }
    if (mode == MODE_DUMP_AST) {
        ast_dump(root, stdout);
        node_free(root);
        return CMD_OK;
    }

    sh->last_status = exec_node(sh, root);
    node_free(root);
    return CMD_OK;
}

// Добавляет строку к накопленной команде.
static void append_line(char **input, size_t *len, const char *line, size_t n) {
    *input = xrealloc(*input, *len + n + 1);
    memcpy(*input + *len, line, n);
    *len += n;
    (*input)[*len] = '\0';
}

// ===== главные циклы =====

// приглашение: абсолютный путь текущего каталога, "$" и пробел
static void make_prompt(char *buf, size_t size) {
    char cwd[1024];
    snprintf(buf, size, "%s$ ", getcwd(cwd, sizeof cwd) ? cwd : "mysh");
}

// Читает команды с терминала. Синтаксическая ошибка не прерывает работу.
static void interactive_loop(Shell *sh) {
    char *input = NULL;
    size_t input_len = 0;
    char err_text[ERROR_LEN] = "";
    while (!sh->exit_requested) {
        char prompt[1100], *line = NULL;
        jobs_notify(); // уведомления о заданиях - перед приглашением
        make_prompt(prompt, sizeof prompt);
        TermStatus es = term_read_line(input_len == 0 ? prompt : "> ", &sh->hist, &line);
        if (es == TERM_INTR) { // Ctrl-C: строка отброшена
            input_len = 0;
            continue;
        }
        if (es == TERM_EOF) {
            if (input_len > 0) { // конец ввода посреди команды - ошибка
                err("syntax error: unexpected end of file\n");
                sh->last_status = EXIT_SYNTAX;
                break;
            }
            if (shell_may_exit(sh)) // Ctrl-D на пустой строке
                break;
            continue;
        }
        history_add(&sh->hist, line); // каждая введённая строка - отдельная запись (доп 2)
        append_line(&input, &input_len, line, strlen(line));
        append_line(&input, &input_len, "\n", 1);
        free(line);

        CmdStatus st = process_command(input, MODE_NONE, err_text, sh);
        if (st == CMD_INCOMPLETE)
            continue; // команда не закончена: читаем следующую строку
        if (st == CMD_ERROR) {
            err("%s\n", err_text);
            sh->last_status = EXIT_SYNTAX;
        }
        input_len = 0;
    }
    free(input);
}

// Читает stdin построчно. Если ввод не закончен (незакрытая кавычка, '\' в конце строки),
// дописывает следующую строку к той же команде. Ошибка прекращает работу.
static CmdStatus script_loop(Shell *sh, Mode mode, char *err_text) {
    char *line = NULL, *input = NULL;
    size_t line_cap = 0, input_len = 0;
    CmdStatus st = CMD_OK;
    ssize_t n;

    while (!sh->exit_requested && (n = getline(&line, &line_cap, stdin)) != -1) {
        append_line(&input, &input_len, line, (size_t)n);
        st = process_command(input, mode, err_text, sh);
        if (st == CMD_INCOMPLETE)
            continue; // команда не закончена: читаем следующую строку
        if (st == CMD_ERROR)
            break;
        input_len = 0; // команда разобрана, начинаем новую
    }
    if (ferror(stdin)) { // внутренняя ошибка чтения
        perror("mysh: stdin");
        st = CMD_ERROR;
        snprintf(err_text, ERROR_LEN, "read error");
    }
    free(line);
    free(input);
    return st;
}

int main(int argc, char **argv) {
    Mode mode = MODE_NONE;
    const char *command = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dump-tokens") == 0) {
            mode = MODE_DUMP_TOKENS;
        } else if (strcmp(argv[i], "--dump-ast") == 0) {
            mode = MODE_DUMP_AST;
        } else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            command = argv[++i];
        } else {
            fprintf(stderr, "mysh: %s: invalid option\n", argv[i]);
            return EXIT_SYNTAX;
        }
    }

    // Разрешаем выполнение, если mode == MODE_NONE (обычный запуск / -c)
    Shell sh = {0};
    sh.interactive = (command == NULL && mode == MODE_NONE && isatty(STDIN_FILENO));
    if (sh.interactive)
        history_load(&sh.hist, getenv("HOME")); // доп 2: $HOME/.mysh_history
    jobs_init(sh.interactive);

    char err_text[ERROR_LEN] = "";
    CmdStatus st = CMD_OK;
    if (command != NULL)
        st = process_command(command, mode, err_text, &sh);
    else if (sh.interactive)
        interactive_loop(&sh);
    else
        st = script_loop(&sh, mode, err_text);

    jobs_cleanup();
    history_free(&sh.hist);
    if (st != CMD_OK) {
        fprintf(stderr, "mysh: %s\n", err_text);
        return EXIT_SYNTAX;
    }
    return sh.last_status;
}