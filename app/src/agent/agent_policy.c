#include "agent/agent_policy.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/log.h"

static void
free_list(char **list, size_t count) {
    if (!list) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        free(list[i]);
    }
    free(list);
}

static char *
dup_trimmed(const char *start, size_t len) {
    while (len > 0 && isspace((unsigned char) *start)) {
        ++start;
        --len;
    }
    while (len > 0 && isspace((unsigned char) start[len - 1])) {
        --len;
    }
    if (len == 0) {
        return NULL;
    }
    char *s = malloc(len + 1);
    if (!s) {
        LOG_OOM();
        return NULL;
    }
    memcpy(s, start, len);
    s[len] = '\0';
    return s;
}

static bool
append_csv(const char *csv, char ***io_list, size_t *io_count) {
    if (!csv || !*csv) {
        return true;
    }

    char **list = *io_list;
    size_t count = *io_count;
    size_t cap = count > 0 ? count + 8 : 8;

    if (!list) {
        list = malloc(cap * sizeof(*list));
        if (!list) {
            LOG_OOM();
            return false;
        }
    }

    const char *p = csv;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t) (comma - p) : strlen(p);
        char *item = dup_trimmed(p, len);
        if (item) {
            char **tmp = realloc(list, (count + 1) * sizeof(*list));
            if (!tmp) {
                LOG_OOM();
                free(item);
                *io_list = list;
                *io_count = count;
                return false;
            }
            list = tmp;
            list[count++] = item;
        }
        if (!comma) {
            break;
        }
        p = comma + 1;
    }

    *io_list = list;
    *io_count = count;
    return true;
}

static bool
match_pattern(const char *pattern, const char *value) {
    size_t plen = strlen(pattern);
    if (plen > 0 && pattern[plen - 1] == '*') {
        return strncmp(pattern, value, plen - 1) == 0;
    }
    return strcmp(pattern, value) == 0;
}

bool
sc_agent_policy_init(struct sc_agent_policy *policy,
                     const char *allow_csv,
                     const char *deny_csv) {
    memset(policy, 0, sizeof(*policy));

    if (!append_csv(allow_csv, &policy->allow_list, &policy->allow_count)) {
        return false;
    }
    if (!append_csv(deny_csv, &policy->deny_list, &policy->deny_count)) {
        sc_agent_policy_destroy(policy);
        return false;
    }
    return true;
}

static char *
strip_quotes(char *s) {
    while (*s && isspace((unsigned char) *s)) {
        ++s;
    }
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char) s[len - 1])) {
        s[--len] = '\0';
    }
    if (len >= 2 && ((s[0] == '"' && s[len - 1] == '"')
            || (s[0] == '\'' && s[len - 1] == '\''))) {
        s[len - 1] = '\0';
        ++s;
    }
    return s;
}

bool
sc_agent_policy_load_file(struct sc_agent_policy *policy, const char *path) {
    if (!path || !*path) {
        return false;
    }
    FILE *fp = fopen(path, "r");
    if (!fp) {
        LOGW("Agent policy file not found: %s", path);
        return false;
    }

    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        char *hash = strchr(line, '#');
        if (hash) {
            *hash = '\0';
        }
        char *eq = strchr(line, '=');
        if (!eq) {
            continue;
        }
        *eq = '\0';
        char *key = strip_quotes(line);
        char *val = strip_quotes(eq + 1);

        if (strcmp(key, "allow_packages") == 0) {
            append_csv(val, &policy->allow_list, &policy->allow_count);
        } else if (strcmp(key, "deny_packages") == 0) {
            append_csv(val, &policy->deny_list, &policy->deny_count);
        } else if (strcmp(key, "confirm_packages") == 0) {
            append_csv(val, &policy->confirm_list, &policy->confirm_count);
        } else if (strcmp(key, "max_actions_per_minute") == 0) {
            policy->max_actions_per_minute = (uint32_t) strtoul(val, NULL, 10);
        }
    }

    fclose(fp);
    LOGI("Agent policy loaded from %s (allow=%u deny=%u confirm=%u rpm=%u)",
         path, (unsigned) policy->allow_count, (unsigned) policy->deny_count,
         (unsigned) policy->confirm_count, (unsigned) policy->max_actions_per_minute);
    return true;
}

void
sc_agent_policy_destroy(struct sc_agent_policy *policy) {
    free_list(policy->allow_list, policy->allow_count);
    free_list(policy->deny_list, policy->deny_count);
    free_list(policy->confirm_list, policy->confirm_count);
    memset(policy, 0, sizeof(*policy));
}

bool
sc_agent_policy_is_package_allowed(const struct sc_agent_policy *policy,
                                   const char *package_name) {
    if (!package_name || !*package_name) {
        return false;
    }

    for (size_t i = 0; i < policy->deny_count; ++i) {
        if (match_pattern(policy->deny_list[i], package_name)) {
            return false;
        }
    }

    if (policy->allow_count > 0) {
        for (size_t i = 0; i < policy->allow_count; ++i) {
            if (match_pattern(policy->allow_list[i], package_name)) {
                return true;
            }
        }
        return false;
    }

    return true;
}

bool
sc_agent_policy_needs_confirm(const struct sc_agent_policy *policy,
                              const char *package_name) {
    if (!package_name || !*package_name) {
        return false;
    }
    for (size_t i = 0; i < policy->confirm_count; ++i) {
        if (match_pattern(policy->confirm_list[i], package_name)) {
            return true;
        }
    }
    return false;
}

bool
sc_agent_policy_check_rate_limit(struct sc_agent_policy *policy) {
    if (policy->max_actions_per_minute == 0) {
        return true;
    }

    sc_tick now = sc_tick_now();
    sc_tick cutoff = now - SC_TICK_FROM_SEC(60);

    // Count recent actions within the last 60s
    uint32_t recent = 0;
    for (size_t i = 0; i < policy->action_count; ++i) {
        if (policy->action_ticks[i] >= cutoff) {
            recent++;
        }
    }
    if (recent >= policy->max_actions_per_minute) {
        return false;
    }

    policy->action_ticks[policy->action_head] = now;
    policy->action_head = (policy->action_head + 1) % SC_AGENT_POLICY_RATE_WINDOW_CAP;
    if (policy->action_count < SC_AGENT_POLICY_RATE_WINDOW_CAP) {
        policy->action_count++;
    }
    return true;
}
