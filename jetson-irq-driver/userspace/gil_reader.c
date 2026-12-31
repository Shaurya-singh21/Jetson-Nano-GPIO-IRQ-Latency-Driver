/*
 * gil_reader.c - Userspace client for /dev/gpio_irq_lat
 *
 * Modes:
 *   gil_reader          read() text snapshot
 *   gil_reader reset    ioctl(GIL_RESET)
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "../driver/gpio_irq_lat.h"

#define DEFAULT_DEV "/dev/gpio_irq_lat"

static int do_read_snapshot(int fd)
{
	char buf[512];
	ssize_t n;

	for (;;) {
		n = read(fd, buf, sizeof(buf) - 1);
		if (n < 0) {
			if (errno == EINTR)
				continue; /* retry if a signal hit read */
			perror("read");
			return 1;
		}
		if (n == 0)
			break;
		buf[n] = '\0';
		if (fputs(buf, stdout) == EOF) {
			perror("fputs");
			return 1;
		}
	}

	return 0;
}

static int do_reset(int fd)
{
	if (ioctl(fd, GIL_RESET) < 0) {
		perror("ioctl(GIL_RESET)");
		return 1;
	}
	printf("reset ok\n");
	return 0;
}

int main(int argc, char *argv[])
{
	int fd;
	int rc;

	if (argc > 2) {
		fprintf(stderr, "usage: %s [reset]\n", argv[0]);
		return 1;
	}

	fd = open(DEFAULT_DEV, O_RDWR);
	if (fd < 0) {
		perror(DEFAULT_DEV);
		return 1;
	}

	if (argc == 1) {
		rc = do_read_snapshot(fd);
	} else if (strcmp(argv[1], "reset") == 0) {
		rc = do_reset(fd);
	} else {
		fprintf(stderr, "unknown command: %s\n", argv[1]);
		fprintf(stderr, "usage: %s [reset]\n", argv[0]);
		rc = 1;
	}

	if (close(fd) < 0) {
		perror("close");
		return 1;
	}

	return rc;
}
