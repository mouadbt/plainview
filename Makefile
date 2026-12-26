# plainview: just the picture.
#
#   make                         build
#   make install                 into /usr/local (needs root)
#   make install PREFIX=~/.local only for you
#   make uninstall               with the same PREFIX
#   make -j check                tests, also with the memory checkers on
#   make fuzz SECONDS=60         broken files for our own readers (needs clang)
#
# Leave a format out:  make WITHOUT="jxl heif"

VERSION  = 1.0.1
PREFIX  ?= /usr/local
DESTDIR ?=
# not every shell turns the ~ of PREFIX=~/.local into the home folder
override PREFIX := $(patsubst ~/%,$(HOME)/%,$(PREFIX))
bindir   = $(PREFIX)/bin
libexec  = $(PREFIX)/lib/plainview
datadir  = $(PREFIX)/share

CC      ?= cc
PKG     ?= pkg-config
B       ?= build
CFLAGS  ?= -O2 -g
WARN     = -Wall -Wextra -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wno-missing-field-initializers
# what distributions use to make a mistake in here harmless
HARDEN  ?= -fstack-protector-strong -fPIE -D_FORTIFY_SOURCE=2
HARDEN_LD ?= -pie -Wl,-z,relro,-z,now,-z,noexecstack
ALL      = -std=gnu11 $(WARN) $(HARDEN) $(CFLAGS) $(CPPFLAGS) -DVERSION='"$(VERSION)"' -MMD -MP

# libraries: these are needed ...
APP_LIBS   = gtk+-3.0 gio-unix-2.0
CODEC_LIBS = cairo libjpeg libpng zlib lcms2
# ... and these are used if they are there
has      = $(if $(filter $(1),$(WITHOUT)),,$(shell $(PKG) --exists $(2) 2>/dev/null && echo 1))
ifeq ($(call has,webp,libwebp libwebpdemux libwebpmux),1)
CODEC_LIBS += libwebp libwebpdemux libwebpmux
FORMATS    += -DHAVE_WEBP
endif
ifeq ($(call has,avif,libavif),1)
CODEC_LIBS += libavif
FORMATS    += -DHAVE_AVIF
endif
ifeq ($(call has,heif,libheif),1)
CODEC_LIBS += libheif
FORMATS    += -DHAVE_HEIF
endif
ifeq ($(call has,jxl,libjxl libjxl_threads),1)
CODEC_LIBS += libjxl libjxl_threads
FORMATS    += -DHAVE_JXL
endif
ifeq ($(call has,tiff,libtiff-4),1)
CODEC_LIBS += libtiff-4
FORMATS    += -DHAVE_TIFF
endif
ifeq ($(call has,svg,librsvg-2.0),1)
CODEC_LIBS += librsvg-2.0
FORMATS    += -DHAVE_RSVG
endif
ifeq ($(call has,turbojpeg,libturbojpeg),1)
CODEC_LIBS += libturbojpeg
FORMATS    += -DHAVE_TURBOJPEG
endif

APP_CFLAGS   := $(shell $(PKG) --cflags $(APP_LIBS))
APP_LDLIBS   := $(shell $(PKG) --libs $(APP_LIBS)) -lm
CODEC_CFLAGS := $(shell $(PKG) --cflags $(CODEC_LIBS)) $(FORMATS)
CODEC_LDLIBS := $(shell $(PKG) --libs $(CODEC_LIBS)) -lm

