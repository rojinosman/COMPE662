/* Convert a struct message to and from the OZ v5 radio payload.
 * The 12-byte header is the same for every type. The body after it has only
 * the fields that type needs. Each multi-byte field is little-endian, so the
 * layout never depends on how the compiler arranges the struct.
 *
 * Header (12):
 *  0  2  'O''Z'     4  2  source      8  2  sequence
 *  2  1  version 5  6  2  destination 10 2  transaction
 *  3  1  type
 *
 * PROBE      (25): uid, session, tx_dbm
 * HEARTBEAT  (31): parent, hop, flags, uid, session, link_rssi, tx_dbm
 * JOIN_REQ   (28): parent, hop, uid, session, tx_dbm
 * JOIN_RESP  (30): parent, assigned, hop, status, uid, session
 * JOIN_ACK   (29): parent, hop, ttl, uid, session, tx_dbm
 * DATA       (31): parent, hop, ttl, value, uid, session, tx_dbm
 * NETID_REQ  (28): parent, hop, ttl, uid, session
 * NETID_RESP (31): parent, assigned, hop, ttl, status, uid, session
 */

#include "message.h"

#include <errno.h>
#include <string.h>

static void put_le(uint64_t value, uint8_t *buffer, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        buffer[i] = (uint8_t)(value >> (8u * i));
    }
}

static uint64_t get_le(const uint8_t *buffer, size_t count)
{
    uint64_t value = 0;
    for (size_t i = 0; i < count; i++) {
        value |= (uint64_t)buffer[i] << (8u * i);
    }
    return value;
}

bool message_node_address_valid(uint16_t address)
{
    uint8_t network = ADDRESS_NETWORK(address);
    uint8_t node = ADDRESS_NODE(address);
    return network >= 1 && network <= 254 && node >= 1 && node <= CLUSTERHEAD_NODE &&
           address != ROOT_ADDRESS;
}

bool message_address_valid(uint16_t address)
{
    return address == ROOT_ADDRESS || message_node_address_valid(address);
}

size_t message_wire_size(enum message_type type)
{
    switch (type) {
    case MESSAGE_PROBE:      return 25;
    case MESSAGE_HEARTBEAT:  return 31;
    case MESSAGE_JOIN_REQ:   return 28;
    case MESSAGE_JOIN_RESP:  return 30;
    case MESSAGE_JOIN_ACK:   return 29;
    case MESSAGE_DATA:       return 31;
    case MESSAGE_NETID_REQ:  return 28;
    case MESSAGE_NETID_RESP: return 31;
    default:                 return 0;
    }
}

/* Checks that apply to the in-memory struct, including fields that a type
 * does not put on the air (new_message() still fills them).
 */
static bool fields_valid(const struct message *message)
{
    return message->type >= MESSAGE_PROBE && message->type <= MESSAGE_NETID_RESP &&
           message->status <= MESSAGE_INVALID_PARENT &&
           (message->flags & ~(MESSAGE_FLAG_RSSI_VALID | MESSAGE_FLAG_ADVERTISEMENT)) == 0 &&
           message->uid != 0 && message->session != 0 &&
           message->ttl > 0 && message->ttl <= MESSAGE_MAX_TTL;
}

static void encode_header(const struct message *message, uint8_t *buffer)
{
    buffer[0] = 'O';
    buffer[1] = 'Z';
    buffer[2] = MESSAGE_PROTOCOL_VERSION;
    buffer[3] = (uint8_t)message->type;
    put_le(message->source, &buffer[4], 2);
    put_le(message->destination, &buffer[6], 2);
    put_le(message->sequence, &buffer[8], 2);
    put_le(message->transaction, &buffer[10], 2);
}

static void decode_header(const uint8_t *buffer, struct message *message)
{
    memset(message, 0, sizeof(*message));
    message->type = (enum message_type)buffer[3];
    message->source = (uint16_t)get_le(&buffer[4], 2);
    message->destination = (uint16_t)get_le(&buffer[6], 2);
    message->sequence = (uint16_t)get_le(&buffer[8], 2);
    message->transaction = (uint16_t)get_le(&buffer[10], 2);
    message->parent = UNASSIGNED_ADDRESS;
    message->assigned = UNASSIGNED_ADDRESS;
    message->ttl = MESSAGE_MAX_TTL;
    message->status = MESSAGE_OK;
}

