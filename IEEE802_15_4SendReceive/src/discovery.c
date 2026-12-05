/* Discovery: listen for HEARTBEAT advertisements, then PROBE / power sweep,
 * and choosing a parent.
 *
 * Joining node                          Registered neighbors (root or nodes)
 *   listen ~2 s for HEARTBEAT  <-------  broadcast HEARTBEAT every 1 s
 *                                        (address, hop, transmit power)
 *   if a neighbor qualifies: pick it (no sweep)
 *   if heard but none qualified: raise TX power on the existing sweep rungs
 *   if nobody heard:
 *   PROBE at -20 dBm  (x3)   ------->   reply with HEARTBEAT (hop, parent, probe RSSI)
 *   PROBE at -16 dBm  (x3)   ------->   ...
 *   ...up to +8 dBm
 *   pick the best neighbor heard, then start joining (join.c)
 *
 * Why listen first? Neighbors already on the tree advertise every second, so a
 * new or rejoining board can join them without the full -20..+8 dBm sweep.
 * Why sweep? A quiet channel (Test 6, no root) still has to search, and a
 * neighbor that answers at low power can be used at low power later.
 */

#include "node_internal.h"

#include <errno.h>
#include <string.h>

static const int16_t powers[] = NODE_DISCOVERY_POWERS_DBM;
#define POWER_COUNT (sizeof(powers) / sizeof(powers[0]))

_Static_assert(NODE_PROBES_PER_POWER >= 1 && NODE_PROBES_PER_POWER <= 8,
               "reply_mask has 8 bits");
_Static_assert(NODE_MIN_PROBE_REPLIES >= 1 && NODE_MIN_PROBE_REPLIES <= NODE_PROBES_PER_POWER,
               "cannot require more replies than probes");

/* ---------- Joining-node side ---------- */

static void send_probe(struct node *node)
{
    struct message probe = new_message(node, MESSAGE_PROBE);

    probe.source = UNASSIGNED_ADDRESS;
    probe.destination = BROADCAST_ADDRESS;
    probe.parent = UNASSIGNED_ADDRESS;
    probe.assigned = UNASSIGNED_ADDRESS;
    probe.transaction = 0;
    node->probe_sequence = probe.sequence;
    node->probes_at_power++;
    node->discovery_end_ms = node->now_ms + NODE_DISCOVERY_WINDOW_MS;
    node->next_probe_ms = node->now_ms + NODE_PROBE_INTERVAL_MS + jitter(node, 300);
    node_log(node, "DISCOVERY_PROBE power_dbm=%d attempt=%u/%u seq=%u",
             (int)powers[node->power_index], (unsigned int)node->probes_at_power,
             (unsigned int)NODE_PROBES_PER_POWER, (unsigned int)probe.sequence);
    (void)send_message(node, &probe, BROADCAST_ADDRESS);
}

/* Map a neighbor's advertised tx_dbm onto the lowest sweep rung that
 * already covers that power (they reached us at this loudness).
 */
static uint8_t power_index_for_dbm(int16_t dbm)
{
    uint8_t best = 0;

    for (size_t i = 0; i < POWER_COUNT; i++) {
        if (powers[i] <= dbm) {
            best = (uint8_t)i;
        }
    }
    return best;
}

static bool heard_neighbor(const struct node *node)
{
    for (size_t i = 0; i < NODE_CANDIDATE_CAPACITY; i++) {
        if (node->heard[i].valid) {
            return true;
        }
    }
    return false;
}

/* Next sweep rung above the loudest advertisement we heard. */
static uint8_t raise_power_index(const struct node *node)
{
    uint8_t idx = 0;

    for (size_t i = 0; i < NODE_CANDIDATE_CAPACITY; i++) {
        if (node->heard[i].valid && node->heard[i].power_index > idx) {
            idx = node->heard[i].power_index;
        }
    }
    return idx + 1u < POWER_COUNT ? (uint8_t)(idx + 1u) : idx;
}

static void listen_start(struct node *node)
{
    node->power_index = 0;
    node->probes_at_power = 0;
    node->discovery_listen = true;
    node->best.valid = false;
    memset(node->heard, 0, sizeof(node->heard));
    node->discovery_end_ms = node->now_ms + NODE_LISTEN_MS;
    node->next_probe_ms = node->discovery_end_ms;
    node_log(node, "DISCOVERY_LISTEN window_ms=%u", (unsigned int)NODE_LISTEN_MS);
}

