CC := $(CROSS_COMPILE)gcc

CFLAGS ?= -Wall -Wextra -Werror -std=c11 -pthread
LDFLAGS ?= -pthread
USE_AESD_CHAR_DEVICE ?= 1

TARGET := aesdsocket
SOURCE := aesdsocket.c

.PHONY: all default clean FORCE

default: all

all: $(TARGET)

$(TARGET): $(SOURCE) Makefile FORCE
	$(CC) $(CPPFLAGS) -DUSE_AESD_CHAR_DEVICE=$(USE_AESD_CHAR_DEVICE) $(CFLAGS) $(LDFLAGS) -o $@ $(SOURCE)

FORCE:

clean:
	$(RM) $(TARGET)
