// main.c - точка входа: разбор аргументов и главный цикл чтения команд.
// Режимы: mysh (интерактивный), mysh -c 'команда', mysh < файл, а также отладочные
// --dump-tokens и --dump-ast.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lexer.h"
#include "parser.h"
#include "exec.h"
#include "jobs.h"

#define EXIT_SYNTAX 2 // код возврата при синтаксической ошибке
#define ERROR_LEN 160 // место под текст ошибки
#define err(...) fprintf(stderr, "mysh: " __VA_ARGS__)

typedef enum { MODE_NONE, MODE_DUMP_TOKENS, MODE_DUMP_AST } Mode;

// итог обработки одной команды
typedef enum {
    CMD_OK,
    CMD_INCOMPLETE, // ввод не закончен (кавычка, '\' в конце строки, скобка)
    CMD_ERROR // синтаксическая ошибка
} CmdStatus;

// Обрабатывает одну команду: лексер -> (парсер) -> печать или исполнитель.
// При CMD_INCOMPLETE и CMD_ERROR в err лежит текст ошибки.
static CmdStatus process_command(const char *text, Mode mode, char *err, Shell *sh)
{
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
static void append_line(char **input, size_t *len, const char *line, size_t n){
    *input = xrealloc(*input, *len + n + 1);
    memcpy(*input + *len, line, n);
    *len += n;
    (*input)[*len] = '\0';
}

int main(int argc, char **argv)
{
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
    jobs_init(sh.interactive);

    char err[ERROR_LEN] = "";
    CmdStatus st = CMD_OK;

    if (command != NULL) {
        st = process_command(command, mode, err, &sh);
    } else {
        // Читаем stdin построчно. Если ввод не закончен (незакрытая кавычка,
        // '\' в конце строки), дописываем следующую строку к той же команде.
        char *line = NULL;
        size_t line_cap = 0;
        char *input = NULL; // накопленный текст команды
        size_t input_len = 0;

        while (!sh.exit_requested) {
            if (sh.interactive && mode == MODE_NONE) {
                jobs_notify();
                fputs(input_len == 0 ? "mysh$ " : "> ", stderr);
                fflush(stderr);
            }
            if (getline(&line, &line_cap, stdin) == -1) {
                if (sh.interactive && mode == MODE_NONE && input_len == 0)
                    fputc('\n', stderr);
                break;
            }
            size_t n = strlen(line);
            append_line(&input, &input_len, line, n);

            st = process_command(input, mode, err, &sh);
            if (st == CMD_INCOMPLETE)
                continue; // команда не закончена: читаем следующую строку
            if (st == CMD_ERROR && sh.interactive) { // в интерактивном режиме ошибка не прерывает работу
                fprintf(stderr, "mysh: %s\n", err);
                sh.last_status = EXIT_SYNTAX;
                st = CMD_OK;
            } else if (st == CMD_ERROR) {
                break;
            }
            input_len = 0; // команда разобрана, начинаем новую
        }
        if (ferror(stdin)) { // внутренняя ошибка чтения
            perror("mysh: stdin");
            free(line);
            free(input);
            jobs_cleanup();
            return EXIT_FAILURE;
        }
        free(line);
        free(input);
    }
    jobs_cleanup();

    if (st != CMD_OK) {
        fprintf(stderr, "mysh: %s\n", err);
        return EXIT_SYNTAX;
    }

    return sh.last_status;
}