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

/*
 * pax uses the native tar and cpio engines for archive records, including
 * Solaris ACLs, extended attributes and system attributes.  Keep traversal
 * and pax's operand handling here so both engines see the same semantics.
 */

#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <dirent.h>
#include <err.h>
#include <errno.h>
#include <ctype.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <grp.h>
#include <limits.h>
#include <locale.h>
#include <pwd.h>
#include <regex.h>
#include <search.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mkdev.h>
#include <time.h>
#include <unistd.h>

#include "pax.h"

typedef enum { FMT_AUTO, FMT_USTAR, FMT_XUSTAR, FMT_PAX, FMT_CPIO } format_t;

typedef struct {
	char		*pattern;
	char		*directory;
	bool		matched;
	bool		used;
} selection_t;

typedef struct walk {
	struct walk	*parent;
	DIR		*dir;
	struct stat	st;
	char		path[PATH_MAX];
} walk_t;

typedef struct {
	regex_t		pattern;
	char		*replacement;
	bool		global;
	bool		print;
} substitution_t;

bool pax_keep;
bool pax_update;
bool pax_preserve_mode;
bool pax_preserve_owner;
bool pax_reset_atime;
bool pax_times;
bool pax_linkdata;
bool pax_posix_header;
bool pax_has_transforms;
bool pax_verbose;

static bool failed;
static bool complement;
static bool no_descend;
static bool first_match;
static bool one_device;
static bool interactive;
bool pax_read_atime = true;
static bool read_mtime = true;
static bool pax_list;
static bool copy_keywords;
static enum {
	INVALID_BYPASS, INVALID_RENAME, INVALID_UTF8, INVALID_WRITE
} invalid_action;

static char follow;
static char **files;
static bool files_from_stdin;
static selection_t *selections;
static size_t nselections;
static substitution_t *substitutions;
static size_t nsubstitutions;
static char **delete_patterns;
static size_t ndelete_patterns;
static char *list_format;
static char *extended_name;
static char *global_name;

typedef struct {
	char *name;
	char *value;
	bool local;
} keyword_t;

static keyword_t *keywords;
static size_t nkeywords;


static walk_t *walk;
static dev_t root_device;
static pid_t replay_pid;

static void close_input(void);

static void
usage(void)
{
	(void) fprintf(stderr,
	    "usage: pax [-cdnv] [-H|-L] [-f archive] [-o options] "
	    "[-s replstr] [pattern ...]\n"
	    "       pax -r [-cdiknuv@/] [-H|-L] [-f archive] [-o options] "
	    "[-p string] [-s replstr] [pattern ...]\n"
	    "       pax -w [-adituvX@/] [-H|-L] [-b blocksize] [-f archive] "
	    "[-o options] [-s replstr] [-x format] [file ...]\n"
	    "       pax -rw [-diklntuvX@/] [-H|-L] [-o options] "
	    "[-p string] [-s replstr] [file ...] directory\n");
	exit(2);
}

static void *
allocate(size_t count, size_t size)
{
	void *p;

	if ((p = calloc(count, size)) == NULL)
		err(1, "calloc");
	return (p);
}

static char *
save_string(const char *s)
{
	char *copy;

	if ((copy = strdup(s)) == NULL)
		err(1, "strdup");
	return (copy);
}

static void
path_error(const char *path)
{
	warn("%s", path);
	failed = true;
}

static bool
next_source(char *path, size_t size)
{
	static char *line;
	static size_t capacity;
	ssize_t len;

	if (!files_from_stdin) {
		while (*files != NULL) {
			if (strlcpy(path, *files++, size) < size)
				return (true);
			errno = ENAMETOOLONG;
			path_error(files[-1]);
		}
		return (false);
	}

	while ((len = getline(&line, &capacity, stdin)) != -1) {
		if (len > 0 && line[len - 1] == '\n')
			line[--len] = '\0';
		if (len == 0)
			continue;
		if ((size_t)len < size && strlen(line) == (size_t)len) {
			(void) memcpy(path, line, len + 1);
			return (true);
		}
		errno = (size_t)len >= size ? ENAMETOOLONG : EINVAL;
		path_error(line);
	}

	if (ferror(stdin))
		path_error("stdin");
	return (false);
}

bool
pax_next_file(char *path, size_t size, bool *dereference)
{
	for (;;) {
		struct stat st;
		struct dirent *entry;
		bool root = walk == NULL;
		size_t len;

		if (root) {
			if (!next_source(path, size))
				return (false);
		} else {
			errno = 0;
			entry = readdir(walk->dir);
			if (entry == NULL) {
				walk_t *done = walk;

				if (errno != 0)
					path_error(walk->path);
				walk = walk->parent;
				(void) closedir(done->dir);
				if (pax_reset_atime) {
					struct timespec times[2] = {
						done->st.st_atim,
						{ .tv_nsec = UTIME_OMIT }
					};

					if (utimensat(AT_FDCWD, done->path,
					    times, 0) < 0)
						path_error(done->path);
				}
				free(done);
				continue;
			}
			if (strcmp(entry->d_name, ".") == 0 ||
			    strcmp(entry->d_name, "..") == 0)
				continue;
			len = strlen(walk->path);
			if ((size_t)snprintf(path, size, "%s%s%s", walk->path,
			    walk->path[len - 1] == '/' ? "" : "/",
			    entry->d_name) >= size) {
				errno = ENAMETOOLONG;
				path_error(walk->path);
				continue;
			}
		}

		*dereference = follow == 'L' || (follow == 'H' && root);
		if (fstatat(AT_FDCWD, path, &st,
		    *dereference ? 0 : AT_SYMLINK_NOFOLLOW) < 0) {
			path_error(path);
			continue;
		}

		if (root)
			root_device = st.st_dev;
		if (S_ISDIR(st.st_mode) && !no_descend &&
		    (!one_device || root_device == st.st_dev)) {
			walk_t *ancestor;
			DIR *dir;

			for (ancestor = walk; ancestor != NULL;
			    ancestor = ancestor->parent) {
				if (ancestor->st.st_dev == st.st_dev &&
				    ancestor->st.st_ino == st.st_ino)
					errx(1, "%s: directory cycle", path);
			}
			if ((dir = opendir(path)) == NULL) {
				path_error(path);
			} else {
				walk_t *next = allocate(1, sizeof (*next));

				next->parent = walk;
				next->dir = dir;
				next->st = st;
				(void) strlcpy(next->path, path,
				    sizeof (next->path));
				walk = next;
			}
		}
		return (true);
	}
}

