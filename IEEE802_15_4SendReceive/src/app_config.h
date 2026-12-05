/* All tunable settings in one place: radio, discovery, timers, table sizes. */

#ifndef APP_CONFIG_H
#define APP_CONFIG_H

/* ---- Radio (every board must match, and the sniffer too) ---- */
#define IEEE802154_CHANNEL 15
#define IEEE802154_PAN_ID 0x1234
#ifndef IEEE802154_TX_POWER_DBM
#define IEEE802154_TX_POWER_DBM (-4) /* Desk cap: heartbeats, DATA, max probe. */
#endif

/* ---- Discovery ----
 * A new or rejoining board first listens NODE_LISTEN_MS for periodic HEARTBEAT
 * advertisements (address, hop, transmit power). Neighbors already on the tree
 * broadcast every NODE_HEARTBEAT_MS, so a quiet listen can pick a parent with
 * the usual comparison rules and skip the PROBE sweep.
 * If nobody qualifies, the board raises transmit power on the existing rungs
 * below. If the listen window hears nobody, it falls back to a full sweep so a
 * board with no network still searches (Test 6: no root, never DATA).
 *
 * Sweep: probe at each power, lowest first, NODE_PROBES_PER_POWER times.
 * A neighbor qualifies at a power when it answered at least
 * NODE_MIN_PROBE_REPLIES of those probes with RSSI >= NODE_MIN_RSSI_DBM.
 * The same floor applies to heartbeat-first listen and to every sweep rung.
 * Transmit power is capped at IEEE802154_TX_POWER_DBM (-4 dBm): no 0/+4/+8 dBm
 * shouting, so a board about a foot away still clears NODE_MIN_RSSI_DBM (-60)
 * while across-the-desk / room-scale links fall through the floor. Cluster
 * tests then use physical 1 ft spacing (joiner next to a member, farther from
 * the root) without NODE_TEST_HIDE_ROOT.
 * Desk calibration 2026-12-04 at 0 dBm: RSSI median -55, typical -29..-56,
 * close placement -46..-58, across-desk tail -62..-70. At -4 dBm those 1 ft
 * links sit around -50..-62 and still pass -60; the far tail does not.
 * After the whole sweep the best qualified neighbor becomes the parent.
 */
#define NODE_LISTEN_MS 2000 /* Hear ~two 1 s heartbeats before probing. */
#ifndef NODE_DISCOVERY_POWERS_DBM
#define NODE_DISCOVERY_POWERS_DBM {-20, -16, -12, -8, -4}
#endif
#ifndef NODE_PROBES_PER_POWER
#define NODE_PROBES_PER_POWER 3
#endif
#ifndef NODE_MIN_PROBE_REPLIES
#define NODE_MIN_PROBE_REPLIES 2
#endif
/* Parent-select / hear floor. Override with -DNODE_MIN_RSSI_DBM=... */
#ifndef NODE_MIN_RSSI_DBM
#define NODE_MIN_RSSI_DBM (-60)
#endif
#define NODE_MIN_DISCOVERY_RSSI_DBM NODE_MIN_RSSI_DBM
/* When to hop instead of taking the neighbor with fewer hops (usually the root):
 * - its link is better than NODE_HOP_RSSI_DBM (estimated at the TX cap): take it;
 * - otherwise take it unless it needs more than NODE_HOP_POWER_MARGIN_DB extra
 *   transmit power. With 4 dB steps: one step more -> take it; two or more -> hop.
 */
#ifndef NODE_HOP_RSSI_DBM
#define NODE_HOP_RSSI_DBM (-60)
#endif
#ifndef NODE_HOP_POWER_MARGIN_DB
#define NODE_HOP_POWER_MARGIN_DB 5
#endif
#define NODE_CANDIDATE_CAPACITY 16  /* Neighbors remembered per power level. */
#define NODE_PROBE_INTERVAL_MS 1200 /* Time between probes (plus up to 300 ms jitter). */
#define NODE_DISCOVERY_WINDOW_MS 350 /* How long heartbeats are accepted after a probe. */

