CC      = gcc
CFLAGS  ?= -O2
override CFLAGS += -std=c11 -Wall -Wextra
TARGET  = leasewatch

all: $(TARGET)

# normal build for testing on Linux / WSL.
# The OpenWrt SDK also uses this target, passing its own CC, CFLAGS and LDFLAGS.
$(TARGET): leasewatch.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<

# static build for OpenWrt (x86_64) without the SDK: musl libc, no shared libraries
static: leasewatch.c
	musl-gcc $(CFLAGS) -static -o $(TARGET) $<

clean:
	rm -f $(TARGET)

.PHONY: all static clean
