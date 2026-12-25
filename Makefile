VERSION := 0.4.0
CC ?= cc
PKG_CONFIG ?= pkg-config

WARN := -Wall -Wextra -Wshadow -Wformat=2 -Wstrict-prototypes \
        -Wmissing-prototypes -Wpointer-arith -Wcast-qual -Wwrite-strings -Wundef
CFLAGS ?= -O2 -g
ALL_CFLAGS := -Isrc -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
              -DDISK_VERSION=\"$(VERSION)\" $(if $(filter -O%,$(CFLAGS)),,$(CFLAGS)) \
              -std=c99 -pthread $(WARN)
ifneq ($(filter -O%,$(CFLAGS)),)
ALL_CFLAGS += $(CFLAGS)
endif

CORE_SRC := src/core/scan.c src/core/util.c src/core/json.c \
            src/core/treemap.c src/core/report.c src/core/status.c \
            src/core/mesh.c
CORE_HDR := $(wildcard src/core/*.h)
GTK_CFLAGS := $(shell $(PKG_CONFIG) --cflags gtk+-3.0 x11 2>/dev/null)
GTK_LIBS := $(shell $(PKG_CONFIG) --libs gtk+-3.0 x11 2>/dev/null)
HAVE_GTK := $(shell $(PKG_CONFIG) --exists gtk+-3.0 2>/dev/null && echo 1)

ifneq ($(HAVE_GTK),)
UI_SRC := src/ui/disk_ui.c
UI_CFLAGS := $(GTK_CFLAGS)
UI_LIBS := $(GTK_LIBS) -lm
else
UI_SRC := src/ui/disk_ui_stub.c
UI_CFLAGS :=
UI_LIBS :=
endif

all: atlas-disk

atlas-disk: $(CORE_SRC) $(UI_SRC) src/main.c $(CORE_HDR) src/ui/disk_ui.h
	$(CC) $(ALL_CFLAGS) $(UI_CFLAGS) -o $@ src/main.c $(CORE_SRC) $(UI_SRC) $(UI_LIBS) -pthread

tests/test_core: tests/test_core.c $(CORE_SRC) $(CORE_HDR)
	$(CC) $(ALL_CFLAGS) -Wno-format-truncation -o $@ tests/test_core.c $(CORE_SRC)

test: tests/test_core
	./tests/test_core

run: atlas-disk
	./atlas-disk --ui

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
APPDIR ?= $(DATADIR)/applications
ICONDIR ?= $(DATADIR)/icons/hicolor/scalable/apps

install: atlas-disk
	install -Dm755 atlas-disk "$(DESTDIR)$(BINDIR)/atlas-disk"
	install -Dm644 data/atlas-disk.desktop "$(DESTDIR)$(APPDIR)/atlas-disk.desktop"
	install -Dm644 data/atlas-disk.svg "$(DESTDIR)$(ICONDIR)/atlas-disk.svg"
	@if [ -z "$(DESTDIR)" ]; then \
	  if command -v update-desktop-database >/dev/null 2>&1; then \
	    update-desktop-database "$(APPDIR)" >/dev/null 2>&1 || true; \
	  fi; \
	  if command -v gtk-update-icon-cache >/dev/null 2>&1; then \
	    gtk-update-icon-cache -f -t "$(DATADIR)/icons/hicolor" >/dev/null 2>&1 || true; \
	  fi; \
	fi

uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/atlas-disk" \
	      "$(DESTDIR)$(APPDIR)/atlas-disk.desktop" \
	      "$(DESTDIR)$(ICONDIR)/atlas-disk.svg"
	@if [ -z "$(DESTDIR)" ]; then \
	  if command -v update-desktop-database >/dev/null 2>&1; then \
	    update-desktop-database "$(APPDIR)" >/dev/null 2>&1 || true; \
	  fi; \
	  if command -v gtk-update-icon-cache >/dev/null 2>&1; then \
	    gtk-update-icon-cache -f -t "$(DATADIR)/icons/hicolor" >/dev/null 2>&1 || true; \
	  fi; \
	fi

clean:
	rm -f atlas-disk tests/test_core

.PHONY: all test run install uninstall clean
