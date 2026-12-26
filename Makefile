# Builds Boa in two stages, because Boa's own library helps build it:
#
#   1. build/boa-first: the C core, reading lib/ from disk
#   2. build/boa:       the same core with lib/ inside, embedded by
#                       tools/embed.boa running on the first stage

CC      ?= cc
CFLAGS  ?= -O2
PREFIX  ?= /usr/local
WARN    := -Wall -Wextra
FLAGS   := -std=c11 -D_GNU_SOURCE $(WARN) $(CFLAGS) $(CPPFLAGS)
SOURCES := $(wildcard core/*.c)
HEADERS := $(wildcard core/*.h)
LIBRARY := $(wildcard lib/*.boa)

ifeq ($(OS),Windows_NT)
EXE := .exe
FLAGS += -static
endif

BOA := build/boa$(EXE)

all: $(BOA)

$(BOA): $(patsubst core/%.c,build/%.o,$(SOURCES)) build/library.o
	$(CC) $(FLAGS) $^ -o $@ $(LDFLAGS) -lm

build/%.o: core/%.c $(HEADERS) | build
	$(CC) $(FLAGS) -c $< -o $@

build/library.o: build/library.c core/boa.h
	$(CC) $(FLAGS) -Icore -c $< -o $@

build/library.c: build/boa-first$(EXE) $(LIBRARY) tools/embed.boa
	BOA_LIB=lib ./build/boa-first$(EXE) tools/embed.boa $@ lib

build/boa-first$(EXE): $(SOURCES) $(HEADERS) | build
	$(CC) $(FLAGS) -DBOA_BOOTSTRAP $(SOURCES) -o $@ $(LDFLAGS) -lm

build:
	mkdir -p build

test: $(BOA)
	./$(BOA) test

# Runs the tests with every memory mistake made loud, then again collecting
# garbage at every chance.
test-memory: | build
	$(CC) $(FLAGS) -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -DBOA_BOOTSTRAP $(SOURCES) -o build/boa-memory -lm
	BOA_LIB=lib ./build/boa-memory test
	BOA_LIB=lib BOA_GC_STRESS=1 ./build/boa-memory test $(filter-out tests/libraries_test.boa tests/numbers_test.boa tests/collections_test.boa tests/command_test.boa,$(wildcard tests/*_test.boa))

install: $(BOA)
	./$(BOA) install $(DESTDIR)$(PREFIX)/bin/boa --force

clean:
	rm -rf build

.PHONY: all test test-memory install clean
