# SPDX-License-Identifier: GPL-2.0-only
# Standalone wrapper. Kbuild is the single source for the module's object list.
KERNELRELEASE ?= $(shell uname -r)
KERNELDIR ?= /lib/modules/$(KERNELRELEASE)/build

.PHONY: all modules clean
all: modules

modules clean:
	$(MAKE) -C "$(KERNELDIR)" M="$(CURDIR)" $@
