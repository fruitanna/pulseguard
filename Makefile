# PulseGuard — Makefile (host side, QNX SDP 8.0 cross-compile)
#
# Usage (after sourcing the SDP environment):
#   source /home/hatch/qnx800/qnxsdp-env.sh
#   make            # builds build/pulseguard and build/pg_demo
#   make clean
#
# The QNX_TARGET/QNX_HOST variables come from qnxsdp-env.sh; qcc is
# on PATH only after sourcing it, so `make` fails loudly otherwise.

QCC    ?= qcc -Vgcc_ntox86_64
CFLAGS ?= -O2 -Wall -Wextra
SRCDIR := src
BUILDDIR := build

all: $(BUILDDIR)/pulseguard $(BUILDDIR)/pg_demo

$(BUILDDIR)/pulseguard: $(SRCDIR)/pulseguard.c $(SRCDIR)/pg_common.h
	@mkdir -p $(BUILDDIR)
	$(QCC) $(CFLAGS) -o $@ $(SRCDIR)/pulseguard.c

$(BUILDDIR)/pg_demo: $(SRCDIR)/pg_demo.c $(SRCDIR)/pg_client.c \
                     $(SRCDIR)/pg_client.h $(SRCDIR)/pg_common.h
	@mkdir -p $(BUILDDIR)
	$(QCC) $(CFLAGS) -o $@ $(SRCDIR)/pg_demo.c $(SRCDIR)/pg_client.c

clean:
	rm -rf $(BUILDDIR)

.PHONY: all clean
