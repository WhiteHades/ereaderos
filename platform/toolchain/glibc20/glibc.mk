# SPDX-License-Identifier: MIT
# Build the qualified glibc 2.20 source inputs in a private output tree.
# Invoke with make -f platform/toolchain/glibc20/glibc.mk stage.
# This stages libraries for image construction and never installs to the host.
# Thumb patch: upstream glibc 5ba6405338c280a3d84dcab1a11dcd1df9b5bee8.
# Compiler detection patch: crosstool-ng 3a39186a4ba7f549e4297f77ca28d89ae6b615b7.
# Upstream patch code retains glibc licensing in COPYING.LIB.

SHELL := /bin/bash
.SHELLFLAGS := -eu -o pipefail -c
.ONESHELL:
.DEFAULT_GOAL := help

override RECIPE_DIR := $(abspath $(dir $(realpath $(lastword $(MAKEFILE_LIST)))))
override PROJECT_ROOT := $(abspath $(RECIPE_DIR)/../../..)
override EXPECTED_RECIPE_DIR := $(PROJECT_ROOT)/platform/toolchain/glibc20
override WORK_ROOT := $(PROJECT_ROOT)/build/glibc20-qualified
override SOURCE_DIR := $(WORK_ROOT)/source
override BUILD_DIR := $(WORK_ROOT)/build
override INSTALL_ROOT := $(WORK_ROOT)/install_root

override GLIBC_REF := $(PROJECT_ROOT)/../../reference/glibc
override GLIBC_COMMIT := b8079dd0d360648e4e8de48656c5c38972621072
override THUMB_PATCH := $(RECIPE_DIR)/patches/0001-arm-thumb-load-address.patch
override THUMB_PATCH_SHA := cb6e40dccfdb5442436ca83b56ef90ebc00452884366832fa34226457215fd20
override GCC10_PATCH := $(RECIPE_DIR)/patches/0002-gcc-version-detection.patch
override GCC10_PATCH_SHA := b20c8b903900ec89c9ba8d3c4ba191dcd1ab563682aeac0e4b9c1cc5eb0ac28c

override TOOLCHAIN_ROOT := $(PROJECT_ROOT)/build/c23-toolchain-v2/arm-kindlehf-linux-gnueabihf
override TOOLCHAIN_BIN := $(TOOLCHAIN_ROOT)/bin
override TARGET := arm-kindlehf-linux-gnueabihf
override CC := $(TOOLCHAIN_BIN)/$(TARGET)-gcc
override CXX := $(TOOLCHAIN_BIN)/$(TARGET)-g++
override AR := $(TOOLCHAIN_BIN)/$(TARGET)-ar
override RANLIB := $(TOOLCHAIN_BIN)/$(TARGET)-ranlib
override AS := $(TOOLCHAIN_BIN)/$(TARGET)-as
override LD := $(TOOLCHAIN_BIN)/$(TARGET)-ld
override NM := $(TOOLCHAIN_BIN)/$(TARGET)-nm
override EXPECTED_CC_SHA := c20928cb9aa72b55c62d9f7c57c7057d559f8f0f8dce9ed1e1b352d26b624ce9
override EXPECTED_CC_VERSION := arm-kindlehf-linux-gnueabihf-gcc (crosstool-NG UNKNOWN - NiLuJe) 14.4.0
override EXPECTED_CXX_SHA := f16cbbd8667b685d54a46460ada7cd7f6a88d72ae696b42fbb90103c82e27a2a
override EXPECTED_AR_SHA := 7884700b9f4619ca0df95902a0e210961a2e4cd50d1d9c86f38b3dcd63a317b2
override EXPECTED_RANLIB_SHA := 2f4ef086a17f5cc0ec1635f71d6f66e888a09b48b808da354776fd83e32e681b
override EXPECTED_AS_SHA := 505b77399a0385d61350b98fee3e6c1fa2389cb6e5a1b17287799193d2778119
override EXPECTED_LD_SHA := 64c5cce9d877cb8102f3b31bd33fac5092a024a3d76acf37d377df00ea1fbc39
override EXPECTED_NM_SHA := 71f8342fb7e46b7049daba906b22eff08cb0dafe10369744f86c4b1d8d181cb6
override EXPECTED_HOST_MAKE := $(PROJECT_ROOT)/build/glibc20-host/make-4.3
override EXPECTED_HOST_MAKE_SHA := 92f646030615cd98490a68a94c0aefd87b552be3158b941c02e43b0bfdb576db
override CFLAGS := -O2 -g -fcommon -Wno-error=implicit-function-declaration -Wno-error=implicit-int -Wno-error=declaration-missing-parameter-type -Wno-error=int-conversion
override CONFIG_ARGS := --build=x86_64-unknown-linux-gnu --host=arm-kindlehf-linux-gnueabihf --prefix=/usr --with-headers=$(TOOLCHAIN_ROOT)/arm-kindlehf-linux-gnueabihf/sysroot/usr/include --enable-kernel=4.1

