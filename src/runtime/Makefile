# SPDX-License-Identifier: MIT
# One multi-call binary (ereaderosd, ereaderosctl, the Home shell and
# LocalSend) and the small library that KOReader loads through FFI.
CC ?= cc
CFLAGS ?= -O2
C23 = -std=c23 -Wall -Wextra -Werror -pedantic -D_GNU_SOURCE $(CFLAGS)
FBINK ?= /usr

APPLETS = ereaderosd ereaderosctl ereaderos-home ereaderos-localsend
SOURCES = ereaderos-main.c ereaderos-daemon.c ereaderos-ctl.c ereaderos-system.c \
	ereaderos-shell.c ereaderos-books.c ereaderos-localsend.c ereaderos-ui.c $(LIBRARY_SOURCES)
LIBRARY_SOURCES = ereaderos-device.c ereaderos-config.c

all: ereaderos libereaderos.so ereaderos-update

ereaderos: $(SOURCES) $(wildcard *.h)
	$(CC) $(C23) -I$(FBINK)/include/fbink $(LDFLAGS) -o $@ $(SOURCES) $(FBINK)/lib/libfbink.a -lm

# On its own, so only an update loads OpenSSL.
ereaderos-update: ereaderos-update.c ereaderos-system.c $(LIBRARY_SOURCES) $(wildcard *.h)
	$(CC) $(C23) -idirafter $(FBINK)/include $(LDFLAGS) -o $@ ereaderos-update.c ereaderos-system.c $(LIBRARY_SOURCES) -L$(FBINK)/lib -lssl -lcrypto

libereaderos.so: $(LIBRARY_SOURCES) $(wildcard *.h)
	$(CC) $(C23) -fPIC -shared -Wl,-soname,$@ $(LDFLAGS) -o $@ $(LIBRARY_SOURCES)

install: all
	install -D -m 0755 ereaderos $(DESTDIR)/usr/bin/ereaderos
	for applet in $(APPLETS); do ln -sf ereaderos $(DESTDIR)/usr/bin/$$applet; done
	install -D -m 0755 libereaderos.so $(DESTDIR)/usr/lib/ereaderos/libereaderos.so
	install -D -m 0755 ereaderos-update $(DESTDIR)/usr/bin/ereaderos-update
	install -D -m 0755 ereaderos-reader $(DESTDIR)/usr/bin/ereaderos-reader
	install -D -m 0755 ereaderos-terminal $(DESTDIR)/usr/bin/ereaderos-terminal
	for app in koreader terminal; do install -D -m 0644 $$app.desktop $(DESTDIR)/usr/share/applications/$$app.desktop; done
	for lua in books covers device font terminal; do \
		install -D -m 0644 ereaderos-$$lua.lua $(DESTDIR)/usr/share/ereaderos/ereaderos-$$lua.lua; done
	install -D -m 0644 ereaderos-icons.ttf $(DESTDIR)/usr/share/ereaderos/ereaderos-icons.ttf
	install -D -m 0644 ereaderos-icons.LICENSE $(DESTDIR)/usr/share/ereaderos/ereaderos-icons.LICENSE
	install -D -m 0644 ereaderos-terminal.profile $(DESTDIR)/etc/ereaderos-terminal.profile
	install -D -m 0755 ereaderos-boot $(DESTDIR)/usr/bin/ereaderos-boot
	install -D -m 0755 ereaderos-time.dhcp $(DESTDIR)/usr/share/udhcpc/default.script.d/ereaderos-time
	mkdir -p $(DESTDIR)/mnt/us

clean:
	rm -f ereaderos ereaderos-update libereaderos.so

.PHONY: all install clean
