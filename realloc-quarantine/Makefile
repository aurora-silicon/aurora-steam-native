# SPDX-License-Identifier: MIT
libexecdir ?= /usr/lib/aurora-steam-native/libexec
CFLAGS ?= -O2 -g

all: steam-realloc-quarantine.so

steam-realloc-quarantine.so: preload.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -Wall -Wextra -fPIC -shared $(LDFLAGS) -Wl,-z,defs -o $@ $< -ldl -pthread

check: all
	CC="$(CC)" bash ../tests/test-realloc-quarantine.sh

install: all
	install -Dm755 steam-realloc-quarantine.so "$(DESTDIR)$(libexecdir)/steam-realloc-quarantine.so"

clean:
	rm -f steam-realloc-quarantine.so

.PHONY: all check install clean
