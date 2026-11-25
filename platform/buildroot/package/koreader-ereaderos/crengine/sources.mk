# SPDX-License-Identifier: MIT
# The sources of KOReader v2026.07.1's libkoreader-cre.so for kindlehf: koreader-base
# and its crengine at the commits that release pins, and the headers of the libraries
# it links, at the versions koreader-base pins (their MD5s there match these SHA-256s).
CRE_BASE = 6e4bc81af4e04f78d81677a323a780a71b29702a
CRE_ENGINE = b32a88ffbbf505cf2ea5208c1a49002d70d3609f
CRE_LUAJIT = 3c4f9fe2052b8d08a917ac0d5f38563f0297b5a3
# directory=url, in the order they are unpacked
CRE_SOURCES = \
	base=https://github.com/koreader/koreader-base/archive/$(CRE_BASE).tar.gz \
	base/thirdparty/kpvcrlib/crengine=https://github.com/koreader/crengine/archive/$(CRE_ENGINE).tar.gz \
	freetype=https://github.com/freetype/freetype/archive/refs/tags/VER-2-14-3.tar.gz \
	harfbuzz=https://github.com/harfbuzz/harfbuzz/releases/download/14.2.1/harfbuzz-14.2.1.tar.xz \
	unibreak=https://github.com/adah1972/libunibreak/releases/download/libunibreak_7_0/libunibreak-7.0.tar.gz \
	fribidi=https://github.com/fribidi/fribidi/releases/download/v1.0.16/fribidi-1.0.16.tar.xz \
	jpeg=https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.2.0/libjpeg-turbo-3.2.0.tar.gz \
	png=https://github.com/pnggroup/libpng/archive/refs/tags/v1.6.58.tar.gz \
	webp=https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz \
	lunasvg=https://github.com/sammycage/lunasvg/archive/refs/tags/v2.3.9.tar.gz \
	md4c=https://github.com/mity/md4c/archive/refs/tags/release-0.5.3.tar.gz \
	utf8proc=https://github.com/JuliaStrings/utf8proc/archive/refs/tags/v2.11.3.tar.gz \
	xxhash=https://github.com/Cyan4973/xxHash/archive/refs/tags/v0.8.3.tar.gz \
	zlib=https://github.com/madler/zlib/releases/download/v1.3.2/zlib-1.3.2.tar.xz \
	zstd=https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz \
	luajit=https://github.com/LuaJIT/LuaJIT/archive/$(CRE_LUAJIT).tar.gz
