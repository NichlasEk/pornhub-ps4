# Pornhub PS4 - Dual-target Makefile (Linux desktop + PS4 PacBrew OpenOrbis PKG)

TITLE       := Pornhub PS4
VERSION     := 01.11
TITLE_ID    := PHUB00002
CONTENT_ID  := IV0001-PHUB00002_00-PHUB000020100000

SRCS        := $(wildcard src/*.cpp)

# ---- Linux target ----
LINUX_DIR   := build/linux
LINUX_BIN   := $(LINUX_DIR)/pornhub_ps4
LINUX_OBJS  := $(patsubst src/%.cpp,$(LINUX_DIR)/%.o,$(SRCS))
LINUX_CXX   := g++
LINUX_PKGS  := sdl2 SDL2_image SDL2_ttf libcurl libavformat libavcodec libswscale libswresample libavutil
LINUX_CFLAGS:= -std=c++17 -O3 -Wall -Wextra -Wno-unused-parameter $(shell pkg-config --cflags $(LINUX_PKGS))
LINUX_LIBS  := $(shell pkg-config --libs $(LINUX_PKGS)) -lpthread

# ---- PS4 PacBrew OpenOrbis target ----
OPENORBIS   ?= /opt/pacbrew/ps4/openorbis
PS4_DIR     := build/ps4
PS4_OBJS    := $(patsubst src/%.cpp,$(PS4_DIR)/%.o,$(SRCS))
PS4_CXX     := $(OPENORBIS)/bin/clang++
PS4_LD      := $(OPENORBIS)/bin/ld.lld
PS4_PKGCFG  := PKG_CONFIG_PATH=$(OPENORBIS)/usr/lib/pkgconfig $(OPENORBIS)/usr/bin/openorbis-pkg-config

PS4_CFLAGS  := --target=x86_64-pc-freebsd12-elf -std=c++17 -O3 -fPIC -funwind-tables -c \
               -D__PS4__ -D__OPENORBIS__ -D__ORBIS__ -DPS4 -D__BSD_VISIBLE -D_BSD_SOURCE \
               -isysroot $(OPENORBIS) -isystem $(OPENORBIS)/include -isystem $(OPENORBIS)/include/c++/v1 \
               -I$(OPENORBIS)/usr/include -I$(OPENORBIS)/usr/include/SDL2 \
               -Wall -Wextra -Wno-unused-parameter

PS4_LIBS    := -L$(OPENORBIS)/lib -L$(OPENORBIS)/usr/lib \
               -lSDL2_image -ljpeg -lwebp -lpng16 \
               -lSDL2_ttf -lfreetype \
               -lSDL2 -lsamplerate \
               -lavformat -lavcodec -lswscale -lswresample -lavutil -lbz2 -lz \
               -lcurl -lmbedtls -lmbedx509 -lmbedcrypto \
               -lSceSystemService -lSceSysUtil -lSceSysmodule -lSceUserService \
               -lSceVideoOut -lSceAudioOut -lScePad -lSceNet -lSceNetCtl -lScePigletv2VSH \
               -lc++ -lpthread -lm -lc -lclang_rt.builtins-x86_64 -lkernel -lSceLibcInternal

PS4_LDFLAGS := -m elf_x86_64 -pie --script $(OPENORBIS)/link.x --eh-frame-hdr \
               $(OPENORBIS)/lib/crt1.o $(PS4_LIBS)

ASSETS      := $(wildcard assets/fonts/*)
LIBMODULES  := $(wildcard sce_module/*)
PKG_FILE    := $(CONTENT_ID).pkg

export OO_PS4_TOOLCHAIN := $(OPENORBIS)
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT := 1

.PHONY: all linux ps4 deploy run clean clean-linux clean-ps4

all: linux ps4

PS4_IP      ?= 192.168.1.100

deploy: ps4
	python3 scripts/deploy_ps4.py $(PS4_IP) $(PKG_FILE)

# ==================== LINUX ====================
linux: $(LINUX_BIN)

$(LINUX_DIR):
	@mkdir -p $(LINUX_DIR)

$(LINUX_DIR)/%.o: src/%.cpp | $(LINUX_DIR)
	$(LINUX_CXX) $(LINUX_CFLAGS) -c $< -o $@

$(LINUX_BIN): $(LINUX_OBJS)
	$(LINUX_CXX) $^ -o $@ $(LINUX_LIBS)
	@echo "Built Linux binary: $(LINUX_BIN)"

run: linux
	./$(LINUX_BIN)

# ==================== PS4 ====================
ps4: $(PKG_FILE)

$(PS4_DIR):
	@mkdir -p $(PS4_DIR)

$(PS4_DIR)/%.o: src/%.cpp | $(PS4_DIR)
	$(PS4_CXX) $(PS4_CFLAGS) $< -o $@

$(PS4_DIR)/pornhub_ps4.elf: $(PS4_OBJS)
	$(PS4_LD) $(PS4_OBJS) -o $@ $(PS4_LDFLAGS)

AUTHINFO    := "000000000000000000000000001C004000FF000000000080000000000000000000000000000000000000008000400040000000000000008000000000000000080040FFFF000000F000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"

eboot.bin: $(PS4_DIR)/pornhub_ps4.elf
	$(OPENORBIS)/bin/llvm-strip --strip-debug $<
	$(OPENORBIS)/bin/create-fself -in=$< -out=$(PS4_DIR)/pornhub_ps4.oelf --eboot "$@" --paid 0x3800000000000035 --authinfo $(AUTHINFO)

sce_sys/param.sfo: Makefile
	$(OPENORBIS)/bin/linux/PkgTool.Core sfo_new $@
	$(OPENORBIS)/bin/linux/PkgTool.Core sfo_setentry $@ APP_TYPE --type Integer --maxsize 4 --value 1
	$(OPENORBIS)/bin/linux/PkgTool.Core sfo_setentry $@ APP_VER --type Utf8 --maxsize 8 --value '$(VERSION)'
	$(OPENORBIS)/bin/linux/PkgTool.Core sfo_setentry $@ ATTRIBUTE --type Integer --maxsize 4 --value 16384
	$(OPENORBIS)/bin/linux/PkgTool.Core sfo_setentry $@ CATEGORY --type Utf8 --maxsize 4 --value 'gde'
	$(OPENORBIS)/bin/linux/PkgTool.Core sfo_setentry $@ FORMAT --type Utf8 --maxsize 4 --value 'obs'
	$(OPENORBIS)/bin/linux/PkgTool.Core sfo_setentry $@ CONTENT_ID --type Utf8 --maxsize 48 --value '$(CONTENT_ID)'
	$(OPENORBIS)/bin/linux/PkgTool.Core sfo_setentry $@ DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
	$(OPENORBIS)/bin/linux/PkgTool.Core sfo_setentry $@ SYSTEM_VER --type Integer --maxsize 4 --value 1020
	$(OPENORBIS)/bin/linux/PkgTool.Core sfo_setentry $@ TITLE --type Utf8 --maxsize 128 --value '$(TITLE)'
	$(OPENORBIS)/bin/linux/PkgTool.Core sfo_setentry $@ TITLE_ID --type Utf8 --maxsize 12 --value '$(TITLE_ID)'
	$(OPENORBIS)/bin/linux/PkgTool.Core sfo_setentry $@ VERSION --type Utf8 --maxsize 8 --value '$(VERSION)'

pkg.gp4: eboot.bin sce_sys/about/right.sprx sce_sys/param.sfo sce_sys/icon0.png $(LIBMODULES) $(ASSETS)
	$(OPENORBIS)/bin/create-gp4 -out $@ --content-id=$(CONTENT_ID) --files "$^"

$(PKG_FILE): pkg.gp4
	$(OPENORBIS)/bin/linux/PkgTool.Core pkg_build $< .
	@echo "Built PS4 PKG: $(PKG_FILE)"

clean-linux:
	rm -rf $(LINUX_DIR)

clean-ps4:
	rm -rf $(PS4_DIR) eboot.bin pkg.gp4 sce_sys/param.sfo $(PKG_FILE)

clean: clean-linux clean-ps4