/* Types that used assigned = own address on v4 still expose that in the struct. */
static void assigned_is_source(struct message *message)
{
    message->assigned = message->source;
}

int message_encode(const struct message *message, uint8_t *buffer, size_t capacity)
{
    size_t size;

    if (message == NULL || buffer == NULL) {
        return -EINVAL;
    }
    size = message_wire_size(message->type);
    if (size == 0) {
        return -EINVAL;
    }
    if (capacity < size) {
        return -EMSGSIZE;
    }
    if (!fields_valid(message)) {
        return -EINVAL;
    }

    encode_header(message, buffer);
    switch (message->type) {
    case MESSAGE_PROBE:
        put_le(message->uid, &buffer[12], 8);
        put_le(message->session, &buffer[20], 4);
        buffer[24] = (uint8_t)message->tx_dbm;
        break;
    case MESSAGE_HEARTBEAT:
        put_le(message->parent, &buffer[12], 2);
        buffer[14] = message->hop;
        buffer[15] = message->flags;
        put_le(message->uid, &buffer[16], 8);
        put_le(message->session, &buffer[24], 4);
        put_le((uint16_t)message->link_rssi, &buffer[28], 2);
        buffer[30] = (uint8_t)message->tx_dbm;
        break;
    case MESSAGE_JOIN_REQ:
        put_le(message->parent, &buffer[12], 2);
        buffer[14] = message->hop;
        put_le(message->uid, &buffer[15], 8);
        put_le(message->session, &buffer[23], 4);
        buffer[27] = (uint8_t)message->tx_dbm;
        break;
    case MESSAGE_JOIN_RESP:
        put_le(message->parent, &buffer[12], 2);
        put_le(message->assigned, &buffer[14], 2);
        buffer[16] = message->hop;
        buffer[17] = (uint8_t)message->status;
        put_le(message->uid, &buffer[18], 8);
        put_le(message->session, &buffer[26], 4);
        break;
    case MESSAGE_JOIN_ACK:
        put_le(message->parent, &buffer[12], 2);
        buffer[14] = message->hop;
        buffer[15] = message->ttl;
        put_le(message->uid, &buffer[16], 8);
        put_le(message->session, &buffer[24], 4);
        buffer[28] = (uint8_t)message->tx_dbm;
        break;
    case MESSAGE_DATA:
        put_le(message->parent, &buffer[12], 2);
        buffer[14] = message->hop;
        buffer[15] = message->ttl;
        put_le(message->value, &buffer[16], 2);
        put_le(message->uid, &buffer[18], 8);
        put_le(message->session, &buffer[26], 4);
        buffer[30] = (uint8_t)message->tx_dbm;
        break;
    case MESSAGE_NETID_REQ:
        put_le(message->parent, &buffer[12], 2);
        buffer[14] = message->hop;
        buffer[15] = message->ttl;
        put_le(message->uid, &buffer[16], 8);
        put_le(message->session, &buffer[24], 4);
        break;
    case MESSAGE_NETID_RESP:
        put_le(message->parent, &buffer[12], 2);
        put_le(message->assigned, &buffer[14], 2);
        buffer[16] = message->hop;
        buffer[17] = message->ttl;
        buffer[18] = (uint8_t)message->status;
        put_le(message->uid, &buffer[19], 8);
        put_le(message->session, &buffer[27], 4);
        break;
    default:
        return -EINVAL;
    }
    return (int)size;
}

/* Returns -EMSGSIZE (wrong length), -EINVAL (bad signature or field), or
 * -EPROTONOSUPPORT (wrong version). *message is only written on success.
 */
