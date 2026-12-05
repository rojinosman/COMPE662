cmake_minimum_required(VERSION 3.20.0)

# The OzturkLab board files are in boards/ in this folder.
list(APPEND BOARD_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")

if(NOT DEFINED BOARD)
  set(BOARD OzturkLab/nrf52840)
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(ieee802154_send_receive)

target_sources(app PRIVATE
  src/main.c
  src/address.c
  src/message.c
  src/node.c
  src/radio.c
  src/discovery.c
  src/join.c
  src/data.c
  src/cluster.c
)

# NODE_ROLE can be passed as -DNODE_ROLE=ROLE_ROOT or ROLE_NODE.
# src/main.c falls back to ROLE_NODE when this is unset.
foreach(option NODE_ROLE IEEE802154_TX_POWER_DBM NODE_MIN_RSSI_DBM
    NODE_TEST_DROP_TYPE NODE_TEST_DROP_COUNT
    NODE_TEST_INVALID_PROBES NODE_TEST_HIDE_ROOT NODE_TEST_CLUSTER_LIMIT)
  if(DEFINED ${option})
    target_compile_definitions(app PRIVATE ${option}=${${option}})
  endif()
endforeach()
