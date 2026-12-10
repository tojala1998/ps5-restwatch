PS5_PAYLOAD_SDK ?= /opt/ps5-payload-sdk
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

ELF := restwatch.elf
CFLAGS := -Wall -Werror -O2

all: $(ELF)
$(ELF): src/main.c
	$(CC) $(CFLAGS) -o $@ $^
clean:
	rm -f $(ELF)