.PHONY: help inputs prepare configure build stage

help:
	@printf '%s\n' \
	  'prepare   archive glibc 2.20 and apply the two pinned source patches' \
	  'configure run the recorded cross configure in the private build directory' \
	  'build     run glibc make all with pinned GNU Make 4.3 (-j2)' \
	  'stage     install under private work/install_root only'

inputs:
	@test "$(RECIPE_DIR)" = "$(EXPECTED_RECIPE_DIR)" || { echo "unsafe recipe directory: $(RECIPE_DIR)" >&2; exit 1; }
	@test "$(PROJECT_ROOT)" != / || { echo "unsafe project root" >&2; exit 1; }
	@test "$(WORK_ROOT)" = "$(PROJECT_ROOT)/build/glibc20-qualified" || { echo "unsafe work path" >&2; exit 1; }
	@test -x "$(EXPECTED_HOST_MAKE)" || { echo "pinned host make is absent" >&2; exit 1; }
	@test "$$(sha256sum "$(EXPECTED_HOST_MAKE)" | awk '{print $$1}')" = "$(EXPECTED_HOST_MAKE_SHA)" || { echo "pinned host make hash mismatch" >&2; exit 1; }
	@test "$$($(EXPECTED_HOST_MAKE) --version | sed -n '1p')" = "GNU Make 4.3" || { echo "pinned host make version mismatch" >&2; exit 1; }
	@test -x "$(CC)" || { echo "pinned target compiler is absent" >&2; exit 1; }
	@test "$$(sha256sum "$(CC)" | awk '{print $$1}')" = "$(EXPECTED_CC_SHA)" || { echo "target compiler hash mismatch" >&2; exit 1; }
	@test "$$($(CC) --version | sed -n '1p')" = "$(EXPECTED_CC_VERSION)" || { echo "target compiler version mismatch" >&2; exit 1; }
	@test "$$($(CC) -dumpmachine)" = "$(TARGET)" || { echo "target compiler triple mismatch" >&2; exit 1; }
	@test -x "$(CXX)" || { echo "pinned target C++ compiler is absent" >&2; exit 1; }
	@test "$$(sha256sum "$(CXX)" | awk '{print $$1}')" = "$(EXPECTED_CXX_SHA)" || { echo "target C++ compiler hash mismatch" >&2; exit 1; }
	@test "$$($(CXX) -dumpmachine)" = "$(TARGET)" || { echo "target C++ compiler triple mismatch" >&2; exit 1; }
	@test -x "$(AR)" && test -x "$(RANLIB)" && test -x "$(AS)" && test -x "$(LD)" && test -x "$(NM)" || { echo "one or more pinned target binutils are absent" >&2; exit 1; }
	@test "$$(sha256sum "$(AR)" | awk '{print $$1}')" = "$(EXPECTED_AR_SHA)" || { echo "target ar hash mismatch" >&2; exit 1; }
	@test "$$(sha256sum "$(RANLIB)" | awk '{print $$1}')" = "$(EXPECTED_RANLIB_SHA)" || { echo "target ranlib hash mismatch" >&2; exit 1; }
	@test "$$(sha256sum "$(AS)" | awk '{print $$1}')" = "$(EXPECTED_AS_SHA)" || { echo "target assembler hash mismatch" >&2; exit 1; }
	@test "$$(sha256sum "$(LD)" | awk '{print $$1}')" = "$(EXPECTED_LD_SHA)" || { echo "target linker hash mismatch" >&2; exit 1; }
	@test "$$(sha256sum "$(NM)" | awk '{print $$1}')" = "$(EXPECTED_NM_SHA)" || { echo "target nm hash mismatch" >&2; exit 1; }
	@test "$$(sha256sum "$(THUMB_PATCH)" | awk '{print $$1}')" = "$(THUMB_PATCH_SHA)" || { echo "upstream Thumb patch hash mismatch" >&2; exit 1; }
	@test "$$(sha256sum "$(GCC10_PATCH)" | awk '{print $$1}')" = "$(GCC10_PATCH_SHA)" || { echo "crosstool-ng compiler-version patch hash mismatch" >&2; exit 1; }
	@test "$$(git -C "$(GLIBC_REF)" rev-parse "$(GLIBC_COMMIT)^{commit}")" = "$(GLIBC_COMMIT)" || { echo "pinned glibc reference commit unavailable" >&2; exit 1; }
	@test ! -L "$(WORK_ROOT)" || { echo "work root may not be a symlink" >&2; exit 1; }
	@echo "all pinned inputs verified"

