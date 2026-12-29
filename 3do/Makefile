# 3DO build for the LSL5 port. Run from port/: make -f 3do/Makefile
DK      = /home/claude/3do-devkit
BUILD   = build3do
FS      = $(BUILD)/takeme
ISO     = $(BUILD)/lsl5.iso
INC     = -I$(DK)/include/3do -I$(DK)/include/community
CFLAGS  = -O2 -zpno_check_stack -bigend -za1 -zi4 -fpu none -arch 3 -apcs "3/32/nofp/swst/wide/softfp" -DTDO -DRES_BUDGET=640000UL $(EXTRA) $(INC)
LDFLAGS = -match 0x1 -nodebug -noscanlib -nozeropad -remove -aif -reloc -dupok -ro-base 0
LIBDIR  = $(DK)/lib
LIBS    = $(LIBDIR)/3do/graphics.lib $(LIBDIR)/3do/input.lib $(LIBDIR)/3do/filesystem.lib \
          $(LIBDIR)/3do/lib3do.lib $(LIBDIR)/3do/string.lib $(LIBDIR)/3do/swi.lib \
          $(LIBDIR)/3do/operamath.lib $(LIBDIR)/3do/exampleslib.lib $(LIBDIR)/3do/audio.lib \
          $(LIBDIR)/3do/music.lib $(LIBDIR)/3do/cpluslib.lib $(LIBDIR)/community/libc.lib
SRCS    = src/util.c src/res.c src/gfx.c src/vm.c src/kernel.c src/sound.c src/fileio.c src/savegame.c src/avoidpath.c src/memmgr.c src/lzrc.c 3do/plat_3do.c 3do/audio_3do.c
OBJS    = $(SRCS:%.c=$(BUILD)/%.o) $(BUILD)/mem.o
STACK   = 65536

all: $(ISO)

# test disc: make -f 3do/Makefile BUILD=build3do_at EXTRA=-DAUTOTEST AT=script.txt

$(BUILD)/%.o: %.c src/sci.h src/vm.h
	@mkdir -p $(dir $@)
	armcc $(CFLAGS) -c $< -o $@

$(BUILD)/mem.o: 3do/mem.s
	@mkdir -p $(BUILD)
	armasm -bigend -fpu none -arch 3 -apcs "3/32/nofp/swst" 3do/mem.s -o $@

$(BUILD)/LaunchMe: $(OBJS)
	armlink -o $@ $(LDFLAGS) $(LIBDIR)/3do/cstartup.o $(LIBS) $(OBJS)
	modbin --name="LSL5" --time --stack=$(STACK) $@ $@

$(ISO): $(BUILD)/LaunchMe
	rm -rf $(FS) && mkdir -p $(FS)/lsl5data
	cp -r $(DK)/takeme/System $(FS)/
	cp $(DK)/takeme/signatures $(DK)/takeme/rom_tags $(DK)/takeme/AppStartup $(FS)/ 2>/dev/null || true
	cp 3do/BannerScreen $(FS)/BannerScreen
	cp $(BUILD)/LaunchMe $(FS)/LaunchMe
	cp data/* $(FS)/lsl5data/
	if [ -n "$(AT)" ]; then cp $(AT) $(FS)/autotest.txt; fi
	3dt pack $(FS) -o $@

clean:
	rm -rf $(BUILD)
