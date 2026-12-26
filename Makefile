# plainview: just the picture.
#
#   make                        build
#   make check                  tests, with the memory checkers on
#   make install                into /usr/local (needs root)
#   make install PREFIX=~/.local	only for you
#
# Leave a format out:  make WITHOUT="jxl heif"

VERSION  = 1.0.0
PREFIX  ?= /usr/local
DESTDIR ?=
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

all: $(B)/plainview $(B)/plainview-codec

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

clean:
	rm -rf build build-check

.PHONY: all clean
