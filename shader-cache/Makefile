# SPDX-License-Identifier: MIT
libexecdir ?= /usr/lib/aurora-steam-native/libexec
CFLAGS ?= -O2 -g

all: steam-shader-cache.so

steam-shader-cache.so: preload.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -Wall -Wextra -fPIC -shared $(LDFLAGS) -Wl,-z,defs -o $@ $< -ldl

check: all
	CC="$(CC)" bash ../tests/test-shader-cache.sh

install: all
	install -Dm755 steam-shader-cache.so "$(DESTDIR)$(libexecdir)/steam-shader-cache.so"

clean:
	rm -f steam-shader-cache.so

.PHONY: all check install clean
