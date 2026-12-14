#!/bin/bash
fail=0

run() {
    local cmd="$1"
    local want_out="$2"
    local want_code="${3:-0}"

    # Выполняем команду через наш интерпретатор
    got_out=$(./mysh -c "$cmd" 2>/dev/null)
    got_code=$?

    if [ "$got_out" != "$want_out" ] || [ "$got_code" != "$want_code" ]; then
        echo "FAIL: $cmd"
        echo "  want output: '$want_out', got: '$got_out'"
        echo "  want exit code: $want_code, got: $got_code"
        fail=1
    else
        echo "PASS: $cmd"
    fi
}

# 1. Простые встроенные команды
run "echo hello world" "hello world" 0
run "echo -n no newline" "no newline" 0
run "pwd" "$(pwd)" 0

# 2. Логические операторы (&& и ||)
run "echo a && echo b" "a\nb" 0
run "false && echo b" "" 1
run "true || echo b" "" 0
run "false || echo b" "b" 0

# 3. Конвейеры (|)
run "echo 'line1\nline2' | grep line2" "line2" 0
run "seq 3 | wc -l" "3" 1 # или в зависимости от формата вывода wc (обычно с пробелами, проверим ниже)

# 4. Перенаправления (> и <)
echo "test content" > /tmp/mysh_test_in.txt
run "cat < /tmp/mysh_test_in.txt" "test content" 0
run "echo 'saved' > /tmp/mysh_test_out.txt" "" 0
[ "$(cat /tmp/mysh_test_out.txt)" = "saved" ] || { echo "FAIL: redirection >"; fail=1; }

rm -f /tmp/mysh_test_in.txt /tmp/mysh_test_out.txt

# 5. Логические операторы и коды возврата
check_out "true && echo ok" "ok"
check_out "false || echo fallback" "fallback"
check_code "false && echo nope" 1
check_code "true || echo nope" 0

# 6. Ожидание и завершение фоновых процессов 
check_code "sleep 0.1 & wait" 0
check_code "kill -9 999999" 1
check_code "jobs" 0

[ $fail -eq 0 ] && echo "all executor tests passed"
exit $fail