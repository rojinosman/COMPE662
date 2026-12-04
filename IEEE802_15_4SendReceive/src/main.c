/* Board startup and the Zephyr adapter for the protocol core.
 * Read this file first: identity -> role initialization ->
 * radio setup -> repeat timer updates and receive processing.
 * Protocol decisions live in node.c; actual IEEE 802.15.4 I/O lives in radio.c.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>

#include "app_config.h"
#include "globs.h"
#include "message.h"
#include "node.h"
#include "platform.h"
#include "radio.h"

/* Role: change this line to ROLE_ROOT before building the root board, and back
 * to ROLE_NODE for every other board.
 */
#ifndef NODE_ROLE
#define NODE_ROLE ROLE_NODE //ROLE_ROOT //ROLE_NODE
#endif

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

/* Identities read/generated at startup and copied into the node state. */
uint64_t device_uid;
uint32_t boot_session;

/* Keep this board's protocol state between timer events and received packets. */
static struct node node;
/* Normal builds initialize both test counters to zero. */
static unsigned int drops_remaining = NODE_TEST_DROP_COUNT;
static unsigned int invalid_remaining = NODE_TEST_INVALID_PROBES;

/* Send bytes on the real board, with optional loss/invalid-packet test hooks.
 * Test drops deliberately return success to simulate a packet lost over the air;
 * leave NODE_TEST_* disabled for normal hardware operation.
 */
int platform_send(struct node *core, const uint8_t *data, size_t length,
                  uint16_t destination)
{
    ARG_UNUSED(core);
    if (NODE_TEST_HIDE_ROOT && destination == ROOT_ADDRESS) {
        LOG_WRN("TEST_HIDE_ROOT_TX");
        return 0;
    }
    if (invalid_remaining != 0 && length >= MESSAGE_HEADER_SIZE &&
        length <= MESSAGE_MAX_WIRE_SIZE && data[3] == MESSAGE_PROBE) {
        uint8_t invalid[MESSAGE_MAX_WIRE_SIZE];
        memcpy(invalid, data, length);
        if ((invalid_remaining & 1u) == 0) {
            invalid[0] = 'X';
        } else {
            invalid[2] = 1;
        }
        invalid_remaining--;
        LOG_WRN("TEST_INVALID_PROBE remaining=%u", invalid_remaining);
        return radio_send(invalid, length, destination);
    }
    if (drops_remaining != 0 && length >= MESSAGE_HEADER_SIZE &&
        data[3] == NODE_TEST_DROP_TYPE) {
        drops_remaining--;
        LOG_WRN("TEST_DROP type=%u remaining=%u",
                (unsigned int)data[3], drops_remaining);
        return 0;
    }
    return radio_send(data, length, destination);
}

/* Apply a protocol-requested address, reopening the radio if it was closed.
 * A failed return to the unassigned address disables the old radio identity.
 */
int platform_set_address(struct node *core, uint16_t address)
{
    int ret;

    ARG_UNUSED(core);
    ret = radio_set_address(address);
    if (ret == -ENOTCONN) {
        ret = radio_init(address);
    }
    if (ret != 0 && address == UNASSIGNED_ADDRESS) {
        /* Do not leave a failed-to-reset old MAC address receiving/ACKing
         * traffic after the root eventually reuses that expired address. */
        radio_close();
    }
    return ret;
}

/* Runtime power changes stay in the radio adapter, like address changes. */
int platform_set_tx_power(struct node *core, int16_t dbm)
{
    ARG_UNUSED(core);
    return radio_set_tx_power(dbm);
}

/* Random numbers for jitter come from Zephyr's random number source. */
uint32_t platform_random(struct node *core)
{
    ARG_UNUSED(core);
    return sys_rand32_get();
}

/* Send the core's text to Zephyr logging, which is configured for RTT.
 */
void platform_log(struct node *core, const char *line)
{
    ARG_UNUSED(core);
    LOG_INF("%s", line);
}

/* Initialize this board, then repeatedly service timers and one received frame.
 * NODE_ROLE selects whether this board begins as ROOT or an ordinary node.
 */
int main(void)
{
    ssize_t id_length;
    int ret;

    /* Read the eight-byte hardware ID directly into the global UID.
     * Our nRF52840 is little-endian, matching the existing UID representation.
     */
    id_length = hwinfo_get_device_id((uint8_t *)&device_uid, sizeof(device_uid));
    if (id_length != (ssize_t)sizeof(device_uid) || device_uid == 0) {
        LOG_ERR("Could not read the board's eight-byte hardware UID");
        return -ENODEV;
    }

    /* Zero is reserved. A new random session lets the root recognize a reset. */
    do {
        boot_session = sys_rand32_get();
    } while (boot_session == 0);

    ret = node_init(&node, NODE_ROLE, device_uid, boot_session,
                    (uint64_t)k_uptime_get());
    if (ret != 0) {
        LOG_ERR("Node configuration failed: %d", ret);
        return ret;
    }
    ret = radio_init(node.address);
    if (ret != 0) {
        LOG_ERR("Radio setup failed: %d", ret);
        return ret;
    }

    while (true) {
        struct radio_frame frame;

        /* Advance deadlines first, then wait briefly for a copied RX frame.
         * TX completion can block; NODE_LOOP_MS is the RX wait, not a guaranteed
         * real-time period for the entire loop.
         */
        node_tick(&node, (uint64_t)k_uptime_get());
        ret = radio_receive(&frame, NODE_LOOP_MS);
        if (ret == 0) {
            if (NODE_TEST_HIDE_ROOT && frame.mac_source_available &&
                frame.mac_source == ROOT_ADDRESS) {
                LOG_WRN("TEST_HIDE_ROOT_RX");
                continue;
            }
            /* MAC source is the immediate hop. OZ source/UID are in frame.data. */
            struct node_rx rx;
            rx.mac_source = frame.mac_source;
            rx.mac_source_available = frame.mac_source_available;
            rx.rssi = frame.rssi_dbm;
            rx.rssi_available = frame.rssi_available;
            (void)node_receive(&node, frame.data, frame.length, &rx,
                               (uint64_t)k_uptime_get());
        } else if (ret != -EAGAIN && ret != -ENOMSG) {
            /* Empty-queue timeouts are filtered out; report actual failures. */
            LOG_ERR("Receive failure: %d", ret);
            k_sleep(K_MSEC(NODE_LOOP_MS));
        }
    }
}
