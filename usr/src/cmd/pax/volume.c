/*
 * CDDL HEADER START
 *
 * The contents of this file are subject to the terms of the
 * Common Development and Distribution License (the "License").
 * You may not use this file except in compliance with the License.
 *
 * You can obtain a copy of the license at usr/src/OPENSOLARIS.LICENSE
 * or http://www.opensolaris.org/os/licensing.
 * See the License for the specific language governing permissions
 * and limitations under the License.
 *
 * When distributing Covered Code, include this CDDL HEADER in each
 * file and include the License file at usr/src/OPENSOLARIS.LICENSE.
 * If applicable, add the following below this CDDL HEADER, with the
 * fields enclosed by brackets "[]" replaced with your own identifying
 * information: Portions Copyright [yyyy] [name of copyright owner]
 *
 * CDDL HEADER END
 */

/*
 * Copyright (c) 2026 Luca De Pandis <git.69kft@slmail.me>
 */

#include <sys/types.h>
#include <sys/stat.h>

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "pax.h"

static const char *archive_path;
static int input_fd = -1;
static bool volume_device;
static unsigned int volume_number = 1;
static off_t volume_offset;
static unsigned char prefix[PAX_VOLUME_RECORD];
static size_t prefix_length;
static size_t prefix_used;
static size_t block_size;
static size_t output_used;
static unsigned char *output;

void
pax_volume_blocksize(size_t size)
{
	block_size = size;
}

bool
pax_volume_active(void)
{
	return (volume_device);
}

unsigned int
pax_volume_number(void)
{
	return (volume_number);
}

void
pax_volume_start(int fd, const char *path)
{
	struct stat st;

	archive_path = path;
	volume_device = fstat(fd, &st) == 0 && S_ISCHR(st.st_mode) &&
	    !isatty(fd);
}

/*
 * Reading a few bytes and seeking back works for regular files. Tape
 * devices require a full record read and usually cannot seek.
 */
const unsigned char *
pax_volume_probe(int fd, const char *path, size_t *length)
{
	ssize_t n;

	pax_volume_start(fd, path);
	if (!volume_device)
		return (NULL);
	do {
		n = read(fd, prefix, sizeof (prefix));
	} while (n < 0 && errno == EINTR);
	if (n < 0)
		err(1, "%s", path);
	input_fd = fd;
	*length = prefix_length = n;
	return (prefix);
}

int
pax_volume_take_input(void)
{
	int fd = input_fd;

	input_fd = -1;
	if (fd == STDIN_FILENO && (fd = dup(fd)) < 0)
		err(1, "dup");
	return (fd);
}

static void
next_volume(int fd, int mode, size_t pending)
{
	static FILE *tty;
	static char *medium_path;
	char *line = NULL;
	size_t capacity = 0;
	ssize_t n;

	if (tty == NULL && (tty = fopen("/dev/tty", "r")) == NULL)
		err(1, "/dev/tty");
	if (close(fd) < 0)
		err(1, "%s", archive_path);
	volume_number++;

	for (;;) {
		const char *path;
		off_t offset;
		int next;

		(void) fprintf(stderr, "pax: Ready for volume %u\n",
		    volume_number);
		(void) fprintf(stderr, "pax: Type \"go\" when ready to proceed "
		    "(or \"quit\" to abort): \a");
		if ((n = getline(&line, &capacity, tty)) < 0)
			errx(1, "cannot read /dev/tty");
		if (n > 0 && line[n - 1] == '\n')
			line[--n] = '\0';
		if (strcmp(line, "quit") == 0 || strcmp(line, "q") == 0)
			errx(1, "archive stopped at volume %u", volume_number);

		path = archive_path;
		if (n != 0 && strcmp(line, "go") != 0)
			path = line;
		if (path == NULL || strcmp(path, "-") == 0) {
			warnx("enter the pathname of the next volume");
			continue;
		}

		if ((next = open(path, mode)) < 0) {
			warn("%s", path);
			continue;
		}
		if (next != fd) {
			if (dup2(next, fd) < 0)
				err(1, "dup2");
			(void) close(next);
		}
		if (path == line) {
			free(medium_path);
			archive_path = medium_path = line;
			line = NULL;
		}
		offset = volume_offset + pending;
		(void) fprintf(stderr, "pax: [offset %lldk+%lld]: Continuing\n",
		    (long long)(offset / 1024), (long long)(offset % 1024));
		free(line);
		return;
	}
}

ssize_t
pax_volume_read(int fd, void *buf, size_t count)
{
	ssize_t n;

	if (!volume_device || count == 0)
		return (read(fd, buf, count));

	while (prefix_used == prefix_length) {
		n = read(fd, prefix, sizeof (prefix));
		if (n > 0) {
			prefix_used = 0;
			prefix_length = n;
			break;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && errno != ENOSPC && errno != EIO)
			return (n);
		next_volume(fd, O_RDONLY, 0);
	}
	if (count > prefix_length - prefix_used)
		count = prefix_length - prefix_used;
	(void) memcpy(buf, prefix + prefix_used, count);
	prefix_used += count;
	volume_offset += count;
	return (count);
}

static ssize_t
write_record(int fd, const void *buf, size_t count)
{
	const char *data = buf;
	size_t left = count;

	while (left != 0) {
		ssize_t n = write(fd, data, left);

		if (n > 0) {
			volume_offset += n;
			data += n;
			left -= n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (volume_device && (n == 0 || errno == ENOSPC)) {
			next_volume(fd, O_WRONLY, left);
			continue;
		}
		if (n == 0)
			errno = EIO;
		return (-1);
	}
	return (count);
}

ssize_t
pax_volume_write(int fd, const void *buf, size_t count)
{
	const unsigned char *data = buf;
	size_t left = count;

	if (block_size == 0)
		return (write_record(fd, buf, count));
	if (output == NULL && (output = malloc(block_size)) == NULL)
		err(1, "archive buffer");
	while (left != 0) {
		size_t n = block_size - output_used;

		if (n > left)
			n = left;
		(void) memcpy(output + output_used, data, n);
		output_used += n;
		data += n;
		left -= n;
		if (output_used == block_size) {
			if (write_record(fd, output, block_size) < 0)
				return (-1);
			output_used = 0;
		}
	}
	return (count);
}

void
pax_volume_finish(int fd)
{
	if (output_used == 0)
		return;
	(void) memset(output + output_used, 0, block_size - output_used);
	if (write_record(fd, output, block_size) < 0)
		err(1, "%s", archive_path);
	output_used = 0;
}
