#ifndef BTSTACK_CONFIG_H
#define BTSTACK_CONFIG_H

// BTstack config for the Apple TV 3 A2DP sink daemon (classic BR/EDR only, controller firmware already loaded)

#define HAVE_ASSERT
#define HAVE_MALLOC
#define HAVE_POSIX_FILE_IO
#define HAVE_POSIX_TIME

#define ENABLE_CLASSIC
#define ENABLE_LOG_ERROR
#define ENABLE_LOG_INFO
#define ENABLE_PRINTF_HEXDUMP
// cover art (cover_art.c): OBEX over L2CAP in enhanced retransmission mode
#define ENABLE_L2CAP_ENHANCED_RETRANSMISSION_MODE
#define ENABLE_GOEP_L2CAP
#define ENABLE_AVRCP_COVER_ART

// controller reports ACL max 1021 bytes x 8 packets (HANDOFF 4b); 4 = HCI ACL header
#define HCI_ACL_PAYLOAD_SIZE (1021 + 4)
#define HCI_INCOMING_PRE_BUFFER_SIZE 0

#define NVM_NUM_LINK_KEYS 16
#define NVM_NUM_DEVICE_DB_ENTRIES 16

#endif