static void sweep_start(struct node *node, uint8_t power_index, const char *reason)
{
    node->power_index = power_index;
    node->probes_at_power = 0;
    node->discovery_listen = false;
    node->best.valid = false;
    memset(node->heard, 0, sizeof(node->heard));
    node->discovery_end_ms = 0;
    node->next_probe_ms = node->now_ms;
    node_log(node, "DISCOVERY_SWEEP reason=%s power_dbm=%d", reason,
             (int)powers[node->power_index]);
    send_probe(node);
}

void discovery_start(struct node *node)
{
    node_log(node, "DISCOVERY_START levels=%u probes_per_power=%u listen_ms=%u",
             (unsigned int)POWER_COUNT, (unsigned int)NODE_PROBES_PER_POWER,
             (unsigned int)NODE_LISTEN_MS);
    /* A listen-picked parent that then refused the join is still advertising
     * (a full cluster head stays quiet only for PROBEs). Skip listen and sweep
     * so a member can answer instead.
     */
    if (node->discovery_from_listen && node->parent_seen_ms == 0) {
        node->discovery_from_listen = false;
        sweep_start(node, 0, "listen_join_failed");
        return;
    }
    node->discovery_from_listen = false;
    listen_start(node);
}

/* A strong link is one at NODE_MIN_DISCOVERY_RSSI_DBM (-80) or better. */
static bool strong_link(const struct parent_candidate *c)
{
    return c->rssi_available && c->rssi >= NODE_MIN_DISCOVERY_RSSI_DBM;
}

/* RSSI rises about 1 dB for each extra 1 dB of transmit power, so this
 * estimates what the link to c would read at normal power (0 dBm).
 */
static int normal_power_rssi(const struct parent_candidate *c)
{
    return c->rssi + (IEEE802154_TX_POWER_DBM - powers[c->power_index]);
}

/* Is the link to "preferred" good enough to take it over "other"?
 * Yes if it is better than NODE_HOP_RSSI_DBM (estimated at 0 dBm), or if it
 * needs at most NODE_HOP_POWER_MARGIN_DB more transmit power than "other".
 */
static bool worth_taking(const struct parent_candidate *preferred,
                         const struct parent_candidate *other)
{
    int extra_db = powers[preferred->power_index] - powers[other->power_index];
    return normal_power_rssi(preferred) > NODE_HOP_RSSI_DBM ||
           extra_db <= NODE_HOP_POWER_MARGIN_DB;
}

/* The root (1:254) and every N:254 give out addresses. Joining anyone else
 * starts a new cluster.
 */
static bool is_clusterhead_address(uint16_t address)
{
    return ADDRESS_NODE(address) == CLUSTERHEAD_NODE;
}

/* Is a a better parent than b?
 *  1. A strong link beats a weak one (weak links are a last resort).
 *  2. A cluster head beats an ordinary member if its link is worth taking,
 *     because joining a member starts a new cluster. So a board next to an
 *     existing cluster joins it instead of making cluster heads everywhere.
 *  3. Fewer hops wins if its link is worth taking; otherwise we hop.
 *  4. Then lower power, stronger RSSI, lower address.
 * (A full cluster head doesn't answer probes, so one that answered has room.)
 */
static bool better_parent(const struct parent_candidate *a, const struct parent_candidate *b)
{
    if (!b->valid) {
        return true;
    }
    if (strong_link(a) != strong_link(b)) {
        return strong_link(a);
    }
    bool a_head = is_clusterhead_address(a->address);
    if (a_head != is_clusterhead_address(b->address)) {
        const struct parent_candidate *head = a_head ? a : b;
        const struct parent_candidate *member = a_head ? b : a;
        return (a == head) == worth_taking(head, member);
    }
    if (a->hop != b->hop) {
        const struct parent_candidate *nearer = a->hop < b->hop ? a : b;
        const struct parent_candidate *farther = a->hop < b->hop ? b : a;
        return (a == nearer) == worth_taking(nearer, farther);
    }
    if (a->power_index != b->power_index) {
        return a->power_index < b->power_index;
    }
    if (a->rssi_available != b->rssi_available) {
        return a->rssi_available;
    }
    if (a->rssi_available && a->rssi != b->rssi) {
        return a->rssi > b->rssi; /* -40 dBm is stronger than -70 dBm. */
    }
    return a->address < b->address;
}

