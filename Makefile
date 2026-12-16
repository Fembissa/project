# Makefile проекта mysh.
#   make          обычная сборка  -> ./mysh
#   make debug    отладочная (-g, ASan + UBSan) -> ./mysh
#   make test     собрать и выполнить тесты лексера, парсера и исполнителя
#   make format   привести исходники к .clang-format
#   make tidy     статический анализ clang-tidy
#   make clean    удалить сборку

.DEFAULT_GOAL := all
CC      ?= gcc
STD     := -std=c2x -D_POSIX_C_SOURCE=200809L
WARN    := -Wall -Wextra
SRC     := $(wildcard src/*.c)
HDR     := $(wildcard src/*.h)
NAME    := mysh

# флаги двух вариантов сборки; объекты каждого лежат в своём каталоге build/<вариант>/
OPT_release := -O2
OPT_debug   := -O0 -g -fno-omit-frame-pointer -fsanitize=address,undefined

define build_rule
build/$(1)/%.o: src/%.c $$(HDR)
	@mkdir -p $$(dir $$@)
	$$(CC) $$(STD) $$(WARN) $$(OPT_$(1)) $$(CFLAGS) -Isrc -c $$< -o $$@

build/$(1)/$(NAME): $$(patsubst src/%.c,build/$(1)/%.o,$$(SRC))
	$$(CC) $$^ -o $$@ $$(OPT_$(1)) $$(LDFLAGS)
endef
$(eval $(call build_rule,release))
$(eval $(call build_rule,debug))

.PHONY: all debug test format tidy clean

all: build/release/$(NAME)
	cp $< $(NAME)

debug: build/debug/$(NAME)
	cp $< $(NAME)

# тесты берут ./mysh из корня; SAN=1 пропускает проверку ulimit -v (ASan резервирует много памяти)
test: all
	bash tests/test_lexer.sh
	bash tests/test_parser.sh
	bash tests/test_exec.sh

format:
	clang-format -i $(SRC) $(HDR)

tidy:
	clang-tidy $(SRC) -- $(STD) -Isrc

clean:
	rm -rf build $(NAME)