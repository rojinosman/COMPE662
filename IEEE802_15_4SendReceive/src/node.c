/* The protocol core: start-up, the two entry points (node_tick and
 * node_receive), and helpers every phase uses (sending, state changes, rejoin).
 */

#include "node_internal.h"
#include "platform.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void node_log(struct node *node, const char *format, ...)
{
    char line[256];
    va_list args;

    va_start(args, format);
    (void)vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    platform_log(node, line);
}

const char *node_state_name(enum node_state state)
{
    switch (state) {
    case NODE_UNREGISTERED: return "UNREGISTERED";
    case NODE_PROBING: return "PROBING";
    case NODE_WAITING_FOR_JOIN_RESPONSE: return "WAITING_FOR_JOIN_RESPONSE";
    case NODE_REGISTERED: return "REGISTERED";
    case NODE_CLUSTERHEAD: return "CLUSTERHEAD";
    case NODE_ROUTER: return "ROUTER";
    default: return "UNKNOWN";
    }
}

void set_state(struct node *node, enum node_state next)
{
    if (next != node->state) {
        node_log(node, "STATE %s -> %s uid=%016llx", node_state_name(node->state),
                 node_state_name(next), (unsigned long long)node->uid);
        node->state = next;
    }
}

/* Has an address and a path to the root: a member, router or cluster head. */
bool is_registered(const struct node *node)
{
    return node->state == NODE_REGISTERED || node->state == NODE_CLUSTERHEAD ||
           node->state == NODE_ROUTER;
}

/* Gives out addresses in its own network: the root (network 1) or an N:254. */
bool is_clusterhead(const struct node *node)
{
    return node->state == NODE_CLUSTERHEAD;
}

/* Did this frame come straight from the neighbor with this short address? */
bool came_from(const struct node_rx *rx, uint16_t address)
{
    return rx->mac_source_available && rx->mac_source == address;
}

/* Small random delay so neighbors don't all transmit at once. */
uint32_t jitter(struct node *node, uint32_t maximum)
{
    return maximum == 0 ? 0 : platform_random(node) % maximum;
}

/* A message pre-filled with this board's identity; callers change the rest. */
struct message new_message(struct node *node, enum message_type type)
{
    struct message message;

    memset(&message, 0, sizeof(message));
    message.type = type;
    message.source = node->address;
    message.destination = ROOT_ADDRESS;
    message.parent = node->parent;
    message.assigned = node->address;
    message.hop = node->hop;
    message.ttl = MESSAGE_MAX_TTL;
    message.sequence = node->control_sequence++;
    message.transaction = node->transaction;
    message.uid = node->uid;
    message.session = node->session;
    message.status = MESSAGE_OK;
    return message;
}

/* The power we "listen" at: radio ACKs go out at the radio's current power,
 * so between sends the radio sits at this level. Normally the TX cap; never
 * above IEEE802154_TX_POWER_DBM, even for a loud child or loud uplink.
 */
int16_t listening_power(const struct node *node)
{
    int16_t power = IEEE802154_TX_POWER_DBM;

    if (node->role == ROLE_NODE && node->parent != UNASSIGNED_ADDRESS &&
        node->uplink_power_dbm > power) {
        power = node->uplink_power_dbm;
    }
    if (node->now_ms < node->loud_child_until_ms && node->loud_child_dbm > power) {
        power = node->loud_child_dbm;
    }
    if (power > IEEE802154_TX_POWER_DBM) {
        power = IEEE802154_TX_POWER_DBM;
    }
    return power;
}

/* Pick the transmit power, encode, send, and log the message.
 *   PROBE            -> the current sweep power;
 *   to our parent    -> the uplink power chosen by the sweep;
 *   probe reply      -> as loud as the probe, but at least the listening power;
 *   everything else  -> the listening power (normal, or loud for a far child).
 * The packet records the power it was sent at, then the radio goes back to the
 * listening power so its ACKs reach a far child too.
 * A registered node counts sends to its parent that got no radio ACK
 * (-ENOMSG); node_tick() rejoins after NODE_SEND_FAILURE_LIMIT in a row.
 */