static unsigned int count_bits(uint8_t mask)
{
    unsigned int count = 0;
    for (; mask != 0; mask >>= 1) {
        count += mask & 1u;
    }
    return count;
}

/* End of one power level: promote every neighbor that qualified. At full
 * power the RSSI limit is dropped, so a weak but working link still joins.
 */
static void finish_power_level(struct node *node)
{
    bool last_level = node->power_index + 1u == POWER_COUNT;

    for (size_t i = 0; i < NODE_CANDIDATE_CAPACITY; i++) {
        struct parent_candidate *c = &node->heard[i];
        bool strong = strong_link(c);
        if (c->valid && count_bits(c->reply_mask) >= NODE_MIN_PROBE_REPLIES &&
            (strong || last_level) && better_parent(c, &node->best)) {
            node->best = *c;
            node_log(node, "CANDIDATE parent=%u:%u hop=%u rssi=%d tested_dbm=%d replies=%u",
                     c->address >> 8, c->address & 0xffu, (unsigned int)c->hop,
                     (int)c->rssi, (int)powers[c->power_index], count_bits(c->reply_mask));
        }
    }
}

/* End of the heartbeat listen window: promote every strong advertisement.
 * Weak links wait for the sweep (its last rung still accepts them).
 */
static void finish_listen(struct node *node)
{
    for (size_t i = 0; i < NODE_CANDIDATE_CAPACITY; i++) {
        struct parent_candidate *c = &node->heard[i];
        if (c->valid && strong_link(c) && better_parent(c, &node->best)) {
            node->best = *c;
            node_log(node, "CANDIDATE parent=%u:%u hop=%u rssi=%d tested_dbm=%d replies=%u",
                     c->address >> 8, c->address & 0xffu, (unsigned int)c->hop,
                     (int)c->rssi, (int)powers[c->power_index], count_bits(c->reply_mask));
        }
    }
}

/* Sweep finished: use the best neighbor. Uplink power is one level above the
 * level where it qualified, as a safety margin.
 */
static void choose_parent(struct node *node)
{
    size_t level = node->best.power_index + 1u < POWER_COUNT
                       ? node->best.power_index + 1u : node->best.power_index;

    node->parent = node->best.address;
    node->hop = (uint8_t)(node->best.hop + 1u);
    node->uplink_power_dbm = powers[level];
    node_log(node, "PARENT_SELECTED parent=%u:%u hop=%u tested_dbm=%d uplink_dbm=%d",
             node->parent >> 8, node->parent & 0xffu, (unsigned int)node->hop,
             (int)powers[node->best.power_index], (int)node->uplink_power_dbm);
    join_start(node);
}

void discovery_tick(struct node *node)
{
    if (node->discovery_end_ms != 0 && node->now_ms >= node->discovery_end_ms) {
        node->discovery_end_ms = 0; /* Listen or probe-reply window closed. */
        if (node->discovery_listen) {
            node->discovery_listen = false;
            finish_listen(node);
            if (node->best.valid) {
                node->discovery_from_listen = true;
                choose_parent(node);
                return;
            }
            if (heard_neighbor(node)) {
                sweep_start(node, raise_power_index(node), "raise_power");
            } else {
                node_log(node, "DISCOVERY_LISTEN_EMPTY");
                sweep_start(node, 0, "listen_empty");
            }
            return;
        }
        if (node->probes_at_power == NODE_PROBES_PER_POWER) {
            finish_power_level(node);
            if (node->power_index + 1u < POWER_COUNT) {
                node->power_index++;            /* Next, higher power. */
                node->probes_at_power = 0;
                memset(node->heard, 0, sizeof(node->heard));
            } else if (node->best.valid) {
                node->discovery_from_listen = false;
                choose_parent(node);
                return;
            } else {
                node_log(node, "DISCOVERY_EMPTY retry_after_ms=%u",
                         (unsigned int)NODE_LISTEN_MS);
                listen_start(node); /* Try advertisements again before another sweep. */
                return;
            }
        }
    }
    if (node->discovery_end_ms == 0 && node->now_ms >= node->next_probe_ms) {
        send_probe(node);
    }
}

