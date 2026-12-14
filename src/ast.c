// ast.c - создание, заполнение, освобождение и печать дерева
#include "ast.h"

#include <stdlib.h>
#include <string.h>

#include "token.h"
#include "lexer.h"

static void redirs_free(RedirList *redirs);
static void dump_node(const Node *n, int depth, FILE *out);
static void dump_redirs(const RedirList *redirs, int depth, FILE *out);
static void dump_indent(int depth, FILE *out);
static void fmt_node(const Node *n, FILE *out);

Node *node_new(NodeType type){
    Node *n = xmalloc(sizeof *n);
    memset(n, 0, sizeof *n); // обнуляем всё: пустые массивы, count == 0
    n->type = type;
    return n;
}

void node_free(Node *n){
    if (n == NULL)
        return;

    switch (n->type) {
    case NODE_SIMPLE:
        for (size_t i = 0; i < n->simple.argc; i++) {
            free(n->simple.argv[i]);
            free(n->simple.masks[i]);
        }
        free(n->simple.argv);
        free(n->simple.masks);
        redirs_free(&n->simple.redirs);
        break;
    case NODE_SUBSHELL:
    case NODE_GROUP:
        node_free(n->subshell.body);
        redirs_free(&n->subshell.redirs);
        break;
    case NODE_PIPELINE:
        
    case NODE_ANDOR:
        
    case NODE_LIST:
        for (size_t i = 0; i < n->seq.count; i++)
            node_free(n->seq.items[i]);
        free(n->seq.items);
        free(n->seq.ops);
        break;
    }
    free(n);
}

// Во всех add-функциях массив растёт на один элемент (realloc).
// Для учебного проекта этого достаточно.

void simple_add_word(Node *n, char *word, char *mask){
    SimpleCommand *s = &n->simple;
    s->argv = xrealloc(s->argv, (s->argc + 2) * sizeof *s->argv);
    s->masks = xrealloc(s->masks, (s->argc + 2) * sizeof *s->masks);
    s->masks[s->argc] = mask;
    s->argv[s->argc++] = word;
    s->argv[s->argc] = NULL; // завершающий NULL для execvp
    s->masks[s->argc] = NULL;
}

void redirs_add(RedirList *redirs, RedirType type, char *file, char *mask){
    redirs->items = xrealloc(redirs->items,
                             (redirs->count + 1) * sizeof *redirs->items);
    redirs->items[redirs->count++] =
        (Redir){.type = type, .file = file, .mask = mask};
}

void seq_add(Node *n, Node *item, Op op){
    Sequence *s = &n->seq;
    s->items = xrealloc(s->items, (s->count + 1) * sizeof *s->items);
    s->ops = xrealloc(s->ops, (s->count + 1) * sizeof *s->ops);
    s->items[s->count] = item;
    s->ops[s->count++] = op;
}

void ast_dump(const Node *root, FILE *out){
    dump_node(root, 0, out);
}

static void redirs_free(RedirList *redirs){
    for (size_t i = 0; i < redirs->count; i++) {
        free(redirs->items[i].file);
        free(redirs->items[i].mask);
    }
    free(redirs->items);
}

// отступ: два пробела на каждый уровень вложенности
static void dump_indent(int depth, FILE *out){
    for (int i = 0; i < depth; i++)
        fputs("  ", out);
}

static void dump_redirs(const RedirList *redirs, int depth, FILE *out){
    static const char *const SIGNS[] = {
        [REDIR_IN] = "<", [REDIR_OUT] = ">", [REDIR_APPEND] = ">>",
        [REDIR_RDWR] = "<>", [REDIR_OUT_ERR] = "&>",
        [REDIR_APPEND_ERR] = "&>>",
    };
    for (size_t i = 0; i < redirs->count; i++) {
        dump_indent(depth, out);
        fprintf(out, "REDIR %s ", SIGNS[redirs->items[i].type]);
        print_quoted(redirs->items[i].file, out);
        fputc('\n', out);
    }
}

