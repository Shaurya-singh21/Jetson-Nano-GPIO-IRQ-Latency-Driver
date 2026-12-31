CC ?= gcc
CFLAGS ?= -Wall -Wextra -O2

all: gil_reader

gil_reader: gil_reader.c ../driver/gpio_irq_lat.h
	$(CC) $(CFLAGS) -o $@ gil_reader.c

clean:
	rm -f gil_reader
