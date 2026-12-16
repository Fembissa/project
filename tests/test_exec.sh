#!/usr/bin/env bash
set -euo pipefail

BIN="${BIN:-./mysh}"
fail=0

tmp_dir="$(mktemp -d)"
start_dir="$(pwd)"
trap 'rm -rf "$tmp_dir"' EXIT

check_cmd() {
    local cmd="$1"
    local want_out="$2"
    local want_code="${3:-0}"

    set +e
    got_out="$("$BIN" -c "$cmd" 2>/dev/null)"
    got_code=$?
    set -e

    if [ "$got_out" != "$want_out" ] || [ "$got_code" -ne "$want_code" ]; then
        echo "FAIL: $cmd"
        echo "  want output: $(printf '%q' "$want_out"), got: $(printf '%q' "$got_out")"
        echo "  want exit code: $want_code, got: $got_code"
        fail=1
    else
        echo "PASS: $cmd"
    fi
}

check_out() {
    check_cmd "$1" "$2" 0
}

check_code() {
    local cmd="$1"
    local want_code="$2"

    set +e
    "$BIN" -c "$cmd" >/dev/null 2>&1
    local got_code=$?
    set -e

    if [ "$got_code" -ne "$want_code" ]; then
        echo "FAIL (exit code): $cmd"
        echo "  want exit code: $want_code, got: $got_code"
        fail=1
    else
        echo "PASS (exit code): $cmd"
    fi
}

# 1. Простые команды, коды возврата, echo и pwd
check_out "echo hello world" "hello world"
check_out "echo -n no newline" "no newline"
check_out "echo -nn two n" "two n"
check_out 'echo "a\tb\nc"' 'a\tb\nc'
check_out "pwd" "$(pwd)"
check_code "true" 0
check_code "false" 1
check_code "nonexistent_cmd_xyz_123" 127

# 2. Списки и логические операторы (;, &&, ||)
check_cmd $'echo a\necho b' $'a\nb' 0
check_out "echo a; echo b" $'a\nb'
check_out "echo a && echo b" $'a\nb'
check_cmd "false && echo b" "" 1
check_cmd "true || echo b" "" 0
check_out "false || echo b" "b"
check_out "false && echo a || echo b" "b"

# 3. Конвейеры (|) и |&
check_out "printf 'line1\nline2\n' | grep line2" "line2"
check_cmd "printf '1\n2\n3\n' | wc -l" "3" 0
check_out "cd /tmp && pwd; pwd" $'/tmp\n/tmp'

# 4. Перенаправления ввода-вывода (<, >, >>, <>, &>, &>>)
in_file="$tmp_dir/in.txt"
out_file="$tmp_dir/out.txt"
append_file="$tmp_dir/append.txt"
both_file="$tmp_dir/both.txt"
rdwr_file="$tmp_dir/rdwr.txt"

printf "hello from file\n" > "$in_file"
check_out "cat < '$in_file'" "hello from file"

check_out "echo first > '$out_file'" ""
[ "$(cat "$out_file")" = "first" ] || { echo "FAIL: > overwrite"; fail=1; }
check_out "echo second > '$out_file'" ""
[ "$(cat "$out_file")" = "second" ] || { echo "FAIL: > truncate"; fail=1; }

check_out "echo line1 >> '$append_file'" ""
check_out "echo line2 >> '$append_file'" ""
[ "$(cat "$append_file")" = $'line1\nline2' ] || { echo "FAIL: >> append"; fail=1; }

check_code "sh -c 'echo out; echo err >&2' &> '$both_file'" 0
grep -q "out" "$both_file" && grep -q "err" "$both_file" || { echo "FAIL: &>"; fail=1; }

printf "abcdef\n" > "$rdwr_file"
check_code "cat <> '$rdwr_file' >/dev/null" 0

# Ошибка открытия файла даёт код 1
check_code "cat < '$tmp_dir/does_not_exist.txt'" 1

# 5. Подоболочки (вложенность, изоляция каталога, перенаправления)
check_out "(cd /tmp && pwd); pwd" $'/tmp\n'"$(pwd)"
check_out "((echo nested))" "nested"
check_out "(echo one; echo two) > '$tmp_dir/sub.txt' && cat '$tmp_dir/sub.txt'" $'one\ntwo'

# 6. Встроенные команды: exit, umask, kill, wait, jobs, фон (&)
check_code "exit 42" 42
check_code "false; exit" 1
check_code "umask 0077 && umask" 0
check_out "umask 0022 && umask" "0022"
check_code "kill -s TERM 999999" 1
check_code "kill -9 999999" 1
check_code "sleep 0.1 & wait" 0
check_code "jobs" 0

# 7. Чтение скрипта из stdin (неинтерактивный режим)
stdin_out="$("$BIN" <<'EOF'
echo s1
true && echo s2
EOF
)"
[ "$stdin_out" = $'s1\ns2' ] || { echo "FAIL: stdin script"; fail=1; }

if [ "$fail" -ne 0 ]; then
    exit 1
fi
echo "all executor tests passed"