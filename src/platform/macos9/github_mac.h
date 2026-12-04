/* Direct GitHub Issues REST API uploader for Help -> Report a Problem.
 *
 * Posts the full bug report (up to 64 KB) directly to
 * https://api.github.com/repos/Destiouj/milla-v/issues over HTTPS TLS 1.3
 * without loading GitHub's heavy React web UI, making issue reporting on
 * real Mac OS 9 G3 hardware nearly instant. */
#ifndef AURA_MACOS9_GITHUB_MAC_H
#define AURA_MACOS9_GITHUB_MAC_H

#include <stdbool.h>
#include <stddef.h>

/* Prompts for GitHub token (once, saved in github.token; hold Option to
 * replace), issue title, and optional summary, then POSTs the full report
 * directly to Destiouj/milla-v via the GitHub REST API. */
void mac_github_post_issue(const char *suggested_title, const char *report, size_t report_len);

/* Drives deferred result alerts from main.c idle_all(). */
void mac_github_idle(void);

/* True while an issue POST is in flight. */
bool mac_github_busy(void);

#endif