// печатает узел, затем его детей на уровень глубже
static void dump_node(const Node *n, int depth, FILE *out){
    static const char *const TITLES[] = {
        [NODE_PIPELINE] = "PIPELINE", [NODE_ANDOR] = "AND_OR",
        [NODE_LIST] = "LIST",
    };

    dump_indent(depth, out);
    switch (n->type) {
    case NODE_SIMPLE:
        fputs("SIMPLE", out);
        for (size_t i = 0; i < n->simple.argc; i++) {
            fputc(' ', out);
            print_quoted(n->simple.argv[i], out);
        }
        fputc('\n', out);
        dump_redirs(&n->simple.redirs, depth + 1, out);
        break;
    case NODE_SUBSHELL:
    case NODE_GROUP:
        fputs(n->type == NODE_GROUP ? "GROUP\n" : "SUBSHELL\n", out);
        dump_node(n->subshell.body, depth + 1, out);
        dump_redirs(&n->subshell.redirs, depth + 1, out);
        break;
    case NODE_PIPELINE:
        
    case NODE_ANDOR:
        
    case NODE_LIST:
        fputs(TITLES[n->type], out);
        if (n->type == NODE_PIPELINE) { // "time" и "!" перед конвейером
            fputs(n->seq.timed ? " time" : "", out);
            fputs(n->seq.negate ? " !" : "", out);
        }
        fputc('\n', out);
        for (size_t i = 0; i < n->seq.count; i++) {
            Op op = n->seq.ops[i];
            if (n->type == NODE_LIST) {
                dump_indent(depth + 1, out);
                fputs(op == OP_BG ? "ITEM bg\n" : "ITEM fg\n", out);
                dump_node(n->seq.items[i], depth + 2, out);
            } else {
                dump_node(n->seq.items[i], depth + 1, out);
                if (op == OP_AND || op == OP_OR || op == OP_PIPE_ERR) { // оператор между соседями
                    dump_indent(depth + 1, out);
                    fputs(op == OP_AND ? "AND\n" : op == OP_OR ? "OR\n" : "PIPE_ERR\n", out);
                }
            }
        }
        break;
    }
}

//текст команды для таблицы заданий 

// слово печатается в одинарных кавычках, если без них его не прочитать
static void fmt_word(const char *text, const char *mask, FILE *out){
    bool quote = *text == '\0';
    for (size_t i = 0; text[i] != '\0'; i++) {
        if (mask[i] != 'r' && strchr(" \t\n|&;()<>'\"\\", text[i]) != NULL)
            quote = true;
    }
    if (!quote) {
        fputs(text, out);
        return;
    }
    fputc('\'', out);
    for (const char *p = text; *p != '\0'; p++) {
        if (*p == '\'')
            fputs("'\\''", out);
        else
            fputc(*p, out);
    }
    fputc('\'', out);
}

static void fmt_redirs(const RedirList *redirs, FILE *out){
    static const char *const SIGNS[] = {"<", ">", ">>", "<>", "&>", "&>>"};
    for (size_t i = 0; i < redirs->count; i++) {
        fprintf(out, " %s ", SIGNS[redirs->items[i].type]);
        fmt_word(redirs->items[i].file, redirs->items[i].mask, out);
    }
}

static void fmt_node(const Node *n, FILE *out){
    switch (n->type) {
    case NODE_SIMPLE:
        for (size_t i = 0; i < n->simple.argc; i++) {
            fputs(i ? " " : "", out);
            fmt_word(n->simple.argv[i], n->simple.masks[i], out);
        }
        fmt_redirs(&n->simple.redirs, out);
        break;
    case NODE_SUBSHELL:
    case NODE_GROUP:
        fputs(n->type == NODE_GROUP ? "{ " : "(", out);
        fmt_node(n->subshell.body, out);
        fputs(n->type == NODE_GROUP ? "; }" : ")", out);
        fmt_redirs(&n->subshell.redirs, out);
        break;
    case NODE_PIPELINE:
    case NODE_ANDOR:
    case NODE_LIST:
        if (n->type == NODE_PIPELINE)
            fputs(n->seq.timed ? "time " : "", out), fputs(n->seq.negate ? "! " : "", out);
        for (size_t i = 0; i < n->seq.count; i++) {
            static const char *const GLUE[] = {
                [OP_NONE] = "", [OP_PIPE] = " | ", [OP_PIPE_ERR] = " |& ",
                [OP_AND] = " && ", [OP_OR] = " || ", [OP_SEMI] = "; ", [OP_BG] = " & "};
            fmt_node(n->seq.items[i], out);
            if (i + 1 < n->seq.count)
                fputs(GLUE[n->seq.ops[i]], out);
        }
        break;
    }
}

char *ast_format(const Node *n, bool bg){
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (f == NULL)
        return xstrdup("");
    fmt_node(n, f);
    if (bg)
        fputs(" &", f);
    fclose(f);
    return buf;
}