int send_message(struct node *node, const struct message *message, uint16_t mac_destination)
{
    static const int16_t powers[] = NODE_DISCOVERY_POWERS_DBM;
    uint8_t data[MESSAGE_WIRE_SIZE];
    bool to_parent = node->role == ROLE_NODE && mac_destination == node->parent &&
                     node->parent != UNASSIGNED_ADDRESS;
    bool probe_reply = message->type == MESSAGE_HEARTBEAT &&
                       message->destination == UNASSIGNED_ADDRESS;
    int16_t listen = listening_power(node);
    int16_t power = listen;
    struct message copy = *message;
    int ret;

    if (message->type == MESSAGE_PROBE) {
        power = powers[node->power_index];
    } else if (to_parent) {
        power = node->uplink_power_dbm;
    } else if (probe_reply && message->tx_dbm > power) {
        power = message->tx_dbm;
    }
    if (power > IEEE802154_TX_POWER_DBM) {
        power = IEEE802154_TX_POWER_DBM;
    }
    copy.tx_dbm = (int8_t)power;
    ret = message_encode(&copy, data, sizeof(data));
    if (ret == 0) {
        ret = platform_set_tx_power(node, power);
    }
    if (ret == 0) {
        ret = platform_send(node, data, sizeof(data), mac_destination);
    }
    if (power != listen) {
        (void)platform_set_tx_power(node, listen);
    }
    if (to_parent && is_registered(node)) {
        if (ret == 0) {
            node->send_failures = 0;
        } else if (ret == -ENOMSG && node->send_failures < UINT8_MAX) {
            node->send_failures++;
        }
    }
    node_log(node,
             "TX type=%s src=%u:%u dst=%u:%u assigned=%u:%u parent=%u:%u "
             "seq=%u txn=%u state=%s uid=%016llx flags=%u tx_dbm=%d result=%d",
             message_type_name(message->type),
             message->source >> 8, message->source & 0xffu,
             message->destination >> 8, message->destination & 0xffu,
             message->assigned >> 8, message->assigned & 0xffu,
             message->parent >> 8, message->parent & 0xffu,
             (unsigned int)message->sequence, (unsigned int)message->transaction,
             node_state_name(node->state), (unsigned long long)message->uid,
             (unsigned int)message->flags, (int)power, ret);
    return ret;
}

/* Relay someone else's message one hop further. TTL stops endless loops. */
int forward_message(struct node *node, const struct message *message, uint16_t next_hop)
{
    struct message copy = *message;

    if (copy.ttl <= 1) {
        node_log(node, "DROP ttl type=%s", message_type_name(copy.type));
        return -ELOOP;
    }
    copy.ttl--;
    return send_message(node, &copy, next_hop);
}

/* Change the radio's short address. node->address only changes on success. */
int change_address(struct node *node, uint16_t address)
{
    int ret = platform_set_address(node, address);

    if (ret == 0) {
        node->address = address;
    } else {
        node_log(node, "RADIO_ADDRESS_FAILED address=0x%04x error=%d",
                 (unsigned int)address, ret);
    }
    return ret;
}

/* Forget the parent and address and start discovery from scratch. */
void rejoin(struct node *node, const char *reason)
{
    node_log(node, "REJOIN reason=%s old_address=0x%04x", reason, (unsigned int)node->address);
    set_state(node, NODE_UNREGISTERED);
    node->parent = UNASSIGNED_ADDRESS;
    node->hop = 0xff;
    node->send_failures = 0;
    node->discovery_end_ms = 0;
    node->uplink_power_dbm = IEEE802154_TX_POWER_DBM;
    memset(node->routes, 0, sizeof(node->routes));
    memset(node->network_routes, 0, sizeof(node->network_routes));
    memset(node->replies, 0, sizeof(node->replies));
    address_init(&node->pool, 0); /* A cluster head's members must join again too. */
    (void)change_address(node, UNASSIGNED_ADDRESS);
    node->next_probe_ms = node->now_ms + 100u + jitter(node, 300);
}

int node_init(struct node *node, enum node_role role, uint64_t uid,
              uint32_t session, uint64_t now_ms)
{
    if (node == NULL || uid == 0 || session == 0 ||
        (role != ROLE_ROOT && role != ROLE_NODE)) {
        return -EINVAL;
    }
    memset(node, 0, sizeof(*node));
    node->role = role;
    node->uid = uid;
    node->session = session;
    node->now_ms = now_ms;
    node->control_sequence = 1;
    node->data_sequence = 1;
    node->transaction = 1;
    node->uplink_power_dbm = IEEE802154_TX_POWER_DBM;
    address_init(&node->pool, 0);

    if (role == ROLE_ROOT) {
        /* The root's address is fixed; it is cluster head of network 1 from the start. */
        node->state = NODE_CLUSTERHEAD;
        address_init(&node->pool, ROOT_NETWORK);
        node->address = ROOT_ADDRESS;
        node->parent = ROOT_ADDRESS;
        node->hop = 0;
        node->next_heartbeat_ms = now_ms;
    } else {
        node->state = NODE_UNREGISTERED;
        node->address = UNASSIGNED_ADDRESS;
        node->parent = UNASSIGNED_ADDRESS;
        node->hop = 0xff;
        node->next_probe_ms = now_ms + jitter(node, 200);
    }
    node_log(node, "START role=%s state=%s address=%u:%u uid=%016llx session=%u",
             role == ROLE_ROOT ? "ROOT" : "NODE", node_state_name(node->state),
             node->address >> 8, node->address & 0xffu,
             (unsigned long long)uid, (unsigned int)session);
    return 0;
}

