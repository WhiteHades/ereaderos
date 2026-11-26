# SPDX-License-Identifier: MIT
# Builds KOReader's libkoreader-cre.so as its kindlehf release does: crengine with
# antiword, chmlib and md4c inside, linked to the libraries KOReader ships beside it,
# with the compiler flags of koreader-base's Makefile.defs for kindlehf. The patches
# in this directory apply on top, in order.
#   make -f Makefile DL=downloads W=work CROSS=arm-kindlehf-linux-gnueabihf- LIBS=koreader/libs MEMO=ereaderos-crcmemo.h
HERE := $(dir $(lastword $(MAKEFILE_LIST)))
include $(HERE)sources.mk
B := $(W)/base
E := $(B)/thirdparty/kpvcrlib/crengine
CC := $(CROSS)gcc
CXX := $(CROSS)g++
HOSTCC ?= cc

ARCH := -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mthumb -mfloat-abi=hard
BASE := -O2 -pipe -fomit-frame-pointer -fno-stack-protector -DNDEBUG -fdata-sections -ffunction-sections -fPIC $(ARCH) -ffile-prefix-map=$(abspath $(W))/=
HIDE := -fvisibility=hidden
CFLAGS := $(BASE) -std=gnu11
CXXFLAGS := $(BASE) -std=gnu++17 $(HIDE) -fvisibility-inlines-hidden
CRE := -include $(W)/crsetup.h -I$(E)/crengine/include -I$(E)/thirdparty/antiword -I$(E)/thirdparty/chmlib/src \
	-I$(W)/freetype/include -I$(W)/harfbuzz/src -I$(W)/unibreak/src -I$(W)/fribidi/lib -I$(W)/gen \
	-I$(W)/jpeg/src -I$(W)/png -I$(W)/webp/src -I$(W)/lunasvg/include -I$(B)/thirdparty/lunasvg/xtended -I$(W)/md4c/src -I$(B)/thirdparty/srell \
	-I$(W)/utf8proc -I$(W)/xxhash -I$(W)/zlib -I$(W)/zstd/lib -I$(W)/luajit/src -I$(B)

ENGINE := qimagescale/qimagescale.cpp $(addprefix src/,chmfmt.cpp cp_stats.cpp cri18n.cpp crtxtenc.cpp docxfmt.cpp \
	epubfmt.cpp fb3fmt.cpp hist.cpp hyphman.cpp lstridmap.cpp lvdocview.cpp lvdrawbuf.cpp lvfnt.cpp lvfntman.cpp \
	lvimg.cpp lvmemman.cpp lvopc.cpp lvpagesplitter.cpp lvrend.cpp lvstream.cpp lvstring.cpp lvstsheet.cpp \
	lvstyles.cpp lvtextfm.cpp lvtinydom.cpp lvxml.cpp mathml.cpp mdfmt.cpp odtfmt.cpp odxutil.cpp pdbfmt.cpp \
	props.cpp renderutil.cpp rtfimp.cpp textlang.cpp txtselector.cpp wordfmt.cpp)
ANTIWORD := asc85enc blocklist chartrans datalist depot dib2eps doclist fail finddata findtext fontlist fonts \
	fonts_u hdrftrlist imgexam listlist misc notes options out2window pdf pictlist prop0 prop2 prop6 prop8 \
	properties propmod rowlist sectlist stylelist stylesheet summary tabstop unix utf8 word2text worddos \
	wordlib wordmac wordwin wordole xmalloc
OBJ := $(W)/obj
OBJS := $(ENGINE:%.cpp=$(OBJ)/engine/%.o) $(ANTIWORD:%=$(OBJ)/antiword/%.o) $(OBJ)/chmlib/chm_lib.o \
	$(OBJ)/chmlib/lzx.o $(OBJ)/md4c/md4c.o $(OBJ)/md4c/md4c-html.o $(OBJ)/md4c/entity.o $(OBJ)/cre.o
NEEDS := freetype.so.6 harfbuzz.so.0 unibreak.so.7 fribidi.so.0 jpeg.so.8 png16.so.16 webp.so.7 webpdemux.so.2 \
	lunasvg.so utf8proc.so.3 xxhash.so.0 z.so.1 zstd.so.1

$(W)/libkoreader-cre.so: $(OBJS) $(W)/crc-memo-tested
	$(CXX) -shared -o $@ -Wl,-soname,libkoreader-cre.so -Wl,-O1,--as-needed,--gc-sections -Wl,--disable-new-dtags \
		-Wl,-rpath,'$$ORIGIN' -Wl,-rpath,'$$ORIGIN/libs' -Wl,-z,noexecstack -Wl,--build-id=none $(ARCH) \
		$(OBJS) $(NEEDS:%=$(LIBS)/lib%) -lm
	$(CROSS)strip --strip-unneeded $@