int message_decode(const uint8_t *buffer, size_t length, struct message *message)
{
    struct message decoded;
    size_t size;

    if (buffer == NULL || message == NULL) {
        return -EINVAL;
    }
    if (length < MESSAGE_HEADER_SIZE) {
        return -EMSGSIZE;
    }
    if (buffer[0] != 'O' || buffer[1] != 'Z') {
        return -EINVAL;
    }
    if (buffer[2] != MESSAGE_PROTOCOL_VERSION) {
        return -EPROTONOSUPPORT;
    }

    decode_header(buffer, &decoded);
    size = message_wire_size(decoded.type);
    if (size == 0) {
        return -EINVAL;
    }
    if (length != size) {
        return -EMSGSIZE;
    }

    switch (decoded.type) {
    case MESSAGE_PROBE:
        decoded.uid = get_le(&buffer[12], 8);
        decoded.session = (uint32_t)get_le(&buffer[20], 4);
        decoded.tx_dbm = (int8_t)buffer[24];
        break;
    case MESSAGE_HEARTBEAT:
        decoded.parent = (uint16_t)get_le(&buffer[12], 2);
        decoded.hop = buffer[14];
        decoded.flags = buffer[15];
        decoded.uid = get_le(&buffer[16], 8);
        decoded.session = (uint32_t)get_le(&buffer[24], 4);
        decoded.link_rssi = (int16_t)(int32_t)(int16_t)(uint16_t)get_le(&buffer[28], 2);
        decoded.tx_dbm = (int8_t)buffer[30];
        assigned_is_source(&decoded);
        break;
    case MESSAGE_JOIN_REQ:
        decoded.parent = (uint16_t)get_le(&buffer[12], 2);
        decoded.hop = buffer[14];
        decoded.uid = get_le(&buffer[15], 8);
        decoded.session = (uint32_t)get_le(&buffer[23], 4);
        decoded.tx_dbm = (int8_t)buffer[27];
        break;
    case MESSAGE_JOIN_RESP:
        decoded.parent = (uint16_t)get_le(&buffer[12], 2);
        decoded.assigned = (uint16_t)get_le(&buffer[14], 2);
        decoded.hop = buffer[16];
        decoded.status = (enum message_status)buffer[17];
        decoded.uid = get_le(&buffer[18], 8);
        decoded.session = (uint32_t)get_le(&buffer[26], 4);
        break;
    case MESSAGE_JOIN_ACK:
        decoded.parent = (uint16_t)get_le(&buffer[12], 2);
        decoded.hop = buffer[14];
        decoded.ttl = buffer[15];
        decoded.uid = get_le(&buffer[16], 8);
        decoded.session = (uint32_t)get_le(&buffer[24], 4);
        decoded.tx_dbm = (int8_t)buffer[28];
        assigned_is_source(&decoded);
        break;
    case MESSAGE_DATA:
        decoded.parent = (uint16_t)get_le(&buffer[12], 2);
        decoded.hop = buffer[14];
        decoded.ttl = buffer[15];
        decoded.value = (uint16_t)get_le(&buffer[16], 2);
        decoded.uid = get_le(&buffer[18], 8);
        decoded.session = (uint32_t)get_le(&buffer[26], 4);
        decoded.tx_dbm = (int8_t)buffer[30];
        assigned_is_source(&decoded);
        break;
    case MESSAGE_NETID_REQ:
        decoded.parent = (uint16_t)get_le(&buffer[12], 2);
        decoded.hop = buffer[14];
        decoded.ttl = buffer[15];
        decoded.uid = get_le(&buffer[16], 8);
        decoded.session = (uint32_t)get_le(&buffer[24], 4);
        break;
    case MESSAGE_NETID_RESP:
        decoded.parent = (uint16_t)get_le(&buffer[12], 2);
        decoded.assigned = (uint16_t)get_le(&buffer[14], 2);
        decoded.hop = buffer[16];
        decoded.ttl = buffer[17];
        decoded.status = (enum message_status)buffer[18];
        decoded.uid = get_le(&buffer[19], 8);
        decoded.session = (uint32_t)get_le(&buffer[27], 4);
        break;
    default:
        return -EINVAL;
    }

    if (!fields_valid(&decoded)) {
        return -EINVAL;
    }
    *message = decoded;
    return 0;
}

const char *message_type_name(enum message_type type)
{
    switch (type) {
    case MESSAGE_PROBE: return "PROBE";
    case MESSAGE_HEARTBEAT: return "HEARTBEAT";
    case MESSAGE_JOIN_REQ: return "JOIN_REQ";
    case MESSAGE_JOIN_RESP: return "JOIN_RESP";
    case MESSAGE_JOIN_ACK: return "JOIN_ACK";
    case MESSAGE_DATA: return "DATA";
    case MESSAGE_NETID_REQ: return "NETID_REQ";
    case MESSAGE_NETID_RESP: return "NETID_RESP";
    default: return "UNKNOWN";
    }
}
