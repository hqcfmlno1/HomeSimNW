CC = gcc
CFLAGS = -std=c11 -Wall -Wextra -Wpedantic -O2
LDLIBS = -lcrypto
PG_ARCH := $(shell $(CC) -dumpmachine)
PG_CPPFLAGS ?= $(shell pkg-config --cflags libpq 2>/dev/null || printf '%s' '-Ibuild/deps/usr/include/postgresql')
PG_LDLIBS ?= $(shell pkg-config --libs libpq 2>/dev/null || printf '%s' '-Lbuild/deps/usr/lib/$(PG_ARCH) -lpq')
COMMON = $(wildcard src/common/*.c)
SERVER = $(wildcard src/device/*.c)
CLIENT = $(wildcard src/client/*.c)
COMMON_HEADERS = $(wildcard src/common/*.h)
SERVER_HEADERS = $(wildcard src/device/*.h) $(COMMON_HEADERS)
CLIENT_HEADERS = $(wildcard src/client/*.h) $(COMMON_HEADERS)

all: device client

device: build/device

client: build/client

build/device: $(SERVER) $(COMMON) $(SERVER_HEADERS) Makefile | build build/deps/.ready
	$(CC) $(CPPFLAGS) $(PG_CPPFLAGS) -Isrc/common $(CFLAGS) -pthread $(SERVER) $(COMMON) $(LDFLAGS) $(LDLIBS) $(PG_LDLIBS) -Wl,-rpath,'$$ORIGIN/deps/usr/lib/$(PG_ARCH)' -o $@

build/client: $(CLIENT) $(COMMON) $(CLIENT_HEADERS) Makefile | build
	$(CC) $(CPPFLAGS) -Isrc/common $(CFLAGS) $(CLIENT) $(COMMON) $(LDFLAGS) $(LDLIBS) -o $@

build:
	mkdir -p $@

build/deps/.ready: | build
	@mkdir -p build/deps
	@if ! pkg-config --exists libpq; then \
		cd build/deps && apt-get download libpq-dev libpq5 && \
		for package in ./*.deb; do dpkg-deb -x "$$package" . || exit 1; done; \
	fi
	@touch $@

run: all
	./run.sh

db-up:
	./db.sh start

db-down:
	./db.sh stop

test: all
	python3 tests/postgres_integration.py

clean:
	rm -f build/device build/client

.PHONY: all device client run clean db-up db-down test

WEB_PORT ?= 8080
WEB_DEVICE_PORT ?= 45002
WEB_DB_PORT ?= 55433
WEB_DB_ENV = HOMESIM_DB_CONTAINER=homesim-web-postgres HOMESIM_DB_VOLUME=homesim_web_pgdata HOMESIM_DB_PORT=$(WEB_DB_PORT)

web: device
	$(WEB_DB_ENV) ./db.sh start
	$(WEB_DB_ENV) python3 web/server.py --port $(WEB_PORT) --device-port $(WEB_DEVICE_PORT) --db-port $(WEB_DB_PORT)

web-db-down:
	$(WEB_DB_ENV) ./db.sh stop

.PHONY: web web-db-down
