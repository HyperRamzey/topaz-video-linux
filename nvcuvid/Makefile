# Builds the nvcuvid (NVDEC) fakedll pair (a small PE placeholder plus the real
# winelib ELF DLL) against an existing Wine tree.
#
# The ELF part is coupled to the Wine build that will load it, so always build
# it with the same tree that launches the application.
#
#   make WINE=/path/to/wine-build/wine-master
#   sudo make install WINE=... PREFIX=/opt/wine-topaz
#
# WINE must point at a configured build tree (tools/winegcc, tools/winebuild).
#
# --wine-objdir is required, not cosmetic: it makes winegcc add
# -I$(WINE)/include and skip the host's /usr/include/wine headers. Without it
# the build depends on a system Wine development package (CI has none). winegcc
# appends its -I after our -Iinclude, so include/config.h still wins over
# Wine's own include/config.h, which is what the module expects.
#
# With --wine-objdir winegcc also stops adding Wine's default import
# libraries, so the winelib (ELF) ones are linked explicitly from the build
# tree. A plain `make -C $(WINE)` does not build those; only `make install`
# does, hence the wine-implibs prerequisite. The x86_64-windows archives are
# PE objects and cannot be linked into the ELF DLL.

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

# Wine import libraries needed by this winelib module, relative to $(WINE).
WINE_IMPLIBS = dlls/kernel32/libkernel32.a dlls/ntdll/libntdll.a \
               libs/winecrt0/libwinecrt0.a

# -mwindows matters: without it winegcc links a console module whose export
# table cannot be resolved by GetProcAddress at run time.
WINEGCC_FLAGS = -m64 -mwindows --no-gnu-unique -D__WINESRC__ -shared
SOURCES = nvcuvid.c nvcuvid.spec
HEADERS = include/config.h include/cuda.h include/cuviddec.h include/nvcuvid.h

all: $(OUT)/x86_64-windows/nvcuvid.dll $(OUT)/x86_64-unix/nvcuvid.dll.so

# Not built by a plain `make -C $(WINE)`; `make install` builds them.
wine-implibs:
	$(MAKE) -C "$(WINE)" $(WINE_IMPLIBS)

$(OUT)/x86_64-unix/nvcuvid.dll.so: $(SOURCES) $(HEADERS) wine-implibs
	@mkdir -p $(dir $@)
	$(WINEGCC) --wine-objdir "$(WINE)" --winebuild $(WINEBUILD) \
		$(WINEGCC_FLAGS) -o $@ $(SOURCES) -Iinclude \
		-L"$(WINE)/libs/winecrt0" -lwinecrt0 \
		-L"$(WINE)/dlls/kernel32" -lkernel32 \
		-L"$(WINE)/dlls/ntdll" -lntdll -ldl

$(OUT)/x86_64-windows/nvcuvid.dll: $(OUT)/x86_64-unix/nvcuvid.dll.so
	@mkdir -p $(dir $@)
	$(WINEBUILD) --dll --fake-module -m64 -o $@ nvcuvid.spec

install: all
	install -D -m644 $(OUT)/x86_64-windows/nvcuvid.dll \
		$(DESTDIR)$(PREFIX)/lib/wine/x86_64-windows/nvcuvid.dll
	install -D -m755 $(OUT)/x86_64-unix/nvcuvid.dll.so \
		$(DESTDIR)$(PREFIX)/lib/wine/x86_64-unix/nvcuvid.dll.so

clean:
	rm -rf $(OUT)

.PHONY: all install clean wine-implibs
