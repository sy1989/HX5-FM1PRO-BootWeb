/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _FLASHER_CORE_H
#define _FLASHER_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FLASHER_RECV_PORT 18089

#define FLASHER_STATE_OEM     0
#define FLASHER_STATE_PONWRT  1
#define FLASHER_STATE_BOOTWEB 2

struct flasher_config {
	char host[64];
	int port;
	char user[64];
	char pass[64];
	int verify_only;
	/* When nonzero, flasher_install_bootweb() writes BootWeb but does NOT
	 * reboot the device.  Caller must reboot / enter BootWeb manually. */
	int no_reboot;
	/* When nonzero, flasher_install_bootweb() passes --no-hook to ctl install,
	 * i.e. does NOT apply the bootzpon string-slot hook.  Default 0 (apply). */
	int no_hook;
};

struct flasher_callbacks {
	void *ctx;
	void (*log)(void *ctx, const char *utf8_line);
	void (*progress)(void *ctx, int percent, const char *utf8_stage);
};

/* Initialize/cleanup socket subsystem (WSAStartup on Windows, no-op on Linux). */
int flasher_net_init(void);
void flasher_net_cleanup(void);

/* Check current device mode (BootWeb / PonWrt / OEM Telnet), /proc/mtd, and owrt status.
 * Returns 0 on success (reachable), -1 on connection/protocol failure.
 * *out_state is set to FLASHER_STATE_* when reachable.
 */
int flasher_check_status(const struct flasher_config *cfg,
			 const struct flasher_callbacks *cb,
			 int *out_state);

/* Install BootWeb (mtd1 blk14-19 + mtd1 env) from OEM Telnet, then by default
 * reboots into BootWeb.  If cfg->no_reboot != 0 the install completes but the
 * device is left running the current system (caller reboots manually).
 * If cfg->verify_only != 0, pushes and CRC32-verifies BootWeb assets then cleans /tmp/
 * without modifying Flash or rebooting.
 * Returns 0 on success, -1 on failure.
 */
int flasher_install_bootweb(const struct flasher_config *cfg,
			    const struct flasher_callbacks *cb);

/* Reboot from OEM firmware (with BootWeb already installed) directly into BootWeb HTTP console. */
int flasher_enter_bootweb(const struct flasher_config *cfg,
			  const struct flasher_callbacks *cb);

/* Inspect / apply / revert the bootzpon Stage 2 string-slot hook
 * (mtd1 blk3/blk4, per-model offsets). Action is one of FLASHER_HOOK_CHECK /
 * APPLY / REVERT. Only the 16-byte slot + two u64 pointers are changed;
 * bootcmd stays OEM, env and all partitions are untouched; no reboot.
 * Must be run from the OEM/OpenWrt system (not the BootWeb console).
 * Returns 0 on success, -1 on failure. */
#define FLASHER_HOOK_CHECK  0
#define FLASHER_HOOK_APPLY  1
#define FLASHER_HOOK_REVERT 2

int flasher_bootzpon_hook(const struct flasher_config *cfg,
			 const struct flasher_callbacks *cb, int action);


#ifdef __cplusplus
}
#endif

#endif /* _FLASHER_CORE_H */
