# Need for Speed III: Hot Pursuit para Dreamcast. Use tools/build.sh.
TARGET = nfs3.elf
RT  = core io bios gte pgxp gpu cdrom sio card cardfs mdec aica main pvr strdec movie dcsys dc_crash dc_menu plat_dc
GEN = $(basename $(notdir $(wildcard generated/*.c)))
OBJS = $(RT:%=build/%.o) $(GEN:%=build/g_%.o)
KOS_CFLAGS += -Isrc -Igenerated -fno-strict-aliasing -fwrapv $(EXTRA)
GENOPT ?= -O2
all: $(TARGET)
PVR_FLAGS ?= -DDC_PVR_ORDERED
build/pvr.o: KOS_CFLAGS += $(PVR_FLAGS)
build/%.o: src/%.c $(wildcard src/*.h)
	@mkdir -p build
	kos-cc $(filter-out -O2,$(KOS_CFLAGS)) -O2 -w -c $< -o $@
build/%.o: src/%.cpp
	@mkdir -p build
	kos-c++ $(filter-out -O2,$(KOS_CFLAGS)) -O2 -w -fno-exceptions -fno-rtti -c $< -o $@
build/g_%.o: generated/%.c src/nfs3rt.h src/gte_fast.h
	@mkdir -p build
	kos-cc $(filter-out -O2,$(KOS_CFLAGS)) $(GENOPT) -w -DNFS3_NO_TRACE -DNFS3_GTE_OUTLINE -c $< -o $@
$(TARGET): $(OBJS)
	kos-cc -o $@ $(OBJS) -lm
