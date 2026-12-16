/* SPDX-License-Identifier: GPL-2.0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flasher_core.h"

static void cli_log(void *ctx, const char *line)
{
	(void)ctx;
	printf("%s\n", line);
	fflush(stdout);
}

static void cli_prog(void *ctx, int pct, const char *stage)
{
	(void)ctx;
	printf("[%3d%%] %s\n", pct, stage);
	fflush(stdout);
}

int main(int argc, char **argv)
{
	struct flasher_config cfg;
	struct flasher_callbacks cb;
	int rc = 1, state = 0;
	int no_reboot = 0, no_hook = 0, positional = 0, i;

	if (argc < 2) {
		fprintf(stderr, "Usage: %s <status|verify-upload|install|bootweb|check-hook|apply-hook|revert-hook> [host] [port] [--no-reboot] [--no-hook]\n", argv[0]);
		fprintf(stderr, "  --no-reboot  install only: write BootWeb but leave the device running.\n");
		fprintf(stderr, "  --no-hook    install only: do NOT apply the saveenv->run sv patch.\n");
		fprintf(stderr, "  check-hook   report whether the saveenv patch is applied (read only).\n");
		fprintf(stderr, "  apply-hook   apply only the saveenv->run sv patch (no env/partition/reboot).\n");
		fprintf(stderr, "  revert-hook  undo only the saveenv->run sv patch (no env/partition/reboot).\n");
		return 2;
	}

	memset(&cfg, 0, sizeof(cfg));
	snprintf(cfg.host, sizeof(cfg.host), "%s", "192.168.1.1");
	cfg.port = 23;
	/* Parse [host] [port] plus the optional --no-reboot flag in any order. */
	for (i = 2; i < argc; i++) {
		if (strcmp(argv[i], "--no-reboot") == 0) {
			no_reboot = 1;
		} else if (strcmp(argv[i], "--no-hook") == 0) {
			no_hook = 1;
		} else if (positional == 0) {
			snprintf(cfg.host, sizeof(cfg.host), "%s", argv[i]);
			positional = 1;
		} else if (positional == 1) {
			cfg.port = atoi(argv[i]);
			positional = 2;
		}
	}
	if (cfg.port <= 0)
		cfg.port = 23;
	cfg.no_reboot = no_reboot;
	cfg.no_hook = no_hook;
	snprintf(cfg.user, sizeof(cfg.user), "root");
	snprintf(cfg.pass, sizeof(cfg.pass), "Zte521");

	cb.ctx = NULL;
	cb.log = cli_log;
	cb.progress = cli_prog;

	flasher_net_init();

	if (strcmp(argv[1], "status") == 0) {
		rc = flasher_check_status(&cfg, &cb, &state);
		printf("SUMMARY state=%d rc=%d\n", state, rc);
	} else if (strcmp(argv[1], "verify-upload") == 0) {
		cfg.verify_only = 1;
		rc = flasher_install_bootweb(&cfg, &cb);
	} else if (strcmp(argv[1], "install") == 0) {
		cfg.verify_only = 0;
		rc = flasher_install_bootweb(&cfg, &cb);
	} else if (strcmp(argv[1], "bootweb") == 0) {
		rc = flasher_enter_bootweb(&cfg, &cb);
	} else if (strcmp(argv[1], "check-hook") == 0) {
		rc = flasher_saveenv_hook(&cfg, &cb, FLASHER_HOOK_CHECK);
	} else if (strcmp(argv[1], "apply-hook") == 0) {
		rc = flasher_saveenv_hook(&cfg, &cb, FLASHER_HOOK_APPLY);
	} else if (strcmp(argv[1], "revert-hook") == 0) {
		rc = flasher_saveenv_hook(&cfg, &cb, FLASHER_HOOK_REVERT);
	} else {
		fprintf(stderr, "Invalid arguments.\n");
		rc = 2;
	}

	flasher_net_cleanup();
	return rc == 0 ? 0 : 1;
}
