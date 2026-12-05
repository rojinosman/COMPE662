/* One board's protocol state and the three functions main.c calls.
 *
 * State machine (ordinary nodes; the root is always CLUSTERHEAD of network 1):
 *
 *   UNREGISTERED --timer--> PROBING --listen or sweep found parent--> WAITING_FOR_JOIN_RESPONSE
 *        ^                    |                                              |
 *        |                    | no parent: listen, then probe if empty       | JOIN_RESP OK
 *        |                                                               v
 *        +---- join refused / retries used up / parent lost ---- REGISTERED (member N:1..253)
 *                                                                 or CLUSTERHEAD (N:254)
 *   REGISTERED --a new board joins through us, root gives it a network ID--> ROUTER
 *
 * Code map:  node.c       init, main dispatch, sending, rejoin
 *            discovery.c  HEARTBEAT listen, PROBE, power sweep, parent choice
 *            join.c       JOIN_REQ / JOIN_RESP / JOIN_ACK (joiner, cluster head)
 *            cluster.c    NETID_REQ / NETID_RESP (router, relays, root)
 *            data.c       sensor DATA, root bookkeeping and status print
 */

#ifndef NODE_H
#define NODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "address.h"
#include "app_config.h"
#include "message.h"

enum node_role {
    ROLE_ROOT = 1,
    ROLE_NODE = 2,
};

enum node_state {
    NODE_UNREGISTERED,
    NODE_PROBING,
    NODE_WAITING_FOR_JOIN_RESPONSE,
    NODE_REGISTERED,   /* Member of a cluster: sends DATA. */
    NODE_CLUSTERHEAD,  /* N:254: gives addresses N:1..N:253 to its members (and sends DATA). */
    NODE_ROUTER,       /* A member that links its cluster to a child cluster (and sends DATA). */
};

/* Radio details of a received frame (filled in by main.c). */
struct node_rx {
    uint16_t mac_source;       /* The neighbor that transmitted it (may be a relay). */
    bool mac_source_available; /* False while the sender has no short address yet. */
    int16_t rssi;
    bool rssi_available;
};

/* A neighbor heard during discovery. */
struct parent_candidate {
    bool valid;
    uint16_t address;
    uint16_t parent;
    uint8_t hop;
    int16_t rssi;           /* Weaker of the two directions. */
    bool rssi_available;
    uint8_t power_index;    /* Lowest power level where it qualified. */
    uint8_t reply_mask;     /* Bit n = answered probe n at this level. */
};

/* A router remembers which joiner a NETID_REQ was for, and every node that
 * relays the NETID_REQ up remembers which child it came from, so the root's
 * NETID_RESP can be sent back down the same way. Matched by the joiner's
 * uid + session + transaction (it has no address yet).
 */
struct join_route {
    bool used;
    uint64_t uid;
    uint32_t session;
    uint16_t transaction;
    uint16_t next_hop;      /* Child relay, or BROADCAST for a direct (unassigned) child. */
    uint64_t expires_ms;
};

/* "Network N is reached through neighbor next_hop." Set up when a NETID_RESP
 * travels down, so later packets for that cluster can follow it.
 */
struct network_route {
    bool used;
    uint8_t network;
    uint16_t next_hop;
};

/* Root only: one network ID it gave to a cluster head.
 *   FREE --NETID_REQ--> PENDING --JOIN_ACK from N:254--> ACTIVE --no DATA--> FREE
 */
struct network_record {
    enum address_state state;  /* Same three states as an address. */
    uint8_t network;
    uint16_t router;           /* Member that asked for it (the cluster head's parent). */
    uint16_t next_hop;         /* Neighbor of the root toward the router. */
    uint8_t hop;               /* The cluster head's distance from the root. */
    uint64_t uid;              /* Cluster head's board, boot and join attempt. */
    uint32_t session;
    uint16_t transaction;
    uint64_t deadline_ms;      /* PENDING: give up. ACTIVE: no DATA from the network since. */
    uint64_t next_response_ms;
    uint8_t responses;
};

/* A probe we will answer after a short random delay (avoids collisions). */
struct probe_reply {
    bool used;
    uint64_t uid;
    uint32_t session;
    uint16_t sequence;
    int16_t rssi;
    bool rssi_available;
    int16_t power_dbm;  /* Answer as loud as the probe was. */
    uint64_t due_ms;
};

struct node {
    enum node_role role;
    enum node_state state;
    uint64_t uid;
    uint32_t session;
    uint16_t address;
    uint16_t parent;
    uint8_t hop;
    uint64_t now_ms;

    /* Counters */
    uint16_t control_sequence;  /* Sequence for control messages. */
    uint16_t probe_sequence;    /* Sequence of the latest probe (replies must echo it). */
    uint16_t transaction;       /* Join attempt number; same for every retry. */
    uint16_t data_sequence;     /* Sensor sample number. */

    /* Discovery */
    uint8_t power_index;        /* Current level in the sweep. */
    uint8_t probes_at_power;
    bool discovery_listen;      /* True while the heartbeat listen window is open. */
    bool discovery_from_listen; /* Last parent was chosen from advertisements. */
    uint64_t next_probe_ms;
    uint64_t discovery_end_ms;  /* 0 = no listen/reply window open. */
    struct parent_candidate best;
    struct parent_candidate heard[NODE_CANDIDATE_CAPACITY]; /* Listen window or this power level. */
    int16_t uplink_power_dbm;   /* Power used for sends to the parent. */
    int16_t loud_child_dbm;     /* A far child needs us this loud... */
    uint64_t loud_child_until_ms; /* ...until this time (refreshed by its packets). */

    /* Joining */
    uint8_t join_attempts;
    uint64_t join_deadline_ms;

    /* Registered */
    uint8_t send_failures;      /* Consecutive sends to the parent with no radio ACK. */
    uint64_t parent_seen_ms;
    uint32_t parent_session;    /* Parent's session and join number, from its heartbeat. */
    uint16_t parent_transaction;/* If either changes, the parent rebooted or rejoined. */
    uint64_t next_data_ms;
    uint64_t next_heartbeat_ms;
    uint64_t next_status_ms;

    struct join_route routes[NODE_ROUTE_CAPACITY];
    struct network_route network_routes[NODE_NETWORK_ROUTE_CAPACITY];
    struct probe_reply replies[NODE_REPLY_CAPACITY];
    struct address_pool pool;   /* Root and cluster heads: addresses of our members. */

    /* Root only */
    struct network_record networks[NODE_NETWORK_CAPACITY]; /* Network IDs 2..17. */
    struct address_record remote[NODE_REMOTE_CAPACITY]; /* DATA bookkeeping, other clusters. */
};

int node_init(struct node *node, enum node_role role, uint64_t uid,
              uint32_t session, uint64_t now_ms);
/* Call often with the current uptime: runs every timer. */
void node_tick(struct node *node, uint64_t now_ms);
/* Call once per received frame. */
int node_receive(struct node *node, const uint8_t *data, size_t length,
                 const struct node_rx *rx, uint64_t now_ms);
const char *node_state_name(enum node_state state);

#endif
