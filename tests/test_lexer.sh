#!/usr/bin/env bash
set -euo pipefail

BIN="${BIN:-./mysh}"
fail=0

ok() {
    local input="$1"
    local want="$2"
    local got
    got="$("$BIN" --dump-tokens -c "$input" 2>&1 | tr '\n' ' ')"
    got="${got% }"
    if [ "$got" != "$want" ]; then
        echo "FAIL: $input"
        echo "  want: $want"
        echo "  got:  $got"
        fail=1
    fi
}

err() {
    local input="$1"
    set +e
    "$BIN" --dump-tokens -c "$input" >/dev/null 2>&1
    local code=$?
    set -e
    if [ "$code" -ne 2 ]; then
        echo "FAIL (expected exit code 2, got $code):$input"
        fail=1
    fi
}

# Пустой ввод и пробелы / табуляции
ok ''                      'EOF'
ok '   	  '              'EOF'
ok $'\n\n'                 'NEWLINE NEWLINE EOF'

# Слова и операторы (максимальное совпадение)
ok 'echo hi'               'WORD "echo" WORD "hi" EOF'
ok 'a&&b||c>>d'            'WORD "a" AND WORD "b" OR WORD "c" DGREAT WORD "d" EOF'
ok '| & ; ( ) < >'         'PIPE AMP SEMI LPAREN RPAREN LESS GREAT EOF'
ok $'a\nb'                 'WORD "a" NEWLINE WORD "b" EOF'
ok '>out echo hi'          'GREAT WORD "out" WORD "echo" WORD "hi" EOF'
ok 'a |& b'                'WORD "a" PIPE_AMP WORD "b" EOF'
ok 'a<>f &>g &>>h'         'WORD "a" LESSGREAT WORD "f" AMPGREAT WORD "g" AMPDGREAT WORD "h" EOF'
ok 'a&&b&c'                'WORD "a" AND WORD "b" AMP WORD "c" EOF'

# Одинарные и двойные кавычки, экранирование
ok "'a | b \\n'"           'WORD "a | b \\n" EOF'
ok '"a\tb \" \\ x"'        'WORD "a\\tb \" \\ x" EOF'
ok 'a"b c"d'               'WORD "ab cd" EOF'
ok "echo '' \"\""          'WORD "echo" WORD "" WORD "" EOF'
ok 'a\ b\|c'               'WORD "a b|c" EOF'
ok 'echo "a\
b"'                      'WORD "echo" WORD "ab" EOF'

# Комментарии вне кавычек и после пробелов/операторов
ok 'echo hi # c | x'       'WORD "echo" WORD "hi" EOF'
ok '# только комментарий'    'EOF'
ok 'echo a#b'              'WORD "echo" WORD "a#b" EOF'
ok "echo \"#x\" '#y'"      'WORD "echo" WORD "#x" WORD "#y" EOF'

# Продолжение строки вне слова/внутри слова
ok $'ec\\\nho'             'WORD "echo" EOF'
ok $'echo \\\nhello'       'WORD "echo" WORD "hello" EOF'

# Число перед перенаправлением
ok 'echo 2 >f'             'WORD "echo" WORD "2" GREAT WORD "f" EOF'
ok "echo '2'>f"            'WORD "echo" WORD "2" GREAT WORD "f" EOF'

# Синтаксические ошибки / незавершённый ввод на -c (код 2)
err "echo 'abc"
err 'echo "abc'
err $'echo a\\\n'

if [ "$fail" -ne 0 ]; then
    exit 1
fi
echo "all lexer tests passed"