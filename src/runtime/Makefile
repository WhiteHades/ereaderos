# SPDX-License-Identifier: MIT
# One multi-call binary (ereaderosd, ereaderosctl, the Home shell and
# the hardware CLIs) and the frontlight library that KOReader loads through FFI.
CC ?= cc
CFLAGS ?= -O2
C23 = -std=c23 -Wall -Wextra -Werror -pedantic -D_GNU_SOURCE $(CFLAGS)
FBINK ?= /usr

APPLETS = ereaderosd ereaderosctl ereaderos-home ereaderos-localsend ereaderos-device-profile
SOURCES = ereaderos-main.c ereaderos-daemon.c ereaderos-ctl.c ereaderos-system.c \
	ereaderos-shell.c ereaderos-localsend.c ereaderos-ui.c \
	ereaderos-device-profile-cli.c $(LIBRARY_SOURCES)
LIBRARY_SOURCES = ereaderos-frontlight.c ereaderos-hardware.c ereaderos-device-profile.c ereaderos-config.c

all: ereaderos libereaderos-frontlight.so

ereaderos: $(SOURCES) $(wildcard *.h)
	$(CC) $(C23) -I$(FBINK)/include/fbink $(LDFLAGS) -o $@ $(SOURCES) $(FBINK)/lib/libfbink.a -lm

libereaderos-frontlight.so: $(LIBRARY_SOURCES) $(wildcard *.h)
	$(CC) $(C23) -fPIC -shared -Wl,-soname,$@ $(LDFLAGS) -o $@ $(LIBRARY_SOURCES)

install: all
	install -D -m 0755 ereaderos $(DESTDIR)/usr/bin/ereaderos
	for applet in $(APPLETS); do ln -sf ereaderos $(DESTDIR)/usr/bin/$$applet; done
	install -D -m 0755 libereaderos-frontlight.so $(DESTDIR)/usr/lib/ereaderos/libereaderos-frontlight.so
	install -D -m 0755 ereaderos-reader $(DESTDIR)/usr/bin/ereaderos-reader
	install -D -m 0755 ereaderos-terminal $(DESTDIR)/usr/bin/ereaderos-terminal
	for app in koreader terminal; do install -D -m 0644 $$app.desktop $(DESTDIR)/usr/share/applications/$$app.desktop; done
	for lua in covers device font frontlight terminal touchguard; do \
		install -D -m 0644 ereaderos-$$lua.lua $(DESTDIR)/usr/share/ereaderos/ereaderos-$$lua.lua; done
	install -D -m 0644 ereaderos-icons.ttf $(DESTDIR)/usr/share/ereaderos/ereaderos-icons.ttf
	install -D -m 0644 ereaderos-icons.LICENSE $(DESTDIR)/usr/share/ereaderos/ereaderos-icons.LICENSE
	install -D -m 0644 ereaderos-terminal.profile $(DESTDIR)/etc/ereaderos-terminal.profile
	install -D -m 0755 ereaderos-boot $(DESTDIR)/usr/bin/ereaderos-boot
	install -D -m 0755 ereaderos-time.dhcp $(DESTDIR)/usr/share/udhcpc/default.script.d/ereaderos-time
	mkdir -p $(DESTDIR)/mnt/us

clean:
	rm -f ereaderos libereaderos-frontlight.so

.PHONY: all install clean
