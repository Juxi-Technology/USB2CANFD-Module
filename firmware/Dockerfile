# Reproducible ARM build for the Juxi USB2CANFD firmware.
#
# Build from the firmware/ directory (this file's parent):
#   docker build -f Dockerfile -t juxi-usb2canfd-firmware:local .
#
# The image bakes the identity-specific artifacts:
#   product (default) -> build/firmware.elf/.hex/.map
#   compat            -> build-compat/firmware-compat.elf/.hex/.map
# scripts/build_arm.sh copies them out with docker cp.
FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        gcc-arm-none-eabi \
        libnewlib-arm-none-eabi \
        make \
        ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /work

COPY Makefile ./
COPY Source ./Source

ARG IWDG=1
ARG USB_IDENTITY=product
ARG DEBUG_FREEZE=1

RUN rm -rf build build-compat \
    && make -j"$(nproc)" IWDG="${IWDG}" USB_IDENTITY="${USB_IDENTITY}" \
    DEBUG_FREEZE="${DEBUG_FREEZE}" \
    && if [ "${USB_IDENTITY}" = "compat" ]; then \
         test -f build-compat/firmware-compat.elf \
         && test -f build-compat/firmware-compat.hex \
         && test -f build-compat/firmware-compat.map; \
       else \
         test -f build/firmware.elf \
         && test -f build/firmware.hex \
         && test -f build/firmware.map; \
       fi

CMD ["/bin/sh"]