bool
pax_skip_existing(const char *path, const struct stat *source)
{
	struct stat st;

	if ((!pax_keep && !pax_update) || lstat(path, &st) < 0)
		return (false);
	if (pax_keep)
		return (true);
	return (st.st_mtim.tv_sec > source->st_mtim.tv_sec ||
	    (st.st_mtim.tv_sec == source->st_mtim.tv_sec &&
	    st.st_mtim.tv_nsec >= source->st_mtim.tv_nsec));
}

void
pax_report_existing(const char *path)
{
	warnx("%s : %s", path, pax_keep ? "exists - will not overwrite" :
	    "Newer file exists");
	failed = true;
}

/*
 * An operand can select a directory and, unless -d is set, its descendants.
 * Attributes and ACL records use the selection of their owning file.
 */
bool
pax_select(const char *path, bool directory, bool ancillary,
    const struct stat *st)
{
	static char last[PATH_MAX];
	static bool last_selected;
	bool matched = nselections == 0;
	bool eligible = pax_list || st == NULL || !pax_skip_existing(path, st);
	char name[PATH_MAX];
	size_t len;

	if (strlcpy(name, path, sizeof (name)) >= sizeof (name))
		return (false);
	len = strlen(name);
	while (len > 1 && name[len - 1] == '/')
		name[--len] = '\0';

	if (ancillary && strcmp(last, name) == 0)
		return (last_selected);

	for (size_t i = 0; i < nselections; i++) {
		selection_t *sel = &selections[i];
		char *slash = NULL;
		bool subtree = false;

		if (sel->directory != NULL &&
		    strncmp(sel->directory, name,
		    strlen(sel->directory)) == 0) {
			matched = true;
			continue;
		}
		if (first_match && sel->used)
			continue;

		if (fnmatch(sel->pattern, name, 0) != 0) {
			if (no_descend)
				continue;
			/*
			 * Archives can omit directory headers. Match implicit
			 * directories, including an absolute archive root.
			 */
			slash = name + len;
			while (slash > name + 1) {
				if (*--slash != '/')
					continue;
				*slash = '\0';
				subtree = fnmatch(sel->pattern, name, 0) == 0;
				*slash = '/';
				if (subtree)
					break;
			}
			if (!subtree && name[0] == '/' &&
			    fnmatch(sel->pattern, "/", 0) == 0)
				subtree = true;
			if (!subtree)
				continue;
		}

		if (!ancillary) {
			sel->matched = true;
			sel->used |= eligible;
			if (eligible && (subtree || directory) && !no_descend) {
				size_t prefix = subtree ?
				    slash - name + 1 : len;

				free(sel->directory);
				sel->directory = allocate(prefix + 2, 1);
				(void) memcpy(sel->directory, name, prefix);
				if (name[prefix - 1] != '/')
					sel->directory[prefix] = '/';
			}
		}
		matched = true;
	}

	if (complement && nselections != 0)
		matched = !matched;
	if (matched && !eligible && !ancillary)
		pax_report_existing(path);
	matched &= eligible;
	if (!ancillary) {
		(void) strlcpy(last, name, sizeof (last));
		last_selected = matched;
	}
	return (matched);
}

typedef struct {
	char *name;
	struct timespec mtime;
} archive_member_t;

static void *archive_members;
static void *renamed_members;

typedef struct {
	char *name;
	char *output;
} renamed_member_t;

static int
compare_names(const void *left, const void *right)
{
	const renamed_member_t *a = left;
	const renamed_member_t *b = right;

	return (strcmp(a->name, b->name));
}

bool
pax_record_name(const char *source, size_t limit)
{
	char path[PATH_MAX];
	renamed_member_t **entry;
	renamed_member_t *member;

	if (!pax_has_transforms)
		return (true);
	if (!pax_rename(source, path, limit, true))
		return (false);
	member = allocate(1, sizeof (*member));
	member->name = save_string(source);
	member->output = save_string(path);
	entry = tsearch(member, &renamed_members, compare_names);
	if (entry == NULL)
		err(1, "tsearch");
	if (*entry != member) {
		free((*entry)->output);
		(*entry)->output = member->output;
		free(member->name);
		free(member);
	}
	return (true);
}

char *
pax_member_name(char *name)
{
	renamed_member_t key = { .name = name };
	renamed_member_t **entry;

	if (name == NULL || !pax_has_transforms)
		return (name);
	entry = tfind(&key, &renamed_members, compare_names);
	return (entry == NULL ? name : (*entry)->output);
}


static int
compare_members(const void *left, const void *right)
{
	const archive_member_t *a = left;
	const archive_member_t *b = right;

	return (strcmp(a->name, b->name));
}

bool
pax_newer(const char *path, struct timespec mtime)
{
	archive_member_t key = { .name = (char *)path };
	archive_member_t **entry;

	entry = tfind(&key, &archive_members, compare_members);
	if (entry == NULL)
		return (true);
	return (mtime.tv_sec > (*entry)->mtime.tv_sec ||
	    (mtime.tv_sec == (*entry)->mtime.tv_sec &&
	    (*entry)->mtime.tv_nsec >= 0 &&
	    mtime.tv_nsec > (*entry)->mtime.tv_nsec));
}

void
pax_record_mtime(const char *path, struct timespec mtime)
{
	archive_member_t *member = allocate(1, sizeof (*member));
	archive_member_t **entry;

	member->name = save_string(path);
	member->mtime = mtime;
	entry = tsearch(member, &archive_members, compare_members);
	if (entry == NULL)
		err(1, "tsearch");
	if (*entry != member) {
		if (pax_newer(path, mtime))
			(*entry)->mtime = mtime;
		free(member->name);
		free(member);
	}
}

int
pax_result(int status)
{
	close_input();
	for (size_t i = 0; i < nselections; i++) {
		if (!selections[i].matched && !complement) {
			warnx("%s: no matching archive member",
			    selections[i].pattern);
			failed = true;
		}
	}
	return (status == 0 && failed ? 1 : status);
}

