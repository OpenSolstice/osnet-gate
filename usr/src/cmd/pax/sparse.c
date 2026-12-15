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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../cpio/cpio.h"
#include "pax.h"

struct pax_sparse {
	holes_info_t *info;
	const holes_list_t *next;
};

/*
 * The Solaris tar extension stores only the data/hole pairs in its extended
 * header. Unlike sparse cpio, the tar data stream retains the hole bytes.
 */
char *
pax_sparse_header(int fd, off_t size)
{
	holes_info_t *info = get_holes_info(fd, size, B_FALSE);
	const holes_list_t *last;
	const char *map, *leading;
	char *value;

	if (info == NULL)
		return (NULL);
	/*
	 * Solaris emits an empty data region at offset zero when the file
	 * starts with a hole.
	 */
	leading = info->holes_list->hl_data == 0 ? "" : " 0 0";
	map = info->holesdata + MIN_HOLES_HDRSIZE;
	last = info->holes_list;
	while (last->hl_next != NULL)
		last = last->hl_next;

	/*
	 * Solaris pax does not extend the output for an empty data region at
	 * EOF. Include the last zero byte in the final data region so that both
	 * readers restore the logical size of a file ending in a hole.
	 */
	if (last->hl_data == size && last->hl_hole == size) {
		char tail[48];
		int length = snprintf(tail, sizeof (tail), "%lld %lld",
		    (long long)size, (long long)size);

		if (asprintf(&value, "%s %.*s%lld %lld", leading,
		    (int)strlen(map) - length, map, (long long)(size - 1),
		    (long long)size) < 0)
			err(1, "asprintf");
	} else if (asprintf(&value, "%s %s", leading, map) < 0) {
		err(1, "asprintf");
	}
	free_holes_info(info);
	return (value);
}

pax_sparse_t *
pax_sparse_open(const char *header, off_t size)
{
	pax_sparse_t *sparse;

	if ((sparse = calloc(1, sizeof (*sparse))) == NULL ||
	    (sparse->info = calloc(1, sizeof (*sparse->info))) == NULL)
		err(1, "calloc");
	sparse->info->orig_size = size;
	if (parse_holesdata(sparse->info, header) != 0) {
		pax_sparse_close(sparse);
		return (NULL);
	}
	sparse->next = sparse->info->holes_list;
	return (sparse);
}

void
pax_sparse_close(pax_sparse_t *sparse)
{
	free_holes_info(sparse->info);
	free(sparse);
}

int
pax_sparse_write(pax_sparse_t *sparse, int fd, const char *buf, size_t count,
    off_t offset)
{
	const holes_list_t *range = sparse->next;
	off_t end = offset + count;

	for (; range != NULL && range->hl_data < end; range = range->hl_next) {
		off_t start = range->hl_data > offset ? range->hl_data : offset;
		off_t limit = range->hl_hole < end ? range->hl_hole : end;

		/* ftruncate will supply the final zero byte. */
		if (start == sparse->info->orig_size - 1 &&
		    range->hl_data == start && start < limit &&
		    buf[start - offset] == '\0')
			continue;
		while (start < limit) {
			ssize_t n = pwrite(fd, buf + (start - offset),
			    limit - start, start);

			if (n < 0 && errno == EINTR)
				continue;
			if (n == 0)
				errno = EIO;
			if (n <= 0)
				return (-1);
			start += n;
		}
		if (range->hl_hole > end)
			break;
	}
	sparse->next = range;
	return (0);
}