/* Record a HEARTBEAT that answered our current probe. */
static int record_reply(struct node *node, const struct message *message,
                        const struct node_rx *rx)
{
    struct parent_candidate *slot = NULL;
    uint8_t bit = (uint8_t)(1u << (node->probes_at_power - 1u));
    bool reported = (message->flags & MESSAGE_FLAG_RSSI_VALID) != 0;
    int16_t rssi = 0;

    /* Use the weaker direction: what we measured, or what the neighbor measured. */
    if (rx->rssi_available) {
        rssi = rx->rssi;
    }
    if (reported && (!rx->rssi_available || message->link_rssi < rssi)) {
        rssi = message->link_rssi;
    }

    for (size_t i = 0; i < NODE_CANDIDATE_CAPACITY; i++) {
        if (node->heard[i].valid && node->heard[i].address == message->source) {
            slot = &node->heard[i];
            break;
        }
        if (!node->heard[i].valid && slot == NULL) {
            slot = &node->heard[i];
        }
    }
    if (slot == NULL) {
        return -ENOSPC;
    }
    if (!slot->valid) {
        slot->valid = true;
        slot->address = message->source;
        slot->rssi = rssi;
        slot->rssi_available = rx->rssi_available || reported;
    }
    slot->parent = message->parent;
    slot->hop = message->hop;
    slot->power_index = node->power_index;
    slot->reply_mask |= bit;
    if (!(rx->rssi_available || reported)) {
        slot->rssi_available = false;
    } else if (rssi < slot->rssi) {
        slot->rssi = rssi; /* Keep the worst reading seen. */
    }
    return 0;
}

/* Record a periodic HEARTBEAT advertisement during the listen window. */
static int record_advertisement(struct node *node, const struct message *message,
                                const struct node_rx *rx)
{
    struct parent_candidate *slot = NULL;
    uint8_t power_index = power_index_for_dbm(message->tx_dbm);
    unsigned int heard;
    int16_t rssi = rx->rssi;
    bool rssi_available = rx->rssi_available;

    if (rssi_available && (message->flags & MESSAGE_FLAG_RSSI_VALID) != 0 &&
        message->link_rssi < rssi) {
        rssi = message->link_rssi;
    } else if (!rssi_available && (message->flags & MESSAGE_FLAG_RSSI_VALID) != 0) {
        rssi = message->link_rssi;
        rssi_available = true;
    }

    for (size_t i = 0; i < NODE_CANDIDATE_CAPACITY; i++) {
        if (node->heard[i].valid && node->heard[i].address == message->source) {
            slot = &node->heard[i];
            break;
        }
        if (!node->heard[i].valid && slot == NULL) {
            slot = &node->heard[i];
        }
    }
    if (slot == NULL) {
        return -ENOSPC;
    }
    if (!slot->valid) {
        slot->valid = true;
        slot->address = message->source;
        slot->rssi = rssi;
        slot->rssi_available = rssi_available;
        slot->power_index = power_index;
    }
    slot->parent = message->parent;
    slot->hop = message->hop;
    if (power_index < slot->power_index) {
        slot->power_index = power_index; /* They also reached us quieter. */
    }
    heard = count_bits(slot->reply_mask);
    if (heard < 8) {
        slot->reply_mask |= (uint8_t)(1u << heard);
    }
    if (!rssi_available) {
        slot->rssi_available = false;
    } else if (rssi < slot->rssi) {
        slot->rssi = rssi;
    }
    node_log(node, "DISCOVERY_HEARD parent=%u:%u hop=%u rssi=%d tx_dbm=%d",
             message->source >> 8, message->source & 0xffu, (unsigned int)message->hop,
             (int)rssi, (int)message->tx_dbm);
    return 0;
}

/* ---------- Registered-node side ---------- */

