#
# This file is part of atomvm_mdns.
#
# SPDX-License-Identifier: Apache-2.0 OR LGPL-2.1-or-later
#

# mDNS / DNS-SD NIFs for AtomVM (ESP32). Add this directory to EXTRA_COMPONENT_DIRS of the AtomVM
# ESP-IDF project (src/platforms/esp32); espressif/mdns is fetched by the ESP-IDF component manager
# (see idf_component.yml). WHOLE_ARCHIVE keeps the NIF collection, registered by a constructor.
idf_component_register(
    SRCS "nifs/atomvm_mdns.c"
    REQUIRES "avm_sys" "libatomvm"
    WHOLE_ARCHIVE
)

target_compile_features(${COMPONENT_LIB} INTERFACE c_std_11)
