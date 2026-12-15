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

PROG = pax

OBJS = pax.o sparse.o volume.o tar.o cpio.o cpiostat.o utils.o getresponse.o

include ../Makefile.cmd
include ../Makefile.cmd.64
include ../Makefile.ctf

CSTD = $(CSTD_GNU17)
CPPFLAGS += -I. -iquote $(SRC)/common/util -DSOLARIS_PRIVS -DEUC
LDLIBS += -lsec -lcmdutils -lnvpair -ltsol

CERRWARN += $(CNOWARN_UNINIT)
SMATCH = off

.KEEP_STATE:

all: $(PROG)

$(PROG): $(OBJS)
	$(LINK.c) $(OBJS) -o $@ $(LDLIBS)
	$(POST_PROCESS)

tar.o: ../tar/tar.c pax.h
	$(COMPILE.c) -DPAX -Dmain=pax_tar_main -o $@ ../tar/tar.c
	$(POST_PROCESS_O)

cpio.o: ../cpio/cpio.c pax.h
	$(COMPILE.c) -DPAX -Dmain=pax_cpio_main -o $@ ../cpio/cpio.c
	$(POST_PROCESS_O)

%.o: ../cpio/%.c
	$(COMPILE.c) $(OUTPUT_OPTION) $<
	$(POST_PROCESS_O)

getresponse.o: $(SRC)/common/util/getresponse.c
	$(COMPILE.c) $(OUTPUT_OPTION) $(SRC)/common/util/getresponse.c
	$(POST_PROCESS_O)

pax.o volume.o: pax.h
sparse.o: pax.h ../cpio/cpio.h

install: all $(ROOTPROG)

clean:
	$(RM) $(OBJS)

include ../Makefile.targ
