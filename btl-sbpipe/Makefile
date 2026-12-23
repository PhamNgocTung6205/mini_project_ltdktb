KDIR ?= $(CURDIR)/build/linux-7.0
CFLAGS := -std=c11 -O2 -g -Wall -Wextra -Werror -pthread
OUT := build/guest

.PHONY: all kernel modules tests package
all: package

kernel:
	./scripts/build_kernel.sh

modules:
	test -s "$(KDIR)/Module.symvers" || { echo "Run make kernel first"; exit 1; }
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)/driver" MO="$(CURDIR)/$(OUT)/normal" W=1 KCFLAGS=-Werror MUTATION=0 modules
	$(MAKE) -C "$(KDIR)" M="$(CURDIR)/driver" MO="$(CURDIR)/$(OUT)/broken" W=1 KCFLAGS=-Werror MUTATION=1 modules

tests: $(OUT)/functional $(OUT)/stress

$(OUT)/%: tests/%.c
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) $< -o $@

package: modules tests
	install -m 755 scripts/run_tests.sh $(OUT)/run_tests.sh
	cp "$(KDIR)/include/config/kernel.release" $(OUT)/
	tar -C $(OUT) -czf build/sbpipe.tar.gz normal/sbpipe.ko broken/sbpipe.ko functional stress run_tests.sh kernel.release
	modinfo -F vermagic $(OUT)/normal/sbpipe.ko