$(OBJ)/engine/%.o: $(E)/crengine/%.cpp $(W)/.ready
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -ftabstop=4 -Wall $(CRE) -c $< -o $@
$(OBJ)/antiword/%.o: $(E)/thirdparty/antiword/%.c $(W)/.ready
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(HIDE) -DNDEBUG=1 -DANTIWORD_EXTERNAL_IO=1 -include $(W)/crsetup.h -I$(E)/thirdparty/antiword -c $< -o $@
$(OBJ)/chmlib/%.o: $(E)/thirdparty/chmlib/src/%.c $(W)/.ready
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(HIDE) -DNDEBUG=1 -include $(W)/crsetup.h -I$(E)/thirdparty/chmlib/src -c $< -o $@
$(OBJ)/md4c/%.o: $(W)/md4c/src/%.c $(W)/.ready
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@
$(OBJ)/cre.o: $(B)/cre.cpp $(W)/.ready
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -Wall $(CRE) -c $< -o $@

# The unpacked sources come from .ready and stay after the build.
.SECONDARY:
# The CRC memo's own test, on the build host.
$(W)/crc-memo-tested: $(HERE)crc-memo-test.c $(W)/.ready
	rm -rf $(W)/crc-memo $(W)/crc-memo-test
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Werror -I$(E)/crengine/include $< -o $(W)/crc-memo-test -lz
	$(W)/crc-memo-test $(W)/crc-memo && rm -rf $(W)/crc-memo && touch $@

$(E)/%: $(W)/.ready ;
$(W)/md4c/%: $(W)/.ready ;
$(B)/cre.cpp: $(W)/.ready ;

# The sources, unpacked from the pinned downloads; KOReader's lunasvg patches (its
# extended API is in the header crengine uses), the configured headers as koreader-base's
# CMake writes them for kindlehf, and then the ereaderOS patches.
$(W)/.ready: $(HERE)sources.mk $(HERE)Makefile $(wildcard $(HERE)*.patch) $(MEMO)
	rm -rf $(W) && mkdir -p $(W)/gen
	$(foreach s,$(CRE_SOURCES),mkdir -p $(W)/$(firstword $(subst =, ,$(s))) && \
		tar -xf $(DL)/$(notdir $(lastword $(subst =, ,$(s)))) --strip-components=1 -C $(W)/$(firstword $(subst =, ,$(s))) &&) true
	cat $(B)/thirdparty/lunasvg/extended.patch | patch -s -p1 -d $(W)/lunasvg
	cp $(W)/png/scripts/pnglibconf.h.prebuilt $(W)/gen/pnglibconf.h
	sed -e 's/@JPEG_LIB_VERSION@/80/; s/@VERSION@/3.2.0/; s/@LIBJPEG_TURBO_VERSION_NUMBER@/3002000/' \
		-e 's/#cmakedefine \([A-Z_]*\) 1/#define \1 1/; /RIGHT_SHIFT_IS_UNSIGNED 1/d' $(W)/jpeg/src/jconfig.h.in > $(W)/gen/jconfig.h
	sed -e 's/@PACKAGE@/fribidi/; s/@PACKAGE_NAME@/GNU FriBidi/; s/@PACKAGE_BUGREPORT@//; s/@FRIBIDI_VERSION@/1.0.16/' \
		-e 's/@FRIBIDI_MAJOR_VERSION@/1/; s/@FRIBIDI_MINOR_VERSION@/0/; s/@FRIBIDI_MICRO_VERSION@/16/; s/@SIZEOF_INT@/4/' \
		-e 's/@FRIBIDI_INTERFACE_VERSION@/4/g; /@FRIBIDI_MSVC_BUILD_PLACEHOLDER@/d' $(W)/fribidi/lib/fribidi-config.h.in > $(W)/gen/fribidi-config.h
	sed -e 's/#cmakedefine \(DISABLE_CLOEXEC\|_DEBUG\) *1//; s/#cmakedefine HAVE_OFF64_T *1/#define HAVE_OFF64_T 1/' \
		$(B)/thirdparty/kpvcrlib/crsetup.h.cmake > $(W)/crsetup.h
	cp $(MEMO) $(E)/crengine/include/crcmemo.h # the memo is ereaderOS's own, shared with Home's verification
	$(foreach p,$(sort $(wildcard $(HERE)*.patch)),patch -s -p1 -d $(B) < $(p) &&) true
	touch $@
