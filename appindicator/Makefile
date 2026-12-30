# SPDX-License-Identifier: MIT
libexecdir ?= /usr/lib/aurora-steam-native/libexec
CFLAGS ?= -O2 -g

all: libappindicator.so.1

libappindicator.so.1: shim.c libappindicator.map
	$(CC) $(CPPFLAGS) $(CFLAGS) -Wall -Wextra -fPIC -fvisibility=hidden -shared \
		$(LDFLAGS) -Wl,-z,defs -Wl,-soname,libappindicator.so.1 \
		-Wl,--version-script=libappindicator.map -o $@ shim.c \
		-Wl,--as-needed -ldl -lpthread

check: all
	CC="$(CC)" bash ../tests/test-appindicator.sh

install: all
	install -Dm755 libappindicator.so.1 "$(DESTDIR)$(libexecdir)/appindicator/libappindicator.so.1"

clean:
	rm -f libappindicator.so.1

.PHONY: all check install clean
