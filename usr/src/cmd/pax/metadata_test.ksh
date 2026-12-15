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
# Run on illumos, on a file system supporting SEEK_DATA and SEEK_HOLE.
#
set -eu

pax=${1:-/usr/bin/pax}
export LC_ALL=C TZ=UTC
work=$(mktemp -d "${TMPDIR:-/var/tmp}/pax-metadata.XXXXXX")
trap 'cd /; rm -rf "$work"' EXIT
cd "$work"

printf 'payload\n' > member
touch -am -t 202311142213.20 member
touch -a -t 202311142213.40 member
"$pax" -w -x pax -o times,comment=global,charset=BINARY \
    -o comment:=local,SUN.example:=value \
    -o SUN.devmajor:=13,SUN.devminor:=27 -f metadata member

out=$("$pax" -f metadata -o \
    'listopt=%(comment)s|%(charset)s|%(SUN.example)s|%(atime)s')
[[ $out == 'local|BINARY|value|1700000020' ]]
[[ $("$pax" -f metadata -o 'listopt=%(SUN.devmajor)d|%(SUN.devminor)d') == \
    '13|27' ]]

out=$("$pax" -f metadata -o \
    'delete=SUN.*,listopt=%(SUN.example)s|%(atime)T')
[[ $out == '|Nov 14 22:13 2023' ]]
[[ $("$pax" -f metadata -o 'listopt=%D %(size)D') == '0,0 8' ]]
[[ $("$pax" -f metadata -o 'listopt=%(magic)s,' \
    -o 'listopt=%(version)s:%F') == 'ustar,00:member' ]]
"$pax" -w -f plain.tar member
[[ $("$pax" -f plain.tar -o 'listopt=%(atime)s') == -1 ]]

"$pax" -wL -x pax -o SUN.devmajor:=13,SUN.devminor:=27 -f device /dev/null
out=$("$pax" -f device -o 'listopt=%D|skip %(size)D')
[[ $out == '13,27 0' ]]

mkdir restored
(
	cd restored
	"$pax" -r -pm -f ../metadata
	"$pax" -w -x pax -o times -f restored.pax member
	[[ $("$pax" -f restored.pax -o 'listopt=%(atime)s') == \
	    1700000020 ]]
)

touch -a -t 202311142213.40 member
mkdir copied
"$pax" -rw -pm member copied
"$pax" -w -x pax -o times -f copied.pax copied/member
[[ $("$pax" -f copied.pax -o 'listopt=%(atime)s') == 1700000020 ]]

"$pax" -rw -x pax -o 'path:=renamed,mtime:=123.25,atime:=456.75' \
    member copied
"$pax" -w -x pax -o times -f copied.pax copied/renamed
[[ $("$pax" -f copied.pax -o 'listopt=%(atime)d|%(mtime)d') == '456|123' ]]
cmp member copied/renamed

ln member hard
ln -s member sym
for format in ustar cpio pax xustar; do
	"$pax" -wv -x "$format" -b 513 -f blocked member hard sym 2> names
	expected=$(printf '%s\n' member hard sym)
	[[ $(cat names) == "$expected" ]]
	[[ $("$pax" -f blocked) == "$expected" ]]
	[[ $(($(wc -c < blocked) % 513)) == 0 ]]
	"$pax" -vf blocked > listing 2> format-name
	grep -q 'hard == member$' listing
	grep -q 'sym -> member$' listing
	grep -q 'format archive' format-name
	"$pax" -wa -x "$format" -f "append.$format" member
	"$pax" -wa -x "$format" -f "append.$format" sym
	[[ $("$pax" -f "append.$format") == "$(printf '%s\n' member sym)" ]]
done

"$pax" -wa -x pax -o comment=appended -f append.pax hard
[[ $("$pax" -f append.pax -o 'listopt=%F:%(comment)s' hard) == \
    'hard:appended' ]]

# Two allocated regions with a hole between them and another at the end.
mkfile -n 2m sparse
printf A | dd of=sparse bs=1 conv=notrunc 2>/dev/null
printf B | dd of=sparse bs=1024 seek=1024 conv=notrunc 2>/dev/null
for format in pax xustar; do
	"$pax" -w -x "$format" -f sparse.pax sparse
	map=$("$pax" -f sparse.pax -o 'listopt=%(SUN.holesdata)s')
	[[ -n $map ]]
	(
		cd restored
		"$pax" -r -f ../sparse.pax
		cmp sparse ../sparse
		"$pax" -w -x "$format" -f restored.pax sparse
		[[ $("$pax" -f restored.pax -o 'listopt=%(SUN.holesdata)s') == \
		    "$map" ]]
	)
done

printf '%s\n' 'pax extended header checks passed'
