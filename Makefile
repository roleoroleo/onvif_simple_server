# Set HAVE_WOLFSSL or HAVE_MBEDTLS variable if you want to use WOLFSSL or
# MBEDTLS instead of LIBTOMCRYPT

OBJECTS_O = onvif_simple_server.o device_service.o media_service.o media2_service.o ptz_service.o events_service.o deviceio_service.o imaging_service.o analytics_service.o analytics_desc.o fault.o conf.o utils_zlib.o log.o ezxml_wrapper.o ezxml/ezxml.o
OBJECTS_N = onvif_notify_server.o conf.o utils.o log.o ezxml_wrapper.o ezxml/ezxml.o
OBJECTS_W = wsd_simple_server.o utils.o log.o ezxml_wrapper.o ezxml/ezxml.o
ifdef HAVE_WOLFSSL
INCLUDE = -DHAVE_WOLFSSL -ffunction-sections -fdata-sections
LIBS_O = -Wl,--gc-sections -lwolfssl -lz -ljson-c -lpthread -lrt
LIBS_N = -Wl,--gc-sections -lwolfssl -ljson-c -lpthread -lrt
else
ifdef HAVE_MBEDTLS
INCLUDE = -DHAVE_MBEDTLS -ffunction-sections -fdata-sections
LIBS_O = -Wl,--gc-sections -lmbedcrypto -lz -ljson-c -lpthread -lrt
LIBS_N = -Wl,--gc-sections -lmbedcrypto -ljson-c -lpthread -lrt
else
INCLUDE = -ffunction-sections -fdata-sections
LIBS_O = -Wl,--gc-sections -ltomcrypt -lz -ljson-c -lpthread -lrt
LIBS_N = -Wl,--gc-sections -ltomcrypt -ljson-c -lpthread -lrt
endif
endif
LIBS_W = -Wl,--gc-sections

ifdef USE_ZLIB
DUSE_ZLIB = -DUSE_ZLIB
endif

ifeq ($(STRIP), )
    STRIP=echo
endif

all: onvif_simple_server onvif_notify_server wsd_simple_server

log.o: log.c $(HEADERS)
	$(CC) -c $< -std=c99 -fPIC -Os $(INCLUDE) -o $@

utils_zlib.o: utils.c $(HEADERS)
	$(CC) -c $< $(DUSE_ZLIB) -fPIC -Os $(INCLUDE) -o $@

%.o: %.c $(HEADERS)
	$(CC) -c $< -fPIC -Os $(INCLUDE) -o $@

onvif_simple_server: $(OBJECTS_O)
	$(CC) $(OBJECTS_O) $(LIBS_O) -fPIC -Os -o $@
	$(STRIP) $@

onvif_notify_server: $(OBJECTS_N)
	$(CC) $(OBJECTS_N) $(LIBS_N) -fPIC -Os -o $@
	$(STRIP) $@

wsd_simple_server: $(OBJECTS_W)
	$(CC) $(OBJECTS_W) $(LIBS_W) -fPIC -Os -o $@
	$(STRIP) $@

.PHONY: all clean test

# Build and run unit tests using the native host compiler.
# Uses stub mbedTLS headers from test/ so no crypto library is required.
# The analytics description file tests need json-c.
test: test/test_utils test/test_shm_lock
	./test/test_utils
	./test/test_shm_lock

test/test_utils: test/test_utils.c test/stubs.c utils.c log.c analytics_desc.c
	cc -I. -Itest -DHAVE_MBEDTLS -D_GNU_SOURCE -std=c99 \
		test/test_utils.c test/stubs.c utils.c log.c analytics_desc.c \
		-ljson-c -lz -lpthread -lrt -o test/test_utils

test/test_shm_lock: test/test_shm_lock.c test/stubs.c utils.c log.c
	cc -I. -Itest -DHAVE_MBEDTLS -D_GNU_SOURCE -std=c99 \
		test/test_shm_lock.c test/stubs.c utils.c log.c \
		-lz -lpthread -lrt -o test/test_shm_lock

clean:
	rm -f onvif_simple_server
	rm -f onvif_notify_server
	rm -f wsd_simple_server
	rm -f test/test_utils
	rm -f test/test_shm_lock
	rm -f $(OBJECTS_O)
	rm -f $(OBJECTS_N)
	rm -f $(OBJECTS_W)
