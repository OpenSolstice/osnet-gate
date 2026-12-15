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

#ifndef _PAX_H
#define	_PAX_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/stat.h>

extern bool pax_keep;
extern bool pax_update;
extern bool pax_preserve_mode;
extern bool pax_preserve_owner;
extern bool pax_reset_atime;
extern bool pax_times;
extern bool pax_linkdata;
extern bool pax_read_atime;
extern bool pax_posix_header;
extern bool pax_has_transforms;
extern bool pax_verbose;

#define	PAX_VOLUME_RECORD	(64 * 1024)
extern bool pax_volume_active(void);
extern void pax_volume_start(int, const char *);
extern const unsigned char *pax_volume_probe(int, const char *, size_t *);
extern int pax_volume_take_input(void);
extern ssize_t pax_volume_read(int, void *, size_t);
extern ssize_t pax_volume_write(int, const void *, size_t);
extern void pax_volume_blocksize(size_t);
extern void pax_volume_finish(int);
extern unsigned int pax_volume_number(void);

extern int pax_tar_main(int, char **);
extern int pax_cpio_main(int, char **);

extern bool pax_next_file(char *, size_t, bool *);
extern bool pax_select(const char *, bool, bool, const struct stat *);
extern bool pax_rename(const char *, char *, size_t, bool);
extern bool pax_skip_existing(const char *, const struct stat *);
extern void pax_report_existing(const char *);
extern bool pax_invalid_name(const char *, char *, size_t, bool);
extern bool pax_delete_keyword(const char *);
extern bool pax_next_keyword(size_t *, bool, const char **, const char **);
extern bool pax_header_name(const char *, bool, unsigned long long, char *,
    size_t);
extern void pax_clear_xheaders(void);
extern void pax_add_xheader(const char *, const char *, bool);
extern const char *pax_get_xheader(const char *);
extern const char *pax_copy_keyword(const char *);
extern struct timespec pax_parse_time(const char *);
typedef struct pax_sparse pax_sparse_t;

extern char *pax_sparse_header(int, off_t);
extern pax_sparse_t *pax_sparse_open(const char *, off_t);
extern int pax_sparse_write(pax_sparse_t *, int, const char *, size_t, off_t);
extern void pax_sparse_close(pax_sparse_t *);

extern void pax_archive_format(const char *);
extern bool pax_list_custom(void);
extern void pax_list_member(const char *, const struct stat *, const char *,
    bool, const char *, bool);
extern bool pax_record_name(const char *, size_t);
extern char *pax_member_name(char *);
extern void pax_record_mtime(const char *, struct timespec);
extern bool pax_newer(const char *, struct timespec);
extern int pax_result(int);

#endif /* _PAX_H */
