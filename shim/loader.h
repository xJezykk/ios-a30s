#pragma once
#include "a30s.h"

/*
 * Stage an XNU payload (mkpayload.py output), A30s edition. After
 * staging, the shim probes the cluster-0 A73 and transfers XNU control
 * there only when MIDR, MPIDR, and 16K-granule checks pass. On a
 * staging failure it returns a diagnostic string and the P1 probe runs.
 */
const char *loader_boot(uint64_t dtb);