/*
 * The delimiter may be escaped in either field. Other backslashes are passed
 * to regcomp or to the replacement parser.
 */
static char *
substitution_field(char **cursor, char delimiter)
{
	char *start = *cursor;
	char *end = start;

	for (char *p = start; *p != '\0'; p++) {
		if (*p == delimiter) {
			*end = '\0';
			*cursor = p + 1;
			return (start);
		}
		if (*p == '\\' && p[1] != '\0' && p[1] != delimiter)
			*end++ = *p++;
		else if (*p == '\\' && p[1] == delimiter)
			p++;
		*end++ = *p;
	}
	errx(2, "unterminated substitution");
}

static void
add_substitution(const char *arg)
{
	substitution_t *sub = &substitutions[nsubstitutions++];
	char *cursor = save_string(arg);
	char delimiter = *cursor++;
	char *pattern;
	int error;

	if (delimiter == '\0')
		usage();
	pattern = substitution_field(&cursor, delimiter);
	sub->replacement = substitution_field(&cursor, delimiter);
	if ((error = regcomp(&sub->pattern, pattern, 0)) != 0) {
		char message[256];

		(void) regerror(error, &sub->pattern, message,
		    sizeof (message));
		errx(2, "%s: %s", arg, message);
	}
	for (; *cursor != '\0'; cursor++) {
		switch (*cursor) {
		case 'g':
			sub->global = true;
			break;
		case 'p':
			sub->print = true;
			break;
		default:
			usage();
		}
	}
	pax_has_transforms = true;
}

static bool
append_text(char **out, size_t *left, const char *s, size_t count)
{
	if (count >= *left)
		return (false);
	(void) memcpy(*out, s, count);
	*out += count;
	*left -= count;
	**out = '\0';
	return (true);
}

bool
pax_rename(const char *path, char *name, size_t size, bool prompt)
{
	size_t left = size;
	char *out = name;
	bool changed = false;

	*name = '\0';
	for (size_t i = 0; i < nsubstitutions; i++) {
		substitution_t *sub = &substitutions[i];
		const char *s = path;
		regmatch_t m[10];

		while (regexec(&sub->pattern, s, 10, m,
		    s == path ? 0 : REG_NOTBOL) == 0) {
			changed = true;
			if (!append_text(&out, &left, s, m[0].rm_so))
				goto overflow;
			for (const char *r = sub->replacement;
			    *r != '\0'; r++) {
				int group = -1;

				if (*r == '&')
					group = 0;
				else if (*r == '\\' && r[1] != '\0') {
					r++;
					if (*r >= '1' && *r <= '9')
						group = *r - '0';
				}
				if (group >= 0) {
					if (m[group].rm_so >= 0 &&
					    !append_text(&out, &left,
					    s + m[group].rm_so,
					    m[group].rm_eo - m[group].rm_so))
						goto overflow;
				} else if (!append_text(&out, &left, r, 1)) {
					goto overflow;
				}
			}
			s += m[0].rm_eo;
			if (!sub->global)
				break;
			if (m[0].rm_so == m[0].rm_eo) {
				if (*s == '\0')
					break;
				if (!append_text(&out, &left, s++, 1))
					goto overflow;
			}
		}
		if (!changed)
			continue;
		if (!append_text(&out, &left, s, strlen(s)))
			goto overflow;
		if (sub->print)
			(void) fprintf(stderr, "%s >> %s\n", path, name);
		break;
	}

	if (!changed && strlcpy(name, path, size) >= size)
		goto overflow;
	if (interactive && prompt && *name != '\0') {
		static FILE *tty;
		char *line = NULL;
		size_t capacity = 0;
		ssize_t len;

		if (tty == NULL && (tty = fopen("/dev/tty", "r+")) == NULL)
			err(1, "/dev/tty");
		(void) fprintf(tty, "Rename %s? ", name);
		(void) fflush(tty);
		if ((len = getline(&line, &capacity, tty)) < 0)
			errx(1, "cannot read /dev/tty");
		if (len > 0 && line[len - 1] == '\n')
			line[--len] = '\0';
		if (strcmp(line, ".") != 0 &&
		    strlcpy(name, line, size) >= size) {
			free(line);
			goto overflow;
		}
		free(line);
	}
	return (*name != '\0');

overflow:
	errno = ENAMETOOLONG;
	path_error(path);
	return (false);
}

bool
pax_invalid_name(const char *source, char *name, size_t size, bool pathname)
{
	bool result;
	bool saved_interactive;

	if (invalid_action == INVALID_UTF8)
		return (strlcpy(name, source, size) < size);
	if (pax_list || !pathname || invalid_action == INVALID_BYPASS)
		return (false);
	if (invalid_action == INVALID_RENAME) {
		saved_interactive = interactive;
		interactive = true;
		result = pax_rename(source, name, size, true);
		interactive = saved_interactive;
		return (result);
	}
	if (strlcpy(name, source, size) >= size)
		return (false);
	for (unsigned char *p = (unsigned char *)name; *p != '\0'; p++) {
		if (*p >= 0x80)
			*p = '?';
	}
	return (true);
}

static void
preserve(const char *s)
{
	for (; *s != '\0'; s++) {
		switch (*s) {
		case 'a':
			pax_read_atime = false;
			break;
		case 'e':
			pax_preserve_mode = pax_preserve_owner = true;
			pax_read_atime = read_mtime = true;
			break;
		case 'm':
			read_mtime = false;
			break;
		case 'o':
			pax_preserve_owner = true;
			break;
		case 'p':
			pax_preserve_mode = true;
			break;
		default:
			usage();
		}
	}
}