/* A joining node is asking for parents: schedule a HEARTBEAT reply. */
int on_probe(struct node *node, const struct message *message, const struct node_rx *rx)
{
    if (!is_registered(node) || message->source != UNASSIGNED_ADDRESS ||
        message->destination != BROADCAST_ADDRESS || message->uid == node->uid) {
        return -EINVAL;
    }
    /* A full cluster head stays quiet, so the new board finds one of our
     * members instead, and that member starts a new cluster (test 9).
     * A board that is already one of our members still gets an answer.
     */
    if (is_clusterhead(node) && address_pool_full(&node->pool) &&
        address_find_uid(&node->pool, message->uid) == NULL) {
        node_log(node, "PROBE_IGNORED cluster_full members=%u uid=%016llx",
                 address_count(&node->pool), (unsigned long long)message->uid);
        return 0;
    }
    for (size_t i = 0; i < NODE_REPLY_CAPACITY; i++) {
        struct probe_reply *reply = &node->replies[i];
        if (!reply->used) {
            reply->used = true;
            reply->uid = message->uid;
            reply->session = message->session;
            reply->sequence = message->sequence;
            reply->rssi = rx->rssi;
            reply->rssi_available = rx->rssi_available;
            reply->power_dbm = message->tx_dbm;
            reply->due_ms = node->now_ms + jitter(node, 100);
            return 0;
        }
    }
    return -ENOSPC;
}

/* Send due probe replies and the periodic "I'm alive" broadcast. */
void heartbeat_tick(struct node *node)
{
    for (size_t i = 0; i < NODE_REPLY_CAPACITY; i++) {
        struct probe_reply *reply = &node->replies[i];
        if (reply->used && node->now_ms >= reply->due_ms) {
            struct message heartbeat = new_message(node, MESSAGE_HEARTBEAT);
            heartbeat.destination = UNASSIGNED_ADDRESS;
            heartbeat.uid = reply->uid;          /* Names the node that probed. */
            heartbeat.session = reply->session;
            heartbeat.sequence = reply->sequence; /* Echo so it can match the probe. */
            heartbeat.transaction = 0;
            heartbeat.flags = reply->rssi_available ? MESSAGE_FLAG_RSSI_VALID : 0;
            heartbeat.link_rssi = reply->rssi;
            heartbeat.tx_dbm = (int8_t)reply->power_dbm; /* As loud as the probe. */
            (void)send_message(node, &heartbeat, BROADCAST_ADDRESS);
            reply->used = false;
        }
    }
    if (node->now_ms >= node->next_heartbeat_ms) {
        struct message heartbeat = new_message(node, MESSAGE_HEARTBEAT);
        heartbeat.destination = BROADCAST_ADDRESS;
        heartbeat.flags = MESSAGE_FLAG_ADVERTISEMENT;
        node->next_heartbeat_ms = node->now_ms + NODE_HEARTBEAT_MS + jitter(node, 100);
        (void)send_message(node, &heartbeat, BROADCAST_ADDRESS);
    }
}

/* A HEARTBEAT is either a parent's periodic broadcast or a reply to our probe. */
int on_heartbeat(struct node *node, const struct message *message, const struct node_rx *rx)
{
    bool from_root = message->source == ROOT_ADDRESS;

    if (!message_address_valid(message->source) || !message_address_valid(message->parent) ||
        message->hop >= NODE_MAX_HOPS || !came_from(rx, message->source) ||
        (from_root && message->hop != 0) || (!from_root && message->hop == 0)) {
        return -EINVAL;
    }

    if ((message->flags & MESSAGE_FLAG_ADVERTISEMENT) != 0) {
        if (node->state == NODE_PROBING && node->discovery_listen &&
            node->discovery_end_ms != 0 && node->now_ms < node->discovery_end_ms) {
            return record_advertisement(node, message, rx);
        }
        if (node->role == ROLE_NODE && is_registered(node) && message->source == node->parent) {
            if (message->hop + 1u != node->hop || message->parent == node->address) {
                rejoin(node, "parent moved in the tree");
            } else if (node->parent_session != 0 &&
                       (message->session != node->parent_session ||
                        message->transaction != node->parent_transaction)) {
                /* Parent rebooted or rejoined, so the root may no longer know us. */
                rejoin(node, "parent rebooted or rejoined");
            } else {
                node->parent_session = message->session;
                node->parent_transaction = message->transaction;
                node->parent_seen_ms = node->now_ms;
            }
        }
        return 0;
    }

    if (node->state != NODE_PROBING || message->uid != node->uid ||
        message->session != node->session || message->sequence != node->probe_sequence ||
        node->discovery_end_ms == 0 || node->now_ms >= node->discovery_end_ms) {
        return -EINVAL; /* Not a reply to our current probe. */
    }
    return record_reply(node, message, rx);
}
