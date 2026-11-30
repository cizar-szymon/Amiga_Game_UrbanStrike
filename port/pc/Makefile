# Faza 2.1 – PC mini-emulator wzorcowy (Musashi + nasza warstwa md/).
# Buduje jeden exe: build/urbanstrike_pc.exe
#
# Toolchain: MSYS2 UCRT64 (gcc, make). Uruchamiaj z UCRT64 shell albo
# `make PATH="/c/msys64/ucrt64/bin:$PATH"`.

CC        := gcc
CFLAGS    := -O2 -std=c99 -Wall -Wextra -Wno-unused-parameter \
             -Ithird_party/Musashi -Ibuild/musashi_gen
LDFLAGS   :=
LDLIBS    := -lm

MUSASHI_DIR  := third_party/Musashi
MUSASHI_GEN  := build/musashi_gen
MUSASHI_OBJS := $(MUSASHI_GEN)/m68kops.o \
                $(MUSASHI_GEN)/m68kcpu.o \
                $(MUSASHI_GEN)/m68kdasm.o

PORT_OBJS    := build/main.o

BUILD_DIR    := build
TARGET       := $(BUILD_DIR)/urbanstrike_pc.exe

.PHONY: all clean run

all: $(TARGET)

$(TARGET): $(MUSASHI_OBJS) $(PORT_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# Generator Musashi: najpierw m68kmake, potem uruchomić go, żeby wyprodukował
# m68kops.c/h z m68k_in.c. m68kmake szuka m68k_in.c w swoim CWD, więc kopiujemy
# tam potrzebne pliki.
$(MUSASHI_GEN)/m68kops.c $(MUSASHI_GEN)/m68kops.h: $(MUSASHI_DIR)/m68kmake.c \
                                                    $(MUSASHI_DIR)/m68k_in.c \
                                                    $(MUSASHI_DIR)/m68kconf.h
	@mkdir -p $(MUSASHI_GEN)
	$(CC) -O2 -o $(MUSASHI_GEN)/m68kmake.exe $(MUSASHI_DIR)/m68kmake.c
	cp $(MUSASHI_DIR)/m68k_in.c  $(MUSASHI_GEN)/
	cp $(MUSASHI_DIR)/m68kconf.h $(MUSASHI_GEN)/
	cd $(MUSASHI_GEN) && ./m68kmake.exe

$(MUSASHI_GEN)/m68kops.o: $(MUSASHI_GEN)/m68kops.c $(MUSASHI_GEN)/m68kops.h
	$(CC) $(CFLAGS) -I$(MUSASHI_DIR) -c -o $@ $<

$(MUSASHI_GEN)/m68kcpu.o: $(MUSASHI_DIR)/m68kcpu.c $(MUSASHI_GEN)/m68kops.h
	$(CC) $(CFLAGS) -I$(MUSASHI_DIR) -c -o $@ $<

$(MUSASHI_GEN)/m68kdasm.o: $(MUSASHI_DIR)/m68kdasm.c
	$(CC) $(CFLAGS) -I$(MUSASHI_DIR) -c -o $@ $<

build/main.o: main.c $(MUSASHI_GEN)/m68kops.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -rf $(BUILD_DIR)

run: $(TARGET)
	$(TARGET) ../../private/rom/urbanstrike.md 10000