static void
parse_archive_options(const char *arg)
{
	char *options = save_string(arg);
	char *p = options;

	while (*p != '\0') {
		char *key, *value, *out;

		p += strspn(p, " \t");
		if (*p == '\0')
			break;
		if (strncmp(p, "listopt=", 8) == 0) {
			char *format;

			if (asprintf(&format, "%s%s",
			    list_format == NULL ? "" : list_format, p + 8) < 0)
				err(1, "asprintf");
			free(list_format);
			list_format = format;
			break;
		}
		key = p;
		out = p;
		while (*p != '\0' && *p != ',') {
			if (*p == '\\' && p[1] == ',')
				p++;
			*out++ = *p++;
		}
		if (*p == ',')
			p++;
		*out = '\0';
		value = strchr(key, '=');
		if (value != NULL)
			*value++ = '\0';
		if (strcmp(key, "times") == 0 && value == NULL) {
			pax_times = true;
		} else if (strcmp(key, "linkdata") == 0 && value == NULL) {
			pax_linkdata = true;
		} else if (strcmp(key, "delete") == 0 && value != NULL) {
			char **new_patterns = realloc(delete_patterns,
			    (ndelete_patterns + 1) * sizeof (*delete_patterns));

			if (new_patterns == NULL)
				err(1, "realloc");
			delete_patterns = new_patterns;
			delete_patterns[ndelete_patterns++] =
			    save_string(value);
		} else if (strcmp(key, "exthdr.name") == 0 && value != NULL) {
			free(extended_name);
			extended_name = save_string(value);
		} else if (strcmp(key, "globexthdr.name") == 0 &&
		    value != NULL) {
			free(global_name);
			global_name = save_string(value);
		} else if (strcmp(key, "invalid") == 0 && value != NULL) {
			if (strcmp(value, "bypass") == 0)
				invalid_action = INVALID_BYPASS;
			else if (strcmp(value, "rename") == 0)
				invalid_action = INVALID_RENAME;
			else if (strcmp(value, "UTF-8") == 0)
				invalid_action = INVALID_UTF8;
			else if (strcmp(value, "write") == 0)
				invalid_action = INVALID_WRITE;
			else
				errx(2, "%s: unknown invalid-name action",
				    value);
		} else if (value != NULL) {
			size_t len = strlen(key);
			bool local = len > 0 && key[len - 1] == ':';
			keyword_t *next;

			if (local)
				key[len - 1] = '\0';
			if (*key == '\0' || key[strspn(key,
			    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
			    "abcdefghijklmnopqrstuvwxyz0123456789._-")] != '\0')
				errx(2, "%s: invalid extended header keyword",
				    key);
			next = realloc(keywords,
			    (nkeywords + 1) * sizeof (*next));
			if (next == NULL)
				err(1, "realloc");
			keywords = next;
			keywords[nkeywords++] = (keyword_t) {
				save_string(key), save_string(value), local
			};
		} else {
			errx(2, "-o %s: unsupported archive option", key);
		}
	}
	free(options);
}

bool
pax_delete_keyword(const char *key)
{
	for (size_t i = 0; i < ndelete_patterns; i++) {
		if (fnmatch(delete_patterns[i], key, 0) == 0)
			return (true);
	}
	return (false);
}

bool
pax_next_keyword(size_t *index, bool local, const char **name,
    const char **value)
{
	while (*index < nkeywords) {
		const keyword_t *key = &keywords[(*index)++];

		if (key->local == local && !pax_delete_keyword(key->name)) {
			*name = key->name;
			*value = key->value;
			return (true);
		}
	}
	return (false);
}

const char *
pax_copy_keyword(const char *name)
{
	const keyword_t *global = NULL, *local = NULL;

	if (!copy_keywords || pax_delete_keyword(name))
		return (NULL);
	for (size_t i = 0; i < nkeywords; i++) {
		const keyword_t *key = &keywords[i];

		if (strcmp(key->name, name) != 0)
			continue;
		if (key->local)
			local = key;
		else
			global = key;
	}
	const keyword_t *key = local == NULL ? global : local;

	return (key == NULL || *key->value == '\0' ? NULL : key->value);
}

struct timespec
pax_parse_time(const char *value)
{
	struct timespec time;
	char *fraction;
	long scale = NANOSEC / 10;

	time.tv_sec = strtoll(value, &fraction, 10);
	time.tv_nsec = 0;
	if (*fraction == '.') {
		for (++fraction; scale != 0 && isdigit((uchar_t)*fraction);
		    fraction++, scale /= 10)
			time.tv_nsec += (*fraction - '0') * scale;
	}
	if (value[0] == '-' && time.tv_sec > LLONG_MIN && time.tv_nsec != 0) {
		time.tv_sec--;
		time.tv_nsec = NANOSEC - time.tv_nsec;
	}
	return (time);
}

bool
pax_header_name(const char *path, bool global, unsigned long long number,
    char *buf, size_t size)
{
	const char *format = global ? global_name : extended_name;
	const char *base = strrchr(path, '/');
	char *out = buf;
	size_t left = size;
	char count[32], pid[32];

	if (format == NULL)
		return (false);
	(void) snprintf(count, sizeof (count), "%llu", number);
	(void) snprintf(pid, sizeof (pid), "%ld", (long)getpid());
	for (const char *p = format; *p != '\0'; p++) {
		const char *part = p;
		size_t len = 1;

		if (*p == '%') {
			switch (*++p) {
			case 'd':
				part = base == NULL ? "." : path;
				len = base == NULL ? 1 : (size_t)(base - path);
				break;
			case 'f':
				part = base == NULL ? path : base + 1;
				len = strlen(part);
				break;
			case 'n':
				part = count;
				len = strlen(part);
				break;
			case 'p':
				part = pid;
				len = strlen(part);
				break;
			case '%':
				part = p;
				break;
			default:
				errx(2, "invalid extended header name "
				    "substitution");
			}
		}
		if (!append_text(&out, &left, part, len))
			errx(2, "extended header filename is too long");
	}
	if (out == buf)
		errx(2, "empty extended header filename");
	return (true);
}

static int
list_escape(const char **cursor)
{
	const char *p = *cursor;
	int c = (unsigned char)*p++;

	switch (c) {
	case 'a': c = '\a'; break;
	case 'b': c = '\b'; break;
	case 'f': c = '\f'; break;
	case 'n': c = '\n'; break;
	case 'r': c = '\r'; break;
	case 't': c = '\t'; break;
	case 'v': c = '\v'; break;
	case '\\': break;
	default:
		if (c < '0' || c > '7')
			errx(2, "invalid listopt escape");
		c -= '0';
		for (int i = 1; i < 3 && *p >= '0' && *p <= '7'; i++)
			c = c * 8 + *p++ - '0';
	}
	*cursor = p;
	return (c);
}

typedef struct xheader {
	struct xheader *next;
	char *name;
	char *value;
} xheader_t;

static xheader_t *global_xheaders;
static xheader_t *member_xheaders;

void
pax_clear_xheaders(void)
{
	xheader_t *record;

	while ((record = member_xheaders) != NULL) {
		member_xheaders = record->next;
		free(record->name);
		free(record->value);
		free(record);
	}
}

void
pax_add_xheader(const char *name, const char *value, bool global)
{
	xheader_t **scope = global ? &global_xheaders : &member_xheaders;
	xheader_t *record;

	for (record = *scope; record != NULL; record = record->next) {
		if (strcmp(record->name, name) == 0) {
			free(record->value);
			record->value = save_string(value);
			return;
		}
	}
	record = allocate(1, sizeof (*record));
	record->name = save_string(name);
	record->value = save_string(value);
	record->next = *scope;
	*scope = record;
}

const char *
pax_get_xheader(const char *name)
{
	const xheader_t *record;

	for (record = member_xheaders; record != NULL; record = record->next) {
		if (strcmp(record->name, name) == 0)
			return (*record->value == '\0' ? NULL : record->value);
	}
	for (record = global_xheaders; record != NULL; record = record->next) {
		if (strcmp(record->name, name) == 0)
			return (*record->value == '\0' ? NULL : record->value);
	}
	return (NULL);
}

static const char *
list_value(const char *keyword, const char *path, const struct stat *st,
    const char *link, char *buf, size_t size)
{
	long long number;

	if (strncmp(keyword, "c_", 2) == 0)
		keyword += 2;
	if (strcmp(keyword, "path") == 0)
		return (path);
	if (strcmp(keyword, "name") == 0)
		return (path);
	if (strcmp(keyword, "linkpath") == 0 ||
	    strcmp(keyword, "linkname") == 0)
		return (link);
	if (strcmp(keyword, "uname") == 0) {
		struct passwd *pw = getpwuid(st->st_uid);

		if (pw != NULL)
			return (pw->pw_name);
		return ("");
	}
	if (strcmp(keyword, "gname") == 0) {
		struct group *gr = getgrgid(st->st_gid);

		if (gr != NULL)
			return (gr->gr_name);
		return ("");
	}

	if (strcmp(keyword, "filesize") == 0 || strcmp(keyword, "size") == 0)
		number = st->st_size;
	else if (strcmp(keyword, "mtime") == 0)
		number = st->st_mtime;
	else if (strcmp(keyword, "atime") == 0)
		number = st->st_atime;
	else if (strcmp(keyword, "ctime") == 0)
		number = st->st_ctime;
	else if (strcmp(keyword, "uid") == 0)
		number = st->st_uid;
	else if (strcmp(keyword, "gid") == 0)
		number = st->st_gid;
	else if (strcmp(keyword, "mode") == 0)
		number = st->st_mode;
	else if (strcmp(keyword, "nlink") == 0)
		number = st->st_nlink;
	else if (strcmp(keyword, "ino") == 0)
		number = st->st_ino;
	else if (strcmp(keyword, "dev") == 0)
		number = st->st_dev;
	else if (strcmp(keyword, "rdev") == 0)
		number = st->st_rdev;
	else if (strcmp(keyword, "devmajor") == 0)
		number = major(st->st_rdev);
	else if (strcmp(keyword, "devminor") == 0)
		number = minor(st->st_rdev);
	else {
		const char *value = pax_get_xheader(keyword);

		return (value == NULL ? "" : value);
	}

	(void) snprintf(buf, size, "%lld", number);
	return (buf);
}

static void
list_mode(mode_t mode, char *str)
{
	const int bits[] = {
		S_IRUSR, S_IWUSR, S_IXUSR, S_IRGRP, S_IWGRP, S_IXGRP,
		S_IROTH, S_IWOTH, S_IXOTH
	};
	const char perms[] = "rwxrwxrwx";

	switch (mode & S_IFMT) {
	case S_IFDIR: str[0] = 'd'; break;
	case S_IFLNK: str[0] = 'l'; break;
	case S_IFIFO: str[0] = 'p'; break;
	case S_IFCHR: str[0] = 'c'; break;
	case S_IFBLK: str[0] = 'b'; break;
	case S_IFSOCK: str[0] = 's'; break;
	default: str[0] = '-'; break;
	}
	for (size_t i = 0; i < sizeof (bits) / sizeof (bits[0]); i++)
		str[i + 1] = mode & bits[i] ? perms[i] : '-';
	if (mode & S_ISUID)
		str[3] = mode & S_IXUSR ? 's' : 'S';
	if (mode & S_ISGID)
		str[6] = mode & S_IXGRP ? 's' : 'S';
	if (mode & S_ISVTX)
		str[9] = mode & S_IXOTH ? 't' : 'T';
	str[10] = '\0';
}

static void
list_path(char *keys, const char *path, const struct stat *st, const char *link,
    char *buf, size_t size)
{
	char *cursor = keys;
	char *part;
	char tmp[PATH_MAX];
	char *out = buf;
	size_t left = size;

	*buf = '\0';
	if (*keys == '\0') {
		(void) strlcpy(buf, path, size);
		return;
	}

	while ((part = strsep(&cursor, ",")) != NULL) {
		const char *value = list_value(part, path, st, link,
		    tmp, sizeof (tmp));

		if (*value == '\0')
			continue;
		if (out != buf && !append_text(&out, &left, "/", 1))
			errx(2, "listopt pathname is too long");
		if (!append_text(&out, &left, value, strlen(value)))
			errx(2, "listopt pathname is too long");
	}
}

void
pax_archive_format(const char *type)
{
	static bool reported;

	if (pax_verbose && !reported) {
		(void) fprintf(stderr, "%s\n", type);
		reported = true;
	}
}

bool
pax_list_custom(void)
{
	return (list_format != NULL);
}

static void
list_default(const char *path, const struct stat *st, const char *link,
    bool hardlink)
{
	char mode[11], date[32], size[48], owner[32], group[32];
	struct passwd *pw = getpwuid(st->st_uid);
	struct group *gr = getgrgid(st->st_gid);
	struct tm tm;
	time_t when = st->st_mtime;
	double age = difftime(time(NULL), when);

	list_mode(st->st_mode, mode);
	(void) snprintf(owner, sizeof (owner), "%u", st->st_uid);
	(void) snprintf(group, sizeof (group), "%u", st->st_gid);
	date[0] = size[0] = '\0';
	if (localtime_r(&when, &tm) != NULL)
		(void) strftime(date, sizeof (date),
		    age < 0 || age > 15552000 ? "%b %e  %Y" :
		    "%b %e %H:%M", &tm);
	if (S_ISCHR(st->st_mode) || S_ISBLK(st->st_mode))
		(void) snprintf(size, sizeof (size), "%u,%u",
		    (uint_t)major(st->st_rdev), (uint_t)minor(st->st_rdev));
	else if (S_ISREG(st->st_mode))
		(void) snprintf(size, sizeof (size), "%lld",
		    (long long)(hardlink ? 0 : st->st_size));
	(void) printf("%s %2lu %-8s %-8s\t%*s %s %s",
	    mode, (unsigned long)st->st_nlink,
	    pw == NULL ? owner : pw->pw_name, gr == NULL ? group : gr->gr_name,
	    *size == '\0' ? 8 : 7, size, date, path);
	if (hardlink || S_ISLNK(st->st_mode))
		(void) printf("%s%s", hardlink ? " == " : " -> ", link);
	(void) putchar('\n');
}

void
pax_list_member(const char *path, const struct stat *st, const char *link,
    bool hardlink, const char *attribute, bool system)
{
	const char *p = list_format;

	if (p == NULL) {
		char display[2 * PATH_MAX + 32];

		if (attribute != NULL) {
			(void) snprintf(display, sizeof (display),
			    gettext("%s%s attribute %s"), path,
			    system ? gettext(" system") : "", attribute);
			path = display;
		}
		if (pax_verbose)
			list_default(path, st, link, hardlink);
		else
			(void) puts(path);
		return;
	}
	while (*p != '\0') {
		char key[256] = "";
		char spec[32] = "%";
		char buf[2 * PATH_MAX + 8], tmp[PATH_MAX];
		const char *value;
		size_t len = 1;
		char conversion;

		if (*p == '\\') {
			p++;
			(void) putchar(list_escape(&p));
			continue;
		}
		if (*p != '%') {
			(void) putchar(*p++);
			continue;
		}
		if (*++p == '%') {
			(void) putchar(*p++);
			continue;
		}

		while (*p != '\0') {
			if (*p == '(') {
				const char *end = strchr(++p, ')');

				if (end == NULL ||
				    (size_t)(end - p) >= sizeof (key))
					errx(2, "invalid listopt keyword");
				(void) memcpy(key, p, end - p);
				key[end - p] = '\0';
				p = end + 1;
			} else if (strchr("#0- +.123456789", *p) != NULL) {
				if (len >= sizeof (spec) - 4)
					errx(2, "invalid listopt field width");
				spec[len++] = *p++;
			} else {
				break;
			}
		}

		conversion = *p;
		if (conversion == '\0')
			errx(2, "incomplete listopt conversion");
		p++;
		value = list_value(key, path, st, link, tmp, sizeof (tmp));
		switch (conversion) {
		case 'T': {
			struct tm lt;
			char *subformat = strchr(key, '=');
			time_t when = st->st_mtime;

			if (subformat != NULL) {
				*subformat++ = '\0';
				when = strtoll(list_value(key, path, st, link,
				    tmp, sizeof (tmp)), NULL, 10);
			} else {
				subformat = "%b %e %H:%M %Y";
				if (*key != '\0')
					when = strtoll(value, NULL, 10);
			}
			buf[0] = '\0';
			if (localtime_r(&when, &lt) != NULL)
				(void) strftime(buf, sizeof (buf),
				    subformat, &lt);
			value = buf;
			break;
		}
		case 'M':
			list_mode(*key == '\0' ? st->st_mode :
			    strtoul(value, NULL, 10), buf);
			value = buf;
			break;
		case 'D':
			if (*key != '\0') {
				(void) printf("%llu",
				    strtoull(value, NULL, 10));
			} else {
				dev_t device = S_ISCHR(st->st_mode) ||
				    S_ISBLK(st->st_mode) ? st->st_rdev : 0;

				(void) printf("%lu,%lu",
				    (unsigned long)major(device),
				    (unsigned long)minor(device));
			}
			/*
			 * The Solaris conversion consumes the remainder of
			 * its format token until whitespace or another '%'.
			 */
			while (*p != '\0' && *p != '%' &&
			    !isspace((unsigned char)*p))
				p++;
			continue;
		case 'F':
		case 'L':
			list_path(key, path, st, link, buf, sizeof (buf));
			if (conversion == 'L' && S_ISLNK(st->st_mode)) {
				char *out = buf + strlen(buf);
				size_t left = sizeof (buf) - (out - buf);

				if (!append_text(&out, &left, " -> ", 4) ||
				    !append_text(&out, &left, link,
				    strlen(link)))
					errx(2, "listopt link is too long");
			}
			value = buf;
			break;
		case 'd':
		case 'i':
		case 'u':
		case 'o':
		case 'x':
		case 'X':
			spec[len++] = 'l';
			spec[len++] = 'l';
			spec[len++] = conversion;
			spec[len] = '\0';
			if (conversion == 'd' || conversion == 'i')
				(void) printf(spec, strtoll(value, NULL, 10));
			else
				(void) printf(spec, strtoull(value, NULL, 10));
			continue;
		case 'c':
			spec[len++] = 'c';
			spec[len] = '\0';
			(void) printf(spec, (unsigned char)*value);
			continue;
		case 'b':
			while (*value != '\0') {
				if (*value == '\\') {
					value++;
					(void) putchar(list_escape(&value));
				} else {
					(void) putchar(*value++);
				}
			}
			continue;
		case 's':
			break;
		default:
			errx(2, "unsupported listopt conversion %c",
			    conversion);
		}
		spec[len++] = 's';
		spec[len] = '\0';
		(void) printf(spec, value);
	}
	(void) putchar('\n');
}

