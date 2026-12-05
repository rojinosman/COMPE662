# IEEE 802.15.4 Data Collection Tree

This application connects nRF52840 boards (OzturkLab board) in a cluster tree.
The root (1:254) hands out addresses and collects sensor readings. Each node
listens for neighbor heartbeats (then power-sweeps if the air is quiet), picks
a parent, joins through it, and sends its readings toward the root. A node that
joins through an ordinary member starts a new cluster and becomes its cluster
head (N:254).

Boards use channel **15** and PAN **0x1234**. Packets are OZ version **5**: a
12-byte common header (signature, version, type, src, dst, seq, txn) plus
type-only fields. Payloads are 25–31 bytes depending on the type.

## Start here

| Folder | What's in it |
| --- | --- |
| `IEEE802_15_4SendReceive/` | Firmware (Zephyr / nRF Connect SDK) and the OzturkLab board files 
| `tools/` | Wireshark Lua plugin |
| `outputs/` | Board logs and captures used as evidence in the report |

## Build and test

Set `NODE_ROLE` in `IEEE802_15_4SendReceive/src/main.c`, then build 