prepare: inputs
	if [[ -e "$(WORK_ROOT)" ]]; then
	  [[ -d "$(WORK_ROOT)" && -f "$(WORK_ROOT)/.prepared" && ! -L "$(WORK_ROOT)/.prepared" ]] || { echo "work root exists without recipe-owned prepared marker; refusing overwrite" >&2; exit 1; }
	  grep -Fxq "glibc=$(GLIBC_COMMIT) thumb=$(THUMB_PATCH_SHA) gcc10=$(GCC10_PATCH_SHA)" "$(WORK_ROOT)/.prepared" || { echo "prepared marker mismatch" >&2; exit 1; }
	  [[ -d "$(SOURCE_DIR)" && ! -L "$(SOURCE_DIR)" && -d "$(BUILD_DIR)" && ! -L "$(BUILD_DIR)" ]] || { echo "prepared source/build paths missing or unsafe" >&2; exit 1; }
	  echo "private source and build directories already prepared"
	  exit 0
	fi
	mkdir "$(WORK_ROOT)"
	mkdir "$(SOURCE_DIR)" "$(BUILD_DIR)"
	git -C "$(GLIBC_REF)" archive --format=tar "$(GLIBC_COMMIT)" | tar -xf - -C "$(SOURCE_DIR)"
	patch --batch --forward -p1 -d "$(SOURCE_DIR)" < "$(THUMB_PATCH)"
	patch --batch --forward -p1 -d "$(SOURCE_DIR)" < "$(GCC10_PATCH)"
	printf '%s\n' "glibc=$(GLIBC_COMMIT) thumb=$(THUMB_PATCH_SHA) gcc10=$(GCC10_PATCH_SHA)" > "$(WORK_ROOT)/.prepared"
	echo "private source archive prepared"

configure: prepare
	[[ ! -L "$(BUILD_DIR)/.configured" && ! -L "$(BUILD_DIR)/config.status" ]] || { echo "configure state may not be a symlink" >&2; exit 1; }
	if [[ -f "$(BUILD_DIR)/.configured" ]]; then
	  [[ -f "$(BUILD_DIR)/config.status" ]] || { echo "configure marker exists without config.status" >&2; exit 1; }
	  grep -Fxq "glibc=$(GLIBC_COMMIT) cc=$(EXPECTED_CC_SHA) cflags=$(CFLAGS)" "$(BUILD_DIR)/.configured" || { echo "configure marker mismatch" >&2; exit 1; }
	  echo "private build directory already configured"
	  exit 0
	fi
	[[ ! -e "$(BUILD_DIR)/config.status" && ! -e "$(BUILD_DIR)/configure.log" ]] || { echo "unmarked configure artifacts exist; refusing overwrite" >&2; exit 1; }
	cd "$(BUILD_DIR)"
	if ! env PATH="$(TOOLCHAIN_BIN):$$PATH" \
	  CC="$(CC)" CXX="$(CXX)" AR="$(AR)" RANLIB="$(RANLIB)" AS="$(AS)" LD="$(LD)" NM="$(NM)" CFLAGS="$(CFLAGS)" \
	  "$(SOURCE_DIR)/configure" $(CONFIG_ARGS) > configure.log 2>&1; then
	  tail -80 configure.log >&2
	  exit 1
	fi
	[[ -f config.status ]] || { echo "configure returned success without config.status" >&2; exit 1; }
	printf '%s\n' "glibc=$(GLIBC_COMMIT) cc=$(EXPECTED_CC_SHA) cflags=$(CFLAGS)" > .configured
	echo "private build configured"

