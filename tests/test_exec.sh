#!/bin/bash
# Тесты исполнителя. Эталон - bash: команда выполняется и в bash, и в ./mysh -c,
# сравниваются stdout и код возврата. Запуск из корня: make && bash tests/test_exec.sh
fail=0
T=$(mktemp -d)
cd "$T" || exit 1
MYSH="$OLDPWD/mysh"

# same 'команда' - вывод и код совпадают с bash
same() {
    want=$(bash -c "$1" 2>/dev/null); want_code=$?
    got=$(timeout 10 "$MYSH" -c "$1" 2>/dev/null); got_code=$?
    if [ "$want" != "$got" ] || [ $want_code -ne $got_code ]; then
        echo "FAIL: $1"
        echo "  bash: '$want' ($want_code)"
        echo "  mysh: '$got' ($got_code)"
        fail=1
    fi
}
# code 'команда' N - только код возврата
code() {
    timeout 10 "$MYSH" -c "$1" >/dev/null 2>&1
    [ $? -eq "$2" ] || { echo "FAIL (код != $2): $1"; fail=1; }
}

# w 'команда' 'вывод' - вывод совпадает с заданным (для допов: set вместо присваивания)
w() { got=$(timeout 10 "$MYSH" -c "$1" 2>/dev/null); [ "$got" = "$2" ] || { echo "FAIL: $1"; echo "  want: '$2'"; echo "  got:  '$got'"; fail=1; }; }

# встроенные
same 'echo hello world'
same 'echo -n no newline'
same 'echo "a   b" '"'c  d'"
same 'pwd'
same 'cd /tmp; pwd'
same 'exit 7'
same 'false; exit'
same 'umask 027; umask'

# коды возврата
same 'true'
same 'false'
same 'nonexistent_cmd_xyz'
same '/etc/passwd'
same '/tmp'
same 'sh -c "kill -9 \$\$"'

# && || ;
same 'echo a && echo b'
same 'false && echo b'
same 'true || echo b'
same 'false || echo b'
same 'false && echo a || echo b'
same 'true || echo a && echo b'
same 'echo a; echo b; false'

# конвейеры
same 'echo hello | cat'
same 'printf "a\nb\nc\n" | wc -l'
same 'echo x | cat | cat | cat'
same 'false | true'
same 'true | false'
same 'cd /tmp | pwd; pwd'
same 'sh -c "echo out; echo err >&2" |& wc -l'
same 'yes | head -n 3'

# перенаправления
same 'echo saved > o.txt; cat o.txt'
same 'echo a > o.txt; echo b >> o.txt; cat < o.txt'
same '> o.txt echo hi; cat o.txt'
same 'echo x > a.txt > b.txt; cat a.txt; cat b.txt'
same 'echo one > f.txt; cat <> f.txt'
same 'sh -c "echo o; echo e >&2" &> both.txt; cat both.txt'
same 'rm -f app.txt; sh -c "echo o; echo e >&2" &>> app.txt; cat app.txt | wc -l'
same 'echo > f.txt |& cat; cat f.txt'
same '(echo a; echo b) > s.txt; cat s.txt'

# подоболочки
same '(cd /tmp; pwd); pwd'
same '(echo a; echo b) | cat'
same '( (echo nested) )'
same '(exit 5)'
same '(false; true)'
same '(echo a) && (echo b)'

# фон и wait
same 'sleep 0.2 & wait; echo done'
same 'sleep 0.1 & sleep 0.2 & wait'
same 'echo bg & wait'
same '(sleep 0.1; echo x) & wait; echo y'
code 'kill -9 999999' 1
code 'jobs' 0
code 'fg' 1
code 'bg' 1
code 'sleep 5 & kill %1; wait %1' 143
code 'wait %9' 127
code 'sleep 0.1 & disown; wait' 0

# exec
same 'exec echo replaced; echo not reached'
same 'exec > o.txt; echo hidden; cat o.txt' 
code 'exec nonexistent_cmd_xyz' 127
code 'exec /tmp' 126