/* ---- Joining ---- */
#define NODE_JOIN_RETRY_MS 1000     /* Resend JOIN_REQ if no JOIN_RESP by then. */
#define NODE_JOIN_ATTEMPTS 6        /* Then give up and probe again. */
#define NODE_PENDING_MS 10000       /* Cluster head (or root, for a network ID) frees an un-ACKed one. */
#define NODE_RESPONSE_RETRY_MS 1000 /* JOIN_RESP / NETID_RESP resent while waiting for ACK. */
#define NODE_RESPONSE_ATTEMPTS 8

/* ---- Registered operation ---- */
#define NODE_DATA_MS 1000           /* Sensor reading period. */
#define NODE_HEARTBEAT_MS 1000      /* Parent "I'm alive" broadcast period. */
#define NODE_PARENT_TIMEOUT_MS 4500 /* No heartbeat from parent this long -> rejoin. */
#define NODE_LOUD_CHILD_MS 5000  /* Parent stays loud this long after a loud child's packet. */
#define NODE_SEND_FAILURE_LIMIT 3   /* This many unACKed sends to the parent -> rejoin. */
#define NODE_ACTIVE_TIMEOUT_MS 16000 /* Address / network ID freed with no DATA this long. */
#define NODE_ROOT_STATUS_MS 5000    /* Root prints its table this often. */

/* ---- Limits ---- */
#define NODE_MAX_HOPS 16
#define NODE_ROUTE_CAPACITY 16      /* Routers and relays: pending NETID requests. */
#define NODE_ROUTE_MS 20000
#define NODE_NETWORK_CAPACITY 16    /* Root: network IDs 2..17 it can give to cluster heads. */
#define NODE_NETWORK_ROUTE_CAPACITY 16 /* "Network N is down this way" entries. */
#define NODE_REMOTE_CAPACITY 32     /* Root: nodes in other clusters it tracks DATA for. */
#define NODE_REPLY_CAPACITY 8       /* Probe replies waiting for their jitter delay. */
#define NODE_LOOP_MS 20             /* Main loop waits this long for a packet. */
#define RX_QUEUE_DEPTH 16

/* ---- Clusters ----
 * A cluster head (the root, or any N:254) takes at most this many members.
 * When full it stops answering probes and refuses JOIN_REQs, so new boards
 * join through a member, which then asks the root for a new network ID.
 * Test 9 builds with NODE_TEST_CLUSTER_LIMIT=2.
 */
#ifndef NODE_TEST_CLUSTER_LIMIT
#define NODE_TEST_CLUSTER_LIMIT 0
#endif
#if NODE_TEST_CLUSTER_LIMIT > 0
#define NODE_CLUSTER_MAX_MEMBERS NODE_TEST_CLUSTER_LIMIT
#else
#define NODE_CLUSTER_MAX_MEMBERS 253
#endif

/* ---- Fault injection for the required tests (0 = off) ----
 * NODE_TEST_DROP_TYPE/COUNT: pretend the first COUNT sends of that type were lost.
 * NODE_TEST_INVALID_PROBES: send this many probes with a bad signature/version first.
 * NODE_TEST_HIDE_ROOT: ignore the root's radio so this node must use a relay.
 * NODE_TEST_CLUSTER_LIMIT: see "Clusters" above.
 */
#ifndef NODE_TEST_DROP_TYPE
#define NODE_TEST_DROP_TYPE 0
#endif
#ifndef NODE_TEST_DROP_COUNT
#define NODE_TEST_DROP_COUNT 0
#endif
#ifndef NODE_TEST_INVALID_PROBES
#define NODE_TEST_INVALID_PROBES 0
#endif
#ifndef NODE_TEST_HIDE_ROOT
#define NODE_TEST_HIDE_ROOT 0
#endif

#endif