build: configure
	[[ ! -L "$(BUILD_DIR)/.built" ]] || { echo "build marker may not be a symlink" >&2; exit 1; }
	if [[ -f "$(BUILD_DIR)/.built" ]]; then
	  grep -Fxq "glibc=$(GLIBC_COMMIT) cc=$(EXPECTED_CC_SHA) host_make=$(EXPECTED_HOST_MAKE_SHA)" "$(BUILD_DIR)/.built" || { echo "build marker mismatch" >&2; exit 1; }
	  for artifact in elf/ld.so libc.so dlfcn/libdl.so nptl/libpthread.so; do
	    [[ -f "$(BUILD_DIR)/$$artifact" && ! -L "$(BUILD_DIR)/$$artifact" ]] || { echo "required build artifact missing or symlinked: $$artifact" >&2; exit 1; }
	  done
	  echo "private glibc build already completed"
	  exit 0
	fi
	[[ ! -e "$(BUILD_DIR)/build.log" ]] || { echo "unmarked build log exists; refusing overwrite" >&2; exit 1; }
	if ! "$(EXPECTED_HOST_MAKE)" -j2 -C "$(BUILD_DIR)" all > "$(BUILD_DIR)/build.log" 2>&1; then
	  tail -100 "$(BUILD_DIR)/build.log" >&2
	  exit 1
	fi
	printf '%s\n' "glibc=$(GLIBC_COMMIT) cc=$(EXPECTED_CC_SHA) host_make=$(EXPECTED_HOST_MAKE_SHA)" > "$(BUILD_DIR)/.built"
	echo "private glibc build completed"

stage: build
	[[ ! -L "$(INSTALL_ROOT)" && ! -L "$(INSTALL_ROOT)/.staged" && ! -L "$(INSTALL_ROOT)/lib" ]] || { echo "staged tree or marker may not be a symlink" >&2; exit 1; }
	if [[ -f "$(INSTALL_ROOT)/.staged" ]]; then
	  grep -Fxq "glibc=$(GLIBC_COMMIT) cc=$(EXPECTED_CC_SHA) host_make=$(EXPECTED_HOST_MAKE_SHA)" "$(INSTALL_ROOT)/.staged" || { echo "stage marker mismatch" >&2; exit 1; }
	  for artifact in ld-2.20.so libc-2.20.so libdl-2.20.so libpthread-2.20.so; do
	    [[ -f "$(INSTALL_ROOT)/lib/$$artifact" && ! -L "$(INSTALL_ROOT)/lib/$$artifact" ]] || { echo "required staged artifact missing or symlinked: $$artifact" >&2; exit 1; }
	  done
	  echo "private install_root already staged"
	  exit 0
	fi
	[[ ! -e "$(INSTALL_ROOT)" && ! -L "$(INSTALL_ROOT)" ]] || { echo "install_root exists without recipe-owned stage marker; refusing overwrite" >&2; exit 1; }
	if ! "$(EXPECTED_HOST_MAKE)" -j2 -C "$(BUILD_DIR)" install_root="$(INSTALL_ROOT)" install > "$(BUILD_DIR)/stage.log" 2>&1; then
	  tail -100 "$(BUILD_DIR)/stage.log" >&2
	  exit 1
	fi
	printf '%s\n' "glibc=$(GLIBC_COMMIT) cc=$(EXPECTED_CC_SHA) host_make=$(EXPECTED_HOST_MAKE_SHA)" > "$(INSTALL_ROOT)/.staged"
	echo "private install_root staged"
