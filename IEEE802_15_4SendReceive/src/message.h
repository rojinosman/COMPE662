/* The application packet: message types, addresses, and the OZ v5 format.
 * Every board uses message_encode()/message_decode() so all of them agree on
 * the same byte layout. Protocol behavior is unchanged from v4; only the
 * on-air payload shrank.
 *
 * Common header (12 bytes, little-endian):
 *   0  2  'O''Z'
 *   2  1  version (5)
 *   3  1  type
 *   4  2  source
 *   6  2  destination
 *   8  2  sequence
 *  10  2  transaction
 *
 * Type bodies follow the header and contain only fields that type uses.
 * Sizes: PROBE 25, HEARTBEAT 31, JOIN_REQ 28, JOIN_RESP 30,
 *        JOIN_ACK 29, DATA 31, NETID_REQ 28, NETID_RESP 31.
 */

#ifndef MESSAGE_H
#define MESSAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Message type numbers from the assignment. Do not renumber. */
enum message_type {
    MESSAGE_PROBE = 1,         /* Unregistered node: "is anyone there?" */
    MESSAGE_HEARTBEAT = 2,     /* Probe reply, or a parent's "I'm alive" broadcast. */
    MESSAGE_JOIN_REQ = 3,      /* Node asks the root (through a parent) for an address. */
    MESSAGE_JOIN_RESP = 4,     /* Root assigns an address (or refuses). */
    MESSAGE_JOIN_ACK = 5,      /* Node confirms it applied the address. */
    MESSAGE_DATA = 6,          /* Sensor reading travelling to the root. */
    MESSAGE_NETID_REQ = 7,     /* Router asks the root for a new network ID (new cluster). */
    MESSAGE_NETID_RESP = 8,    /* Root gives out the network ID (or refuses). */
};

/* Result carried in a JOIN_RESP. */
enum message_status {
    MESSAGE_OK = 0,
    MESSAGE_ADDRESS_EXHAUSTED = 1, /* Cluster full, or the root has no network IDs left. */
    MESSAGE_INVALID_PARENT = 2,    /* The parent named in the request cannot be used. */
};

/* Flag bits. */
#define MESSAGE_FLAG_RSSI_VALID 1    /* link_rssi holds a real measurement. */
#define MESSAGE_FLAG_ADVERTISEMENT 2 /* Periodic parent broadcast, not a probe reply. */

/* Address = network:node packed into 16 bits, e.g. 1:254 is 0x01FE.
 * Node 254 of every network is its cluster head: 1:254 is the root (cluster
 * head of network 1), 2:254 the cluster head of network 2, and so on.
 * Members of network N get N:1 .. N:253 from their cluster head.
 */
#define MAKE_ADDRESS(network, node) \
    ((uint16_t)((((uint16_t)(network) & 0xffu) << 8) | ((uint16_t)(node) & 0xffu)))
#define ADDRESS_NETWORK(address) ((uint8_t)((address) >> 8))
#define ADDRESS_NODE(address) ((uint8_t)((address) & 0xffu))
#define CLUSTERHEAD_NODE 254
#define ROOT_NETWORK 1
#define ROOT_ADDRESS MAKE_ADDRESS(ROOT_NETWORK, CLUSTERHEAD_NODE)
#define BROADCAST_ADDRESS 0xffffu  /* 255:255 */
#define UNASSIGNED_ADDRESS 0xfffeu /* 255:254, used before the root assigns one. */

#define MESSAGE_PROTOCOL_VERSION 5
#define MESSAGE_HEADER_SIZE 12
#define MESSAGE_MAX_WIRE_SIZE 31
#define MESSAGE_MAX_TTL 16

struct message {
    enum message_type type;
    uint16_t source;       /* Who created the message (kept when relayed). */
    uint16_t destination;  /* Final destination (not the next radio hop). */
    uint16_t parent;       /* Sender's parent, or the parent a joiner selected. */
    uint16_t assigned;     /* Address given by the root / sender's own address. */
    uint8_t hop;           /* Distance from the root (root = 0). */
    uint8_t ttl;           /* Hops left before a relayed message is dropped. */
    uint16_t sequence;     /* Duplicate detection; DATA uses it as the sample number. */
    uint16_t transaction;  /* Same number on every retry of one join attempt. */
    uint16_t value;        /* Sensor value. */
    uint64_t uid;          /* Hardware ID of the node this message is about. */
    uint32_t session;      /* Random number picked at boot; tells reboots apart. */
    int8_t tx_dbm;         /* Transmit power this packet was sent at (filled in by send_message). */
    enum message_status status;
    uint8_t flags;
    int16_t link_rssi;     /* RSSI the replying parent measured on the probe. */
};

/* On-air size of this type, or 0 if the type is unknown. */
size_t message_wire_size(enum message_type type);
/* Returns the payload length on success, or a negative errno. */
int message_encode(const struct message *message, uint8_t *buffer, size_t capacity);
int message_decode(const uint8_t *buffer, size_t length, struct message *message);
const char *message_type_name(enum message_type type);
/* True for any address a non-root board can be given: N:1 .. N:253 (members)
 * and N:254 for N >= 2 (cluster heads), with N from 1 to 254.
 */
bool message_node_address_valid(uint16_t address);
/* True for the root or an assignable node address. */
bool message_address_valid(uint16_t address);

#endif
