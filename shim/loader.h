#pragma once
#include "a30s.h"

/*
 * P2.2: stage an XNU payload (mkpayload.py output), A30s edition.
 * Stage 2 does not jump into XNU: after staging the payload it probes
 * A53 witness + A73 registers and halts on the results screen. On a
 * staging failure it returns a static diagnostic string and the P1
 * probe continues.
 */
const char *loader_boot(uint64_t dtb);
