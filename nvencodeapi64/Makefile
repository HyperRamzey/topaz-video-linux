# Builds the nvEncodeAPI64 fakedll pair (a 1.5 KB PE placeholder plus the real
# winelib ELF DLL) against an existing Wine tree.
#
# The ELF part is coupled to the Wine build that will load it, so always build
# it with the same tree that launches the application.
#
#   make WINE=/path/to/wine-build/wine-master
#   sudo make install WINE=... PREFIX=/opt/wine-topaz
#
# WINE must point at a configured build tree (tools/winegcc, tools/winebuild).

WINE ?=
OUT  ?= out
DESTDIR ?=
PREFIX ?= /opt/wine-topaz

ifeq ($(WINE),)
$(error set WINE to a configured Wine build tree, e.g. make WINE=$$HOME/work/wine-build/wine-master)
endif
ifeq ($(wildcard $(WINE)/tools/winegcc/winegcc),)
$(error WINE=$(WINE) is not a configured Wine build tree: $(WINE)/tools/winegcc/winegcc is missing)
endif

WINEGCC   = $(WINE)/tools/winegcc/winegcc
WINEBUILD = $(WINE)/tools/winebuild/winebuild

# -mwindows matters: without it winegcc links a console module whose export
# table cannot be resolved by GetProcAddress at run time.
WINEGCC_FLAGS = -m64 -mwindows --no-gnu-unique -D__WINESRC__ -shared
SOURCES = nvencodeapi.c nvencodeapi.spec
HEADERS = include/config.h include/cuda.h include/nvencodeapi.h

all: $(OUT)/x86_64-windows/nvencodeapi64.dll $(OUT)/x86_64-unix/nvencodeapi64.dll.so

$(OUT)/x86_64-unix/nvencodeapi64.dll.so: $(SOURCES) $(HEADERS)
	@mkdir -p $(dir $@)
	$(WINEGCC) --winebuild $(WINEBUILD) $(WINEGCC_FLAGS) -o $@ \
		$(SOURCES) -Iinclude -ldl

$(OUT)/x86_64-windows/nvencodeapi64.dll: $(OUT)/x86_64-unix/nvencodeapi64.dll.so
	@mkdir -p $(dir $@)
	$(WINEBUILD) --dll --fake-module -m64 -o $@ nvencodeapi.spec

install: all
	install -D -m644 $(OUT)/x86_64-windows/nvencodeapi64.dll \
		$(DESTDIR)$(PREFIX)/lib/wine/x86_64-windows/nvencodeapi64.dll
	install -D -m755 $(OUT)/x86_64-unix/nvencodeapi64.dll.so \
		$(DESTDIR)$(PREFIX)/lib/wine/x86_64-unix/nvencodeapi64.dll.so

clean:
	rm -rf $(OUT)

.PHONY: all install clean
