# SPDX-License-Identifier: MIT
libexecdir ?= /usr/lib/aurora-steam-native/libexec
CFLAGS ?= -O2 -g

all: steam-file-dialog.so

steam-file-dialog.so: preload.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -Wall -Wextra -fPIC -shared $(LDFLAGS) -Wl,-z,defs -o $@ $< -ldl -lpthread

check: all
	CC="$(CC)" bash ../tests/test-file-dialog.sh

install: all
	install -Dm755 steam-file-dialog.so "$(DESTDIR)$(libexecdir)/steam-file-dialog.so"

clean:
	rm -f steam-file-dialog.so

.PHONY: all check install clean
