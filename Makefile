CC = gcc
CPPFLAGS += -D_GNU_SOURCE -Iinclude
WARNINGS = -std=c11 -Wall -Wextra -Wpedantic -Werror -Wformat=2 -Wshadow -Wconversion
CFLAGS ?= -O2
THREADS = -pthread
PORT ?= 8080
SOURCES = src/main.c src/server.c src/http.c
HEADERS = include/server.h include/http.h

.PHONY: all run clean debug test analyze asan tsan

all: build/http-server

build:
	mkdir -p $@

build/http-server: $(SOURCES) $(HEADERS) Makefile | build
	$(CC) $(CPPFLAGS) $(WARNINGS) $(CFLAGS) $(THREADS) $(SOURCES) $(LDFLAGS) $(LDLIBS) -o $@

run: build/http-server
	./build/http-server $(PORT)

debug: build/http-server-debug

build/http-server-debug: $(SOURCES) $(HEADERS) Makefile | build
	$(CC) $(CPPFLAGS) $(WARNINGS) -Og -g3 $(THREADS) $(SOURCES) $(LDFLAGS) $(LDLIBS) -o $@

asan: build/http-server-asan

build/http-server-asan: $(SOURCES) $(HEADERS) Makefile | build
	$(CC) $(CPPFLAGS) $(WARNINGS) -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-pie $(THREADS) $(SOURCES) $(LDFLAGS) $(LDLIBS) -no-pie -o $@

tsan: build/http-server-tsan

build/http-server-tsan: $(SOURCES) $(HEADERS) Makefile | build
	$(CC) $(CPPFLAGS) $(WARNINGS) -O1 -g -fno-omit-frame-pointer -fsanitize=thread -fno-pie $(THREADS) $(SOURCES) $(LDFLAGS) $(LDLIBS) -no-pie -o $@

analyze: | build
	$(CC) $(CPPFLAGS) $(WARNINGS) -fanalyzer $(THREADS) $(SOURCES) $(LDFLAGS) $(LDLIBS) -o build/http-server-analyzed
	cppcheck --quiet --enable=warning,style,performance,portability --error-exitcode=1 --std=c11 --platform=unix64 $(CPPFLAGS) src

test: build/http-server
	python3 tests/test_server.py ./build/http-server

clean:
	rm -rf build
