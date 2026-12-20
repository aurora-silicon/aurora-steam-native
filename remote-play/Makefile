# SPDX-License-Identifier: MIT
libexecdir ?= /usr/lib/aurora-steam-native/libexec
CFLAGS ?= -O2 -g
libs = libavcodec libavutil libva
shared = $(CC) $(CPPFLAGS) $(CFLAGS) -Wall -Wextra -fPIC -shared $(LDFLAGS) -Wl,-z,defs
# Steam bundles stripped versions of the same FFmpeg sonames. Prefer the
# distribution codec ABI only for this dynamically loaded backend, putting
# Fedora's libavcodec-freeworld directory ahead of libdir so it is not shadowed.
avcodec_libdir := $(shell pkg-config --variable=libdir libavcodec)
host = -Wl,--disable-new-dtags,-rpath,$(avcodec_libdir)/ffmpeg:$(avcodec_libdir)
all: remote-play.so remote-play-va.so

remote-play.so: preload.c bridge.h
	$(shared) -o $@ $< -ldl -pthread

remote-play-va.so: decode.c bridge.h
	$(shared) $(host) -o $@ $< $(shell pkg-config --cflags --libs $(libs))

install: remote-play.so remote-play-va.so
	install -Dm755 -t $(DESTDIR)$(libexecdir) $^

clean:
	rm -f remote-play.so remote-play-va.so

.PHONY: all clean install

.PHONY: check check-va
check: all
	bash ../tests/test-remote-play.sh
check-va: all
	bash ../tests/test-remote-play.sh --va
