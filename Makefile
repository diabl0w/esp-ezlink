# ezlink-clone — clean rewrite of ezlink-bridge (design notes in README.md).
#   Bluetooth Classic SPP + WiFi RFC2217, one target UART, first client wins.
#
# REQUIRES THE PATCHED BLUETOOTH STACK (RPN + MSC events):
#       ./bt-patch/rebuild.sh patched
#   Without it the build fails on the event names -- the intended guard.
#
# Build:   make
# Upload:  make UPLOAD_PORT=/dev/ttyUSB0 upload
#
# NOTE: BT Classic + WiFi is memory-heavy. If the image doesn't fit the default
# app partition, drop a partitions.csv with a larger 'app0' into this dir
# (esparduino.mk copies a project-local partitions.csv automatically).
FLASH_SPEED = 40m
CHIP      ?= esp32
BOARD     ?= esp32
ESP_ROOT  := /home/brian/ESP

include $(ESP_ROOT)/esparduino.mk