# условия, группы и "!" (доп 6). Без $? (оно из допа 1): результат проверяем через && и ||
same 'test 3 -lt 10 && echo less'
same 'test -f /etc/passwd && echo file'
same 'test -d /etc && echo dir'
same 'test -e /nonexistent || echo missing'
same 'test -r /etc/passwd && echo readable'
same 'test -x /bin/sh && echo exec'
same 'test -z "" && echo empty'
same 'test -n "x" && echo nonempty'
same 'test a = a && echo eq'
same 'test a != b && echo ne'
same 'test 5 -ge 5 && echo ge'
same 'test 2 -gt 3 || echo notgt'
same 'test 1 -ne 2 && echo ne'
same 'test ! -f /nonexistent && echo notfile'
same 'test ! a = b && echo neg'
same 'test'
same 'test x'
same 'test abc -eq 1'
same 'test 1 -eq'
same 'test -f'
same '! true'
same '! false'
same '! test -f /nonexistent && echo free'
same '! echo hi | cat'
same '! false | false && echo ok'
same 'echo !'
same "echo '!' x"
same '{ echo a; echo b; } > g.txt; cat g.txt'
same '{ cd /tmp; }; pwd'
same '( cd /; ); pwd'
same '{ echo a; echo b; } | cat'
same 'echo x | { cat; }'
same '{ false; } || echo failed'
same '{ echo a; { echo b; }; } > g2.txt; cat g2.txt'
same '{ echo bg; } & wait'
same '{ exit 3; }; echo after'
code '{ echo a }' 2
code '{ }' 2
code '}' 2

# ресурсы: ulimit и time (доп 7)
w '(ulimit -n 50; ulimit -n)' '50'
w '(ulimit -n 50; sh -c "ulimit -n")' '50'
w '(ulimit -t 5; ulimit -t)' '5'
w '(ulimit -v unlimited; ulimit -v)' 'unlimited'
[ -n "$SAN" ] || w '(ulimit -v 1000000; ulimit -v)' '1000000'  # ASan резервирует много памяти: SAN=1 пропускает
w 'ulimit -n' "$(ulimit -n)"
w '(ulimit -t 1; yes > /dev/null) || echo killed' 'killed'
code 'ulimit -n abc' 1
code 'ulimit -z' 1
code 'ulimit' 1
code 'ulimit -n 1 2' 1
out=$("$MYSH" -c 'time true' 2>&1 >/dev/null)
echo "$out" | grep -q '^real' && echo "$out" | grep -q '^user' && echo "$out" | grep -q '^sys' \
    || { echo "FAIL: time"; fail=1; }
out=$("$MYSH" -c 'time sleep 0.3' 2>&1 >/dev/null | grep real)
case "$out" in real*0m0.3*) ;; *) echo "FAIL: time real: $out"; fail=1;; esac
out=$("$MYSH" -c 'time echo hi | cat' 2>&1 >/dev/null | grep -c '^real')
[ "$out" = 1 ] || { echo "FAIL: time pipeline"; fail=1; }
code 'time false' 1
code 'time true' 0
code 'time ! false' 0
code 'time ! true' 1

# раскрытие имён файлов (доп 4); сортировка побайтовая, как в bash при LC_ALL=C
export LC_ALL=C
touch a.c b.c b.h .hidden.c
mkdir -p d1 d2
touch d1/x.c d2/y.c
same 'echo *.c'
same 'echo [ab].h'
same "echo [ab].h '*.c' \\*.c"
same 'echo *.xyz'
same 'echo .h*'
same 'echo .*'
same 'echo */*.c'
same 'echo [!a].c'
same 'echo ?.c'
same 'echo [a-b].c'
same 'echo d*/'
same 'echo "*.c"'
same "echo '*.c'"
same 'echo \*.c'
same 'echo a"*".c'
same 'echo *.c *.h'
same 'echo [ab]*'
same 'echo *.c | cat'
same 'echo *.c > out.txt; cat out.txt'
same 'cd d1; echo *.c'
same 'ls *.c'
same 'ls d*/*.c | wc -l'
same '(echo *.h)'
same '{ echo *.h; }'
same 'echo /etc/pass*'
same 'echo [[]x]'
same 'echo [a'
same 'echo *.c &'

# синтаксическая ошибка не выполняет ничего
w 'echo a; echo (' ''
code 'echo (' 2

rm -rf "$T"
[ $fail -eq 0 ] && echo "all executor tests passed"
exit $fail