static format_t
parse_format(const char *s)
{
	if (strcmp(s, "ustar") == 0)
		return (FMT_USTAR);
	if (strcmp(s, "xustar") == 0)
		return (FMT_XUSTAR);
	if (strcmp(s, "pax") == 0)
		return (FMT_PAX);
	if (strcmp(s, "cpio") == 0)
		return (FMT_CPIO);
	errx(2, "%s: unknown archive format", s);
}

static bool
is_cpio(const unsigned char *h, size_t len)
{
	return ((len >= 6 && (memcmp(h, "070707", 6) == 0 ||
	    memcmp(h, "070701", 6) == 0 || memcmp(h, "070702", 6) == 0)) ||
	    (len >= 2 && ((h[0] == 0x71 && h[1] == 0xc7) ||
	    (h[0] == 0xc7 && h[1] == 0x71))));
}

static ssize_t
read_retry(int fd, void *buf, size_t size)
{
	ssize_t n;

	do {
		n = read(fd, buf, size);
	} while (n < 0 && errno == EINTR);
	return (n);
}

static format_t
append_format(const char *path)
{
	unsigned char header[512] = { 0 };
	size_t used = 0;
	int fd;

	if ((fd = open(path, O_RDONLY)) < 0)
		err(1, "%s", path);
	while (used < sizeof (header)) {
		ssize_t n = read_retry(fd, header + used,
		    sizeof (header) - used);

		if (n < 0)
			err(1, "%s", path);
		if (n == 0)
			break;
		used += n;
	}
	(void) close(fd);

	if (used == 0)
		errx(1, "%s: no input", path);
	if (is_cpio(header, used)) {
		if (memcmp(header, "070707", 6) != 0)
			errx(1, "%s: append requires an odc cpio archive",
			    path);
		return (FMT_CPIO);
	}
	switch (header[156]) {
	case 'g':
	case 'x':
		return (FMT_PAX);
	case 'X':
		return (FMT_XUSTAR);
	default:
		return (FMT_USTAR);
	}
}

static void
write_all(int fd, const unsigned char *buf, size_t count)
{
	while (count > 0) {
		ssize_t n = write(fd, buf, count);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			_exit(1);
		buf += n;
		count -= n;
	}
}

/*
 * A pipe cannot be rewound after sniffing its magic. Replay the prefix
 * through a pipe and stream the rest without buffering the archive on disk.
 */
static format_t
open_input(char **archive)
{
	unsigned char head[6];
	const unsigned char *record;
	size_t used = 0;
	const char *path = *archive;
	int fd = STDIN_FILENO;
	off_t offset;
	int replay[2];

	if (strcmp(path, "-") != 0 && (fd = open(path, O_RDONLY)) < 0)
		err(1, "%s", path);
	record = pax_volume_probe(fd, path, &used);

	if (record != NULL)
		return (is_cpio(record, used) ? FMT_CPIO : FMT_AUTO);

	offset = lseek(fd, 0, SEEK_CUR);
	while (used < sizeof (head)) {
		ssize_t n = read_retry(fd, head + used, sizeof (head) - used);

		if (n < 0)
			err(1, "%s", path);
		if (n == 0)
			break;
		used += n;
	}
	if (!is_cpio(head, used) && fd != STDIN_FILENO && offset >= 0) {
		(void) close(fd);
		return (FMT_AUTO);
	}
	*archive = "-";
	if (offset >= 0) {
		if (lseek(fd, offset, SEEK_SET) < 0)
			err(1, "%s", path);
	} else {
		if (pipe(replay) < 0 || (replay_pid = fork()) < 0)
			err(1, "archive input");
		if (replay_pid == 0) {
			unsigned char buf[64 * 1024];
			ssize_t n;

			(void) close(replay[0]);
			write_all(replay[1], head, used);
			while ((n = read_retry(fd, buf, sizeof (buf))) > 0)
				write_all(replay[1], buf, n);
			if (n < 0)
				warn("%s", path);
			_exit(n < 0 ? 1 : 0);
		}
		(void) close(replay[1]);
		if (fd != STDIN_FILENO)
			(void) close(fd);
		fd = replay[0];
	}
	if (fd != STDIN_FILENO) {
		if (dup2(fd, STDIN_FILENO) < 0)
			err(1, "stdin");
		(void) close(fd);
	}
	return (is_cpio(head, used) ? FMT_CPIO : FMT_AUTO);
}

static void
close_input(void)
{
	int status;
	pid_t ret;

	if (replay_pid == 0)
		return;
	(void) close(STDIN_FILENO);
	do {
		ret = waitpid(replay_pid, &status, WNOHANG);
	} while (ret < 0 && errno == EINTR);
	if (ret == 0) {
		(void) kill(replay_pid, SIGTERM);
		do {
			ret = waitpid(replay_pid, &status, 0);
		} while (ret < 0 && errno == EINTR);
	}
	replay_pid = 0;
	if (ret < 0 || (WIFEXITED(status) && WEXITSTATUS(status) != 0))
		failed = true;
}

static void
add_flag(char **end, char flag, bool enabled)
{
	if (enabled)
		*(*end)++ = flag;
}

