CROSS_COMPILE ?=
ifeq ($(origin CC),default)
CC := $(CROSS_COMPILE)gcc
endif
ifeq ($(origin AR),default)
AR := $(CROSS_COMPILE)ar
endif
STRIP ?= $(CROSS_COMPILE)strip
CFLAGS ?= -O2 -Wall -Wextra -Werror -std=c11 -D_GNU_SOURCE
LDFLAGS ?=
LDLIBS ?= -lm -lpthread

CORE = effects.o engine.o json.o config.o net.o moonraker.o wled.o

all: oc-wled-native libocwled.a

oc-wled-native: daemon.o $(CORE)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

libocwled.a: $(CORE)
	$(AR) rcs $@ $^

install: oc-wled-native
	mkdir -p ../bin
	cp oc-wled-native ../bin/oc-wled-native
	$(STRIP) ../bin/oc-wled-native 2>/dev/null || true
	chmod 755 ../bin/oc-wled-native

daemon.o: daemon.c wled_native.h config.h json.h moonraker.h wled.h
	$(CC) $(CFLAGS) -c -o $@ $<
effects.o: effects.c wled_native.h
	$(CC) $(CFLAGS) -c -o $@ $<
engine.o: engine.c wled_native.h
	$(CC) $(CFLAGS) -c -o $@ $<
json.o: json.c json.h
	$(CC) $(CFLAGS) -c -o $@ $<
config.o: config.c config.h json.h wled_native.h
	$(CC) $(CFLAGS) -c -o $@ $<
net.o: net.c net.h
	$(CC) $(CFLAGS) -c -o $@ $<
moonraker.o: moonraker.c moonraker.h net.h json.h wled_native.h
	$(CC) $(CFLAGS) -c -o $@ $<
wled.o: wled.c wled.h net.h json.h
	$(CC) $(CFLAGS) -c -o $@ $<

test: test_native test_config test_moonraker test_wled_udp test_wled_api oc-wled-native
	./test_native
	./test_config
	python3 test_config_json.py
	python3 test_moonraker.py
	python3 test_wled_udp.py
	python3 test_wled_api.py
	python3 test_daemon_e2e.py

test_native: test_native.c libocwled.a
	$(CC) $(CFLAGS) -o $@ test_native.c libocwled.a $(LDLIBS)
test_config: test_config.c libocwled.a default_config.json
	$(CC) $(CFLAGS) -o $@ test_config.c libocwled.a $(LDLIBS)
test_moonraker: test_moonraker.c libocwled.a
	$(CC) $(CFLAGS) -o $@ test_moonraker.c libocwled.a $(LDLIBS)
test_wled_udp: test_wled_udp.c libocwled.a
	$(CC) $(CFLAGS) -o $@ test_wled_udp.c libocwled.a $(LDLIBS)

clean:
	rm -f *.o *.a oc-wled-native test_native test_config test_moonraker test_wled_udp test_wled_api normalized_config.json
.PHONY: all clean install test

test_wled_api: test_wled_api.c libocwled.a
	$(CC) $(CFLAGS) -o $@ test_wled_api.c libocwled.a $(LDLIBS)
