/*
    Stride is licensed under the terms of the GNU Affero General Public License
   version 3.

    Copyright (C) 2022-2026 Andres Cabrera
    All rights reserved.
*/

/* The table of domains a compiled Stride program exports, so a runtime can
 * run any program without knowing its domain names.
 *
 * StrideEnvironment::emitDomainTable() adds two symbols to the program:
 *
 *   const StrideDomainInfo stride_program_domains[];
 *   const uint32_t stride_program_domain_count;
 *
 * One entry per domain a host or driver runs: domains whose functions take at
 * most a state block. Subdomains that their parent's process calls
 * (preSubdomains, postSubdomains, rate-divided children) are not listed.
 *
 * Every function takes the domain's state block, even for a domain without
 * state (state_size 0), where the pointer is ignored and may be NULL. A
 * function the program does not have is NULL.
 *
 * Plain C, no other dependencies: firmware runtimes, RTOS ports and host
 * applications include it the same way.
 */

#ifndef STRIDE_DOMAIN_TABLE_H
#define STRIDE_DOMAIN_TABLE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* _domainDefinition's execution (library/1.0/Domain.stride, _DomainExecution) */
enum {
  STRIDE_EXECUTION_COOPERATIVE = 0,
  STRIDE_EXECUTION_INTERRUPT = 1,
  STRIDE_EXECUTION_THREAD = 2,
  STRIDE_EXECUTION_INLINE = 3,
  STRIDE_EXECUTION_HARDWARE = 4
};

typedef void (*StrideDomainFunction)(void *state);

/* A value the program gives one of a domain's runtime settings
   (domainSettings): the runtime hands it to the domain's driver
   (configure) before the domain first starts. */
typedef struct StrideDomainSetting {
  const char *name; /* the resourceConfiguration's, such as "_AudioBufferSize" */
  double value;
} StrideDomainSetting;

typedef struct StrideDomainInfo {
  const char *name;
  const char *parent; /* parentDomain, NULL at the top */
  const char *driver; /* what runs it (_domainDefinition's driver), NULL when
                         the host steps it itself */
  /* The rate the domain starts with, in ticks per second: the compiled
     default. A domain whose rate is a runtime setting (rate_setting) can run
     at another rate after DomainConfigure and a restart; ask the runtime for
     the current one (stride_host_domain_rate). -1: one-shot (process once,
     after init). 0: as often as possible. NaN: no rate (asynchronous, run by
     its trigger). */
  double default_rate;
  int32_t execution;    /* STRIDE_EXECUTION_* */
  uint32_t state_size;  /* bytes to allocate, 0 without state */
  uint32_t state_align; /* alignment of the state block */
  StrideDomainFunction load;    /* onLoad streams, once per program */
  StrideDomainFunction init;    /* load (once), onInit, then reset */
  StrideDomainFunction reset;   /* defaults, then onReset streams */
  StrideDomainFunction process; /* one tick */
  StrideDomainFunction stop;    /* onStop streams, before the driver stops */
  /* A domain whose rate is a runtime setting (rate: _AudioDeviceRate, a
     resourceConfiguration with runtime: on): the setting's name, and the
     variable its code reads the rate from. A runtime writes the setting's
     value there, before reset. For a domain that runs a subdomain in a loop
     (an audio block domain and its sample domain), they are the subdomain's:
     the variable holds the sample rate, not the block rate. NULL when no
     rate is a runtime setting. */
  const char *rate_setting;
  double *rate_variable;
  /* The values domainSettings give the domain's runtime settings, including
     those of subdomains its process runs; NULL and 0 when there are none. */
  const StrideDomainSetting *settings;
  uint32_t setting_count;
} StrideDomainInfo;

#ifdef __cplusplus
}
#endif

#endif /* STRIDE_DOMAIN_TABLE_H */
