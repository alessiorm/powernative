# Invoked from dm/host. The Mac host also includes this file.
include ../mac/min_os.mk
ONLINE_DEPS_ROOT := $(shell python3 ../../scripts/fetch_online_deps.py --path 2>/dev/null)
ifneq ($(filter dmhost host_deps online-deps,$(or $(MAKECMDGOALS),dmhost)),)
ifeq ($(strip $(ONLINE_DEPS_ROOT)),)
$(error Run python3 scripts/fetch_online_deps.py from the repository root before building the host)
endif
endif
ONLINE_DEPS_BUILD = gen/online-deps/$(notdir $(ONLINE_DEPS_ROOT))

# Third party: mbedTLS (TLS and certificates) and nghttp2 (HTTP/2) for the in-host online services (online/, hle_online.c), each built into a static library, file by file
MBED=$(ONLINE_DEPS_ROOT)/mbedtls
TFPSA=$(MBED)/tf-psa-crypto
TFDRV=$(TFPSA)/drivers
# the sources and include directories of upstream's library/Makefile (with tf-psa-crypto/core/crypto-library.make and scripts/crypto-common.make): mbedTLS 4's TLS and X.509,
# TF-PSA-Crypto, and the optional drivers it lists (the default configuration leaves them off; they compile to nothing)
MBED_SRC=$(sort $(wildcard $(MBED)/library/*.c $(TFPSA)/core/*.c $(TFPSA)/dispatch/*.c $(TFPSA)/extras/*.c $(TFPSA)/platform/*.c $(TFPSA)/utilities/*.c $(TFDRV)/builtin/src/*.c $(TFDRV)/pqcp/src/*.c)) \
         $(TFDRV)/everest/library/x25519.c $(TFDRV)/everest/library/Hacl_Curve25519_joined.c $(TFDRV)/p256-m/p256-m_driver_entrypoints.c $(TFDRV)/p256-m/p256-m/p256-m.c
MBED_PUBLIC_INC=-I$(MBED)/include -I$(TFPSA)/include -I$(TFDRV)/builtin/include -I$(TFDRV)/everest/include -I$(TFDRV)/everest/include/tf-psa-crypto/private/everest \
         -I$(TFDRV)/everest/include/tf-psa-crypto/private/everest/kremlib -I$(TFDRV)/p256-m -I$(TFDRV)/pqcp/include
MBED_PRIVATE_INC=-I$(MBED)/library -I$(TFPSA)/core -I$(TFDRV)/builtin/src -I$(TFPSA)/dispatch -I$(TFPSA)/extras -I$(TFPSA)/platform -I$(TFPSA)/utilities -I$(TFDRV)/pqcp/src \
         -I$(TFDRV)/pqcp/mldsa-native/mldsa
MBED_OBJ=$(patsubst $(MBED)/%.c,$(ONLINE_DEPS_BUILD)/mbedtls/%.o,$(MBED_SRC))
MBED_LIB=$(ONLINE_DEPS_BUILD)/mbedtls/libmbedtls.a
$(ONLINE_DEPS_BUILD)/mbedtls/%.o: $(MBED)/%.c ../mac/min_os.mk
	@mkdir -p $(dir $@)
	clang -O2 -g -w -mmacosx-version-min=$(MACOS_MIN) $(MBED_PRIVATE_INC) $(MBED_PUBLIC_INC) -c $< -o $@
$(MBED_LIB): $(MBED_OBJ)
	rm -f $@; ar rcs $@ $^
NGH2=$(ONLINE_DEPS_ROOT)/nghttp2/lib
NGH2_OBJ=$(patsubst $(NGH2)/%.c,$(ONLINE_DEPS_BUILD)/nghttp2/%.o,$(sort $(wildcard $(NGH2)/*.c)))
NGH2_LIB=$(ONLINE_DEPS_BUILD)/nghttp2/libnghttp2.a
$(ONLINE_DEPS_BUILD)/nghttp2/%.o: $(NGH2)/%.c ../mac/min_os.mk
	@mkdir -p $(dir $@)
	clang -O2 -g -w -mmacosx-version-min=$(MACOS_MIN) -DNGHTTP2_STATICLIB -DHAVE_ARPA_INET_H -DHAVE_NETINET_IN_H -I$(NGH2)/includes -I$(NGH2) -c $< -o $@
$(NGH2_LIB): $(NGH2_OBJ)
	rm -f $@; ar rcs $@ $^

.PHONY: online-deps
online-deps: $(MBED_LIB) $(NGH2_LIB)
