# Builds the outstation, breakerd and viewd for QNX 8.0 with qcc.
# Run scripts/build-qnx.sh first: it builds lib60870 and Mbed TLS for QNX.
QNX_ARCH ?= x86_64
MBEDTLS ?= 2
L := third_party/lib60870-2.4.1/lib60870-C
ifeq ($(MBEDTLS),2)
LIB := $(L)/build-qnx-$(QNX_ARCH)-mbedtls2/liblib60870.a
else
LIB := $(L)/build-qnx-$(QNX_ARCH)/liblib60870.a
endif
OUT := out/qnx-$(QNX_ARCH)
CC := qcc -Vgcc_nto$(QNX_ARCH)
CFLAGS := -O2 -g -Wall -Wextra -std=gnu11
INC := -I$(L)/src/inc/api -I$(L)/src/hal/inc -I$(L)/src/tls

all: $(OUT)/outstation $(OUT)/breakerd $(OUT)/viewd

$(OUT):
	mkdir -p $@

$(OUT)/outstation: outstation/outstation.c $(LIB) | $(OUT)
	$(CC) $(CFLAGS) $(INC) -o $@ $< $(LIB) -lsocket -lm

$(OUT)/breakerd: breakerd/breakerd.c | $(OUT)
	$(CC) $(CFLAGS) -o $@ $<

$(OUT)/viewd: viewd/viewd.c | $(OUT)
	$(CC) $(CFLAGS) -o $@ $< -lsocket

clean:
	rm -rf out

.PHONY: all clean
