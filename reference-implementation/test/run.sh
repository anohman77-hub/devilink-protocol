#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Andreas Öhman. See LICENSE.
#
# Builds and runs the PC test. Any C11 compiler; choose one with CC, e.g.
#   CC=clang sh run.sh
#   CC="zig cc" sh run.sh
# Arguments go to the test: the number of simulated days, 100 if none.
set -e
cd "$(dirname "$0")"
C=../components
${CC:-cc} -std=gnu11 -O2 -Wall -Istub -I$C/radio -I$C/radio/include -I$C/zwave \
    -I$C/zwave/include -I$C/zwnet/include -I$C/devilink/include -I$C/sniffer/include \
    -I$C/controller/include -o host_test host_test.c $C/radio/radio_chips.c \
    $C/zwave/zw_frame.c $C/zwave/zw_route.c $C/zwnet/zwnet_frames.c $C/zwnet/zwnet_routes.c \
    $C/devilink/devilink.c $C/sniffer/sniffer.c $C/controller/ctl_rules.c
./host_test "$@"
