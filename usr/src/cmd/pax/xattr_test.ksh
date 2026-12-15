#!/bin/ksh -p
#
# CDDL HEADER START
#
# The contents of this file are subject to the terms of the
# Common Development and Distribution License (the "License").
# You may not use this file except in compliance with the License.
#
# You can obtain a copy of the license at usr/src/OPENSOLARIS.LICENSE
# or http://www.opensolaris.org/os/licensing.
# See the License for the specific language governing permissions
# and limitations under the License.
#
# When distributing Covered Code, include this CDDL HEADER in each
# file and include the License file at usr/src/OPENSOLARIS.LICENSE.
# If applicable, add the following below this CDDL HEADER, with the
# fields enclosed by brackets "[]" replaced with your own identifying
# information: Portions Copyright [yyyy] [name of copyright owner]
#
# CDDL HEADER END
#
#
# Copyright (c) 2026 Luca De Pandis <git.69kft@slmail.me>
#

#
# Run on an illumos filesystem supporting extended file attributes.
# An optional argument selects an absolute path to the pax binary.
#
set -eu

pax=${1:-/usr/bin/pax}
work=$(mktemp -d "${TMPDIR:-/var/tmp}/pax-test.XXXXXX")
trap 'cd /; rm -rf "$work"' EXIT
cd "$work"
work=$PWD

mkdir source
file=$work/source/member
printf '%s\n' contents > "$file"
printf '%s\n' attribute > expected
runat "$file" 'cat > attribute' < expected

# The parent directory is an operand to extraction only. The archive has
# a single file with an absolute name and no explicit directory entry.
for format in ustar cpio xustar pax; do
	"$pax" -w -x "$format" -f without "$file"
	"$pax" -w@ -x "$format" -f with "$file"
	"$pax" -f with > names
	grep -Fx "$file attribute attribute" names > /dev/null
	[[ $("$pax" -f with -o listopt=%F | sort -u) == "$file" ]]

	for archive in without with; do
		for flags in -r -r@; do
			rm -f "$file"
			"$pax" "$flags" -f "$archive" "$work/source"
			[[ $(cat "$file") == contents ]]
			if [[ $archive == with && $flags == -r@ ]]; then
				runat "$file" cat attribute > actual
				[[ $(cat actual) == attribute ]]
			elif runat "$file" test -f attribute; then
				printf '%s\n' "$format $archive $flags restored an attribute" >&2
				exit 1
			fi
		done
	done

	# Exercise format detection from a pipe with a short initial write.
	rm "$file"
	(dd bs=2 count=1 2>/dev/null; cat) < with | "$pax" -r@ "$file"
	runat "$file" cat attribute > actual
	[[ $(cat actual) == attribute ]]
done

printf '%s\n' "pax extended attribute checks passed"