APP   = $(patsubst src/%.c,$(B)/%.o,$(wildcard src/app/*.c))
CODEC = $(patsubst src/%.c,$(B)/%.o,$(wildcard src/codec/*.c))

missing = $(strip $(foreach f,WEBP AVIF HEIF JXL TIFF RSVG TURBOJPEG,$(if $(filter -DHAVE_$f,$(FORMATS)),,$f)))

all: $(B)/plainview $(B)/plainview-codec
	$(if $(missing),@echo "built without: $(missing) (their libraries were not found)")

$(B)/plainview: $(APP)
	$(CC) $(CFLAGS) $(HARDEN_LD) $(LDFLAGS) -o $@ $^ -Wl,--as-needed $(APP_LDLIBS)

$(B)/plainview-codec: $(CODEC)
	$(CC) $(CFLAGS) $(HARDEN_LD) $(LDFLAGS) -o $@ $^ -Wl,--as-needed $(CODEC_LDLIBS)

$(B)/app/%.o: src/app/%.c
	@mkdir -p $(@D)
	$(CC) $(ALL) $(APP_CFLAGS) -DLIBEXEC='"$(libexec)"' -c -o $@ $<

$(B)/codec/%.o: src/codec/%.c
	@mkdir -p $(@D)
	$(CC) $(ALL) $(CODEC_CFLAGS) -c -o $@ $<

-include $(APP:.o=.d) $(CODEC:.o=.d)

# --- install ---

# the desktop only looks for programs in these; with others it has to know the way
command = $(if $(filter /usr /usr/local,$(PREFIX)),plainview,$(bindir)/plainview)

install: all
	install -Dm755 $(B)/plainview $(DESTDIR)$(bindir)/plainview
	install -Dm755 $(B)/plainview-codec $(DESTDIR)$(libexec)/plainview-codec
	install -Dm644 data/plainview.1 $(DESTDIR)$(datadir)/man/man1/plainview.1
	install -d $(DESTDIR)$(datadir)/applications
	sed 's|^Exec=plainview|Exec=$(command)|' data/plainview.desktop > $(DESTDIR)$(datadir)/applications/plainview.desktop
	chmod 644 $(DESTDIR)$(datadir)/applications/plainview.desktop
	$(if $(DESTDIR),,-update-desktop-database -q $(datadir)/applications 2>/dev/null)

uninstall:
	rm -f $(DESTDIR)$(bindir)/plainview $(DESTDIR)$(libexec)/plainview-codec
	rm -f $(DESTDIR)$(datadir)/man/man1/plainview.1 $(DESTDIR)$(datadir)/applications/plainview.desktop
	-rmdir $(DESTDIR)$(libexec) 2>/dev/null
	$(if $(DESTDIR),,-update-desktop-database -q $(datadir)/applications 2>/dev/null)

# --- tests ---

CHECKED = $(MAKE) --no-print-directory B=build-check HARDEN= HARDEN_LD= CPPFLAGS=-DNO_BOX \
	CFLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined"
export ASAN_OPTIONS = detect_leaks=0:verify_asan_link_order=0

$(B)/drive.so: tests/drive.c
	@mkdir -p $(@D)
	$(CC) $(ALL) -shared -fPIC $(APP_CFLAGS) -o $@ $< $(APP_LDLIBS)

$(B)/slow.so: tests/slow.c
	@mkdir -p $(@D)
	$(CC) -O2 -Wall -Wextra -shared -fPIC -o $@ $< -ldl

$(B)/escape: tests/escape.c src/codec/box.c src/codec/codec.h
	@mkdir -p $(@D)
	$(CC) $(ALL) -pie -o $@ tests/escape.c src/codec/box.c

checked:
	+$(CHECKED) all build-check/drive.so build-check/slow.so

check: check-box check-install check-reader check-reader-checked check-window check-window-checked

check-box: $(B)/escape
	@for kind in 0 1 2; do $(B)/escape $$kind README.md || exit 1; done

# into a home folder of its own, and away again
check-install: all
	@rm -rf $(B)/home && mkdir -p $(B)/home
	@HOME=$(CURDIR)/$(B)/home $(MAKE) -s --no-print-directory install 'PREFIX=~/.local'
	@grep -qxF 'Exec=$(CURDIR)/$(B)/home/.local/bin/plainview %U' $(B)/home/.local/share/applications/plainview.desktop
	@test -x $(B)/home/.local/bin/plainview -a -x $(B)/home/.local/lib/plainview/plainview-codec
	@HOME=$(CURDIR)/$(B)/home $(MAKE) -s --no-print-directory uninstall 'PREFIX=~/.local'
	@test -z "$$(find $(B)/home -name 'plainview*')" && echo "install: passed"

check-reader: all
	@python3 -B tests/reader.py

check-reader-checked: checked
	@CODEC=build-check/plainview-codec python3 -B tests/reader.py

check-window: all $(B)/drive.so $(B)/slow.so
	@if command -v broadwayd >/dev/null; then python3 -B tests/window.py 97; \
	 else echo "window: skipped, needs broadwayd (comes with GTK 3)"; fi

check-window-checked: checked
	@if command -v broadwayd >/dev/null; then BUILD=build-check python3 -B tests/window.py 98; fi

SECONDS ?= 60
fuzz:
	@mkdir -p build-check/found
	clang -std=gnu11 -g -O1 -DNO_BOX -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined \
		$(CODEC_CFLAGS) -o build-check/fuzz tests/fuzz.c \
		$(patsubst %,src/codec/%.c,image color exif gif png small tiff) $(CODEC_LDLIBS)
	build-check/fuzz -max_total_time=$(SECONDS) -max_len=20000 -artifact_prefix=build-check/ build-check/found

clean:
	rm -rf build build-check

.PHONY: all install uninstall clean checked check check-box check-install check-reader \
	check-reader-checked check-window check-window-checked fuzz
