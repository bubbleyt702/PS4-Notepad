# PS4 Notepad - OpenOrbis build
TITLE       := PS4 Notepad
VERSION     := 0.1
TITLE_ID    := NTPD00001
CONTENT_ID  := IV0000-NTPD00001_00-PS4NOTEPAD000000

TOOLCHAIN   := $(OO_PS4_TOOLCHAIN)

# PkgTool.Core is a .NET app; invariant mode avoids an ICU runtime dependency.
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT := 1
PROJDIR     := $(shell basename $(CURDIR))
INTDIR      := build
CDIR        := linux

LIBS        := -lc -lkernel -lc++ -lSceUserService -lSceVideoOut -lSceAudioOut -lScePad -lSceSysmodule -lSceFreeType -lSDL2
CXXFLAGS    := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -c -isysroot $(TOOLCHAIN) -isystem $(TOOLCHAIN)/include -isystem $(TOOLCHAIN)/include/c++/v1
LDFLAGS     := -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x --eh-frame-hdr -L$(TOOLCHAIN)/lib $(LIBS) $(TOOLCHAIN)/lib/crt1.o

ifeq ($(shell uname -s),Darwin)
CCX := /usr/local/opt/llvm/bin/clang++
LD  := /usr/local/opt/llvm/bin/ld.lld
CDIR := macos
else
CCX := clang++
LD  := ld.lld
endif

SOURCES := $(wildcard src/*.cpp)
OBJECTS := $(patsubst src/%.cpp,$(INTDIR)/%.o,$(SOURCES))
ASSETS  := $(shell find assets -type f 2>/dev/null)
MODULES := $(wildcard sce_module/*)

.PHONY: all clean prepare-assets
all: $(CONTENT_ID).pkg

prepare-assets:
	@test -n "$(TOOLCHAIN)" || (echo "OO_PS4_TOOLCHAIN is not set"; exit 1)
	@mkdir -p assets/fonts sce_sys/about sce_module
	@test -f assets/fonts/VeraMono.ttf || cp "$(TOOLCHAIN)/samples/SDL2/assets/fonts/VeraMono.ttf" assets/fonts/
	@test -f sce_sys/icon0.png || cp "$(TOOLCHAIN)/samples/SDL2/sce_sys/icon0.png" sce_sys/
	@test -f sce_sys/about/right.sprx || cp "$(TOOLCHAIN)/samples/SDL2/sce_sys/about/right.sprx" sce_sys/about/
	@test -f sce_module/libc.prx || cp "$(TOOLCHAIN)/samples/SDL2/sce_module/libc.prx" sce_module/
	@test -f sce_module/libSceFios2.prx || cp "$(TOOLCHAIN)/samples/SDL2/sce_module/libSceFios2.prx" sce_module/

$(INTDIR):
	mkdir -p $(INTDIR)

$(INTDIR)/%.o: src/%.cpp | $(INTDIR)
	$(CCX) $(CXXFLAGS) -o $@ $<

eboot.bin: $(OBJECTS)
	$(LD) $(INTDIR)/*.o -o $(INTDIR)/$(PROJDIR).elf $(LDFLAGS)
	$(TOOLCHAIN)/bin/$(CDIR)/create-fself -in=$(INTDIR)/$(PROJDIR).elf -out=$(INTDIR)/$(PROJDIR).oelf --eboot "eboot.bin" --paid 0x3800000000000011

sce_sys/param.sfo: Makefile
	@mkdir -p sce_sys
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_new $@
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ APP_TYPE --type Integer --maxsize 4 --value 1
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ APP_VER --type Utf8 --maxsize 8 --value '$(VERSION)'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ ATTRIBUTE --type Integer --maxsize 4 --value 0
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ CATEGORY --type Utf8 --maxsize 4 --value 'gd'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ CONTENT_ID --type Utf8 --maxsize 48 --value '$(CONTENT_ID)'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ SYSTEM_VER --type Integer --maxsize 4 --value 0
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ TITLE --type Utf8 --maxsize 128 --value '$(TITLE)'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ TITLE_ID --type Utf8 --maxsize 12 --value '$(TITLE_ID)'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ VERSION --type Utf8 --maxsize 8 --value '$(VERSION)'

sce_sys/icon0.png sce_sys/about/right.sprx:
	$(MAKE) prepare-assets

$(CONTENT_ID).pkg: prepare-assets eboot.bin sce_sys/param.sfo sce_sys/icon0.png sce_sys/about/right.sprx
	$(TOOLCHAIN)/bin/$(CDIR)/create-gp4 -out pkg.gp4 --content-id=$(CONTENT_ID) --files "eboot.bin sce_sys/param.sfo sce_sys/icon0.png sce_sys/about/right.sprx sce_module/libc.prx sce_module/libSceFios2.prx assets/fonts/VeraMono.ttf assets/fonts/VeraMono-LICENSE.txt"
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core pkg_build pkg.gp4 .

clean:
	rm -rf $(INTDIR) eboot.bin pkg.gp4 $(CONTENT_ID).pkg sce_sys/param.sfo