int
main(int argc, char **argv)
{
	bool read_mode = false, write_mode = false, append = false;
	bool xattr = false, sysattr = false;
	bool link_files = false;
	bool copy_mode;
	char *archive = "-";
	char *destination = NULL;
	long blocksize = 0;
	char *end;
	format_t format = FMT_AUTO;
	char *args[12] = { "pax" };
	char flags[24], block[32];
	int nargs = 1;
	int option;

	(void) setlocale(LC_ALL, "");
	substitutions = allocate(argc, sizeof (*substitutions));
	while ((option = getopt(argc, argv, "+ab:cdf:HikLlno:p:rs:tuvwx:X@/"))
	    != -1) {
		switch (option) {
		case 'a': append = true; break;
		case 'b':
			errno = 0;
			blocksize = strtol(optarg, &end, 10);
			long scale = 1;

			if (end != optarg && end[0] != '\0' &&
			    end[1] == '\0') {
				if (*end == 'b')
					scale = 512;
				else if (*end == 'k')
					scale = 1024;
				else if (*end == 'm')
					scale = 1024 * 1024;
				if (scale != 1)
					end++;
			}
			if (errno != 0 || *end != '\0' || blocksize <= 0 ||
			    blocksize > INT_MAX / scale)
				errx(1, "%s: invalid block size", optarg);
			blocksize *= scale;
			break;
		case 'c': complement = true; break;
		case 'd': no_descend = true; break;
		case 'f': archive = optarg; break;
		case 'H':
		case 'L': follow = option; break;
		case 'i': interactive = pax_has_transforms = true; break;
		case 'k': pax_keep = true; break;
		case 'l': link_files = true; break;
		case 'n': first_match = true; break;
		case 'o': parse_archive_options(optarg); break;
		case 'p': preserve(optarg); break;
		case 'r': read_mode = true; break;
		case 's': add_substitution(optarg); break;
		case 't': pax_reset_atime = true; break;
		case 'u': pax_update = true; break;
		case 'v': pax_verbose = true; break;
		case 'w': write_mode = true; break;
		case 'x': format = parse_format(optarg); break;
		case 'X': one_device = true; break;
		case '@': xattr = true; break;
		case '/': sysattr = true; break;
		default: usage();
		}
	}

	copy_mode = read_mode && write_mode;
	pax_list = !read_mode && !write_mode;
	if (pax_list)
		(void) setvbuf(stdout, NULL, _IOLBF, 0);
	if ((append || blocksize != 0) && (!write_mode || copy_mode))
		usage();
	if ((complement && write_mode) || (link_files && !copy_mode))
		usage();
	if (!pax_list && list_format != NULL)
		errx(2, "listopt is only valid in list mode");

	files = argv + optind;
	if (copy_mode) {
		struct stat st;

		if (optind == argc || strcmp(archive, "-") != 0)
			usage();
		destination = argv[--argc];
		argv[argc] = NULL;
		if (stat(destination, &st) < 0)
			err(1, "%s", destination);
		if (!S_ISDIR(st.st_mode))
			errx(1, "%s: not a directory", destination);
		copy_keywords = true;
	}
	files_from_stdin = *files == NULL;

	if (!write_mode) {
		nselections = argc - optind;
		selections = allocate(nselections + 1, sizeof (*selections));
		for (size_t i = 0; i < nselections; i++) {
			size_t len;

			selections[i].pattern = save_string(files[i]);
			len = strlen(selections[i].pattern);
			while (len > 1 && selections[i].pattern[len - 1] == '/')
				selections[i].pattern[--len] = '\0';
		}
		if (atexit(close_input) != 0)
			errx(1, "cannot register archive input cleanup");
		format = open_input(&archive);
	} else if (!copy_mode) {
		struct stat st;
		bool named = strcmp(archive, "-") != 0;
		int status = named ? stat(archive, &st) : -1;

		if (pax_update && status == 0 && st.st_size != 0)
			append = true;
		if (append && named && status < 0 && errno == ENOENT)
			append = false;
		if (append) {
			format_t current;
			bool implicit = format == FMT_AUTO;

			if (!named)
				errx(2, "-a requires a named archive");
			current = append_format(archive);
			if (implicit)
				format = FMT_USTAR;
			if (format != current)
				errx(1, "The %s archive format is different "
				    "from existing archive",
				    implicit ? "default" : "specified");
		} else if (format == FMT_AUTO) {
			format = FMT_USTAR;
		}
	}

	if (write_mode && !copy_keywords && format != FMT_PAX &&
	    (extended_name != NULL || global_name != NULL || pax_linkdata))
		errx(1, "extended header options require -x pax");
	if (write_mode && !copy_mode && pax_times && format != FMT_PAX &&
	    format != FMT_XUSTAR)
		errx(1, "times requires -x pax or -x xustar");

	pax_volume_blocksize(blocksize);
	end = flags;
	if (format == FMT_CPIO || copy_mode) {
		*end++ = '-';
		*end++ = copy_mode ? 'p' : write_mode ? 'o' : 'i';
		add_flag(&end, 'q', true);
		add_flag(&end, 'd', read_mode);
		add_flag(&end, 't', pax_list);
		add_flag(&end, 'u', read_mode && !pax_update);
		add_flag(&end, 'm', read_mode && read_mtime);
		add_flag(&end, 'a', write_mode && pax_reset_atime);
		add_flag(&end, 'l', copy_mode && link_files);
		add_flag(&end, 'v', pax_verbose);
		add_flag(&end, 'P', write_mode || pax_preserve_mode);
		add_flag(&end, 'A', append);
		add_flag(&end, '@', xattr);
		add_flag(&end, '/', sysattr);
		*end = '\0';
		args[nargs++] = flags;
		if (copy_mode) {
			args[nargs++] = "--";
			args[nargs++] = destination;
		} else if (!write_mode && pax_volume_active()) {
			args[nargs++] = "-I";
			args[nargs++] = archive;
		} else if (write_mode) {
			args[nargs++] = "-H";
			args[nargs++] = "odc";
			args[nargs++] = "-C";
			args[nargs++] = "512";
			if (append || strcmp(archive, "-") != 0) {
				args[nargs++] = "-O";
				args[nargs++] = archive;
			}
		}
		optind = 1;
		return (pax_result(pax_cpio_main(nargs, args)));
	}

	pax_posix_header = format == FMT_PAX;
	*end++ = write_mode ? (append ? 'r' : 'c') :
	    read_mode ? 'x' : 't';
	add_flag(&end, 'P', true);
	add_flag(&end, 'f', true);
	add_flag(&end, '@', xattr);
	add_flag(&end, '/', sysattr);
	add_flag(&end, 'p', write_mode || pax_preserve_mode);
	add_flag(&end, 'E', format == FMT_XUSTAR || format == FMT_PAX);
	add_flag(&end, 'm', !read_mtime);
	add_flag(&end, 'b', write_mode);
	*end = '\0';
	args[nargs++] = flags;
	args[nargs++] = archive;
	if (write_mode) {
		blocksize = blocksize != 0 ? 512 :
		    format == FMT_USTAR ? 10240 : 5120;
		(void) snprintf(block, sizeof (block), "%ld", blocksize / 512);
		args[nargs++] = block;
	}
	return (pax_tar_main(nargs, args));
}
