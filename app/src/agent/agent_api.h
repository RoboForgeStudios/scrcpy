#ifndef SC_AGENT_API_H
#define SC_AGENT_API_H

#include "common.h"

#include <stdbool.h>
#include <stdint.h>

#include "agent/agent_clip_buffer.h"
#include "agent/agent_frame_store.h"
#include "agent/agent_hud.h"
#include "agent/agent_policy.h"
#include "controller.h"
#include "device_msg.h"
#include "util/net.h"
#include "util/thread.h"

struct sc_agent_api_params {
    const char *bind_spec;      // e.g. "127.0.0.1:27185" or "27185"
    const char *token;          // optional; random token generated if NULL
    const char *allow_packages; // optional comma-separated allowlist
    const char *deny_packages;  // optional comma-separated denylist
    const char *policy_file;    // optional path to policy.toml
    const char *serial;         // device serial for device.info
    struct sc_controller *controller;
};

struct sc_agent_api {
    struct sc_agent_frame_store frame_store;
    struct sc_agent_clip_buffer clip_buffer;
    struct sc_agent_hud hud;
    struct sc_agent_policy policy;
    struct sc_controller *controller;

    uint32_t bind_addr;
    uint16_t bind_port;
    char token[65];
    char serial[128];

    sc_socket listen_socket;
    sc_socket client_socket;
    sc_mutex send_mutex;
    sc_mutex state_mutex;
    sc_cond reply_cond;
    sc_thread thread;
    bool client_authed;
    bool paused_by_human;
    bool stopped;

    // Phase 2 device feedback state (protected by state_mutex)
    uint64_t next_seq;
    uint64_t last_ack_seq;
    bool last_ack_ok;
    uint64_t last_ack_ts_ns;

    uint64_t last_ui_req_id;
    uint8_t last_ui_flags;
    uint32_t last_ui_elapsed_ms;
    uint32_t last_ui_json_len;
    char *last_ui_json;

    char fg_package[256];
    char fg_activity[256];
};

void
sc_agent_api_on_device_msg(const struct sc_device_msg *msg, void *userdata);

void
sc_agent_api_human_takeover(void *userdata);

bool
sc_agent_api_init(struct sc_agent_api *api,
                  const struct sc_agent_api_params *params);

bool
sc_agent_api_start(struct sc_agent_api *api);

void
sc_agent_api_stop(struct sc_agent_api *api);

void
sc_agent_api_join(struct sc_agent_api *api);

void
sc_agent_api_destroy(struct sc_agent_api *api);

#endif
