/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 *
 * A full copy of the text of the CDDL should have accompanied this
 * source.  A copy of the CDDL is also available via the Internet at
 * http://www.illumos.org/license/CDDL.
 */

/*
 * Copyright 2026 Edgecast Cloud LLC.
 */

#ifndef _BOOT_H
#define	_BOOT_H

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

extern char *get_zcfg_var(const char *, const char *, const char *);
extern boolean_t is_env_true(const char *, const char *, const char *);
extern boolean_t is_env_string(const char *, const char *, const char *,
    const char *);
extern int add_arg(int *, char **, const char *);

#if defined(__aarch64__)
extern int arm64_check_config(void);
extern int arm64_add_machine(int *, char **);
#endif

#ifdef __cplusplus
}
#endif

#endif /* _BOOT_H */
