#ifndef SC_AGENT_POLICY_H
#define SC_AGENT_POLICY_H

#include "common.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "util/tick.h"

#define SC_AGENT_POLICY_RATE_WINDOW_CAP 512

struct sc_agent_policy {
    char **allow_list;
    size_t allow_count;
    char **deny_list;
    size_t deny_count;
    char **confirm_list;
    size_t confirm_count;

    uint32_t max_actions_per_minute; // 0 = unlimited
    sc_tick action_ticks[SC_AGENT_POLICY_RATE_WINDOW_CAP];
    size_t action_head;
    size_t action_count;
};

/**
 * Initialize package policy from optional comma-separated lists.
 * Patterns support exact match or trailing '*' prefix wildcard.
 */
bool
sc_agent_policy_init(struct sc_agent_policy *policy,
                     const char *allow_csv,
                     const char *deny_csv);

/**
 * Optionally load/merge rules from a simple TOML file:
 *   allow_packages = "com.example.*,com.android.settings"
 *   deny_packages = "com.bank.*"
 *   confirm_packages = "com.android.vending,com.wallet.*"
 *   max_actions_per_minute = 120
 */
bool
sc_agent_policy_load_file(struct sc_agent_policy *policy, const char *path);

void
sc_agent_policy_destroy(struct sc_agent_policy *policy);

bool
sc_agent_policy_is_package_allowed(const struct sc_agent_policy *policy,
                                   const char *package_name);

bool
sc_agent_policy_needs_confirm(const struct sc_agent_policy *policy,
                              const char *package_name);

/**
 * Check and record one agent action against max_actions_per_minute.
 * Returns true if allowed, false if rate-limited.
 */
bool
sc_agent_policy_check_rate_limit(struct sc_agent_policy *policy);

#endif