/* Everything that happens because time passed. */
void node_tick(struct node *node, uint64_t now_ms)
{
    if (node == NULL || now_ms < node->now_ms) {
        return;
    }
    node->now_ms = now_ms;

    if (node->loud_child_until_ms != 0 && now_ms >= node->loud_child_until_ms) {
        node->loud_child_until_ms = 0; /* Far child went quiet: back to normal. */
        node_log(node, "LOUD_CHILD_GONE listening_dbm=%d", (int)listening_power(node));
        (void)platform_set_tx_power(node, listening_power(node));
    }

    if (node->role == ROLE_ROOT) {
        clusterhead_join_tick(node); /* Resend / expire un-ACKed JOIN_RESPs. */
        clusterhead_data_tick(node); /* Free addresses of nodes that went silent. */
        root_network_tick(node);     /* Same for network IDs given to cluster heads. */
        root_status_tick(node);      /* Print the tree. */
        heartbeat_tick(node);
        return;
    }

    switch (node->state) {
    case NODE_UNREGISTERED:
        if (now_ms >= node->next_probe_ms) {
            if (node->address != UNASSIGNED_ADDRESS &&
                change_address(node, UNASSIGNED_ADDRESS) != 0) {
                node->next_probe_ms = now_ms + NODE_PROBE_INTERVAL_MS;
                break;
            }
            set_state(node, NODE_PROBING);
            discovery_start(node);
        }
        break;
    case NODE_PROBING:
        discovery_tick(node);
        break;
    case NODE_WAITING_FOR_JOIN_RESPONSE:
        join_tick(node);
        break;
    case NODE_REGISTERED:
    case NODE_ROUTER:
    case NODE_CLUSTERHEAD:
        if (node->send_failures >= NODE_SEND_FAILURE_LIMIT) {
            rejoin(node, "parent stopped acknowledging");
        } else if (now_ms - node->parent_seen_ms >= NODE_PARENT_TIMEOUT_MS) {
            rejoin(node, "no heartbeat from parent");
        } else {
            if (node->state == NODE_CLUSTERHEAD) {
                clusterhead_join_tick(node); /* Our own members' joins. */
                clusterhead_data_tick(node);
            }
            heartbeat_tick(node);
            data_tick(node);
        }
        break;
    }
}

/* Everything that happens because a packet arrived. */
int node_receive(struct node *node, const uint8_t *data, size_t length,
                 const struct node_rx *rx, uint64_t now_ms)
{
    struct message message;
    int ret;

    if (node == NULL || rx == NULL || now_ms < node->now_ms) {
        return -EINVAL;
    }
    node->now_ms = now_ms;
    ret = message_decode(data, length, &message);
    if (ret != 0) {
        node_log(node, "DROP invalid_packet error=%d", ret);
        return ret;
    }
    node_log(node,
             "RX type=%s src=%u:%u dst=%u:%u assigned=%u:%u parent=%u:%u "
             "seq=%u txn=%u state=%s uid=%016llx flags=%u rssi=%d rssi_valid=%u",
             message_type_name(message.type),
             message.source >> 8, message.source & 0xffu,
             message.destination >> 8, message.destination & 0xffu,
             message.assigned >> 8, message.assigned & 0xffu,
             message.parent >> 8, message.parent & 0xffu,
             (unsigned int)message.sequence, (unsigned int)message.transaction,
             node_state_name(node->state), (unsigned long long)message.uid,
             (unsigned int)message.flags, (int)rx->rssi, rx->rssi_available ? 1u : 0u);

    /* A child of ours sending louder than normal needs us that loud too. */
    if (message.parent == node->address && message.tx_dbm > IEEE802154_TX_POWER_DBM &&
        (is_registered(node) || node->role == ROLE_ROOT)) {
        bool expired = node->now_ms >= node->loud_child_until_ms;
        if (expired || message.tx_dbm > node->loud_child_dbm) {
            node_log(node, "LOUD_CHILD uid=%016llx tx_dbm=%d",
                     (unsigned long long)message.uid, (int)message.tx_dbm);
            node->loud_child_dbm = message.tx_dbm;
        }
        node->loud_child_until_ms = node->now_ms + NODE_LOUD_CHILD_MS;
    }

    switch (message.type) {
    case MESSAGE_PROBE:     ret = on_probe(node, &message, rx); break;
    case MESSAGE_HEARTBEAT: ret = on_heartbeat(node, &message, rx); break;
    case MESSAGE_JOIN_REQ:  ret = on_join_request(node, &message, rx); break;
    case MESSAGE_JOIN_RESP: ret = on_join_response(node, &message, rx); break;
    case MESSAGE_JOIN_ACK:  ret = on_join_ack(node, &message, rx); break;
    case MESSAGE_DATA:      ret = on_data(node, &message, rx); break;
    case MESSAGE_NETID_REQ: ret = on_netid_request(node, &message, rx); break;
    case MESSAGE_NETID_RESP: ret = on_netid_response(node, &message, rx); break;
    default:                ret = -ENOTSUP; break;
    }
    if (ret != 0) {
        node_log(node, "DROP type=%s error=%d", message_type_name(message.type), ret);
    }
    return ret;
}
