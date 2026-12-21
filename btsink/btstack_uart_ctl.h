/*
 * btstack_uart_ctl.h
 *
 * btstack_uart_t driver that talks to the BCM4334 through the iOS kernel control
 * "com.apple.uart.bluetooth" instead of a tty. Pair it with BTstack's stock H4 transport:
 *
 *     hci_init(hci_transport_h4_instance_for_uart(btstack_uart_ctl_instance()), &config);
 *
 * The recipe is the one traced from Apple's BlueTool (see HANDOFF.md section 4, tools/hci_probe.c).
 * com.apple.BTServer must be unloaded: the control is exclusive.
 */
#ifndef BTSTACK_UART_CTL_H
#define BTSTACK_UART_CTL_H

#include "btstack_uart.h"

#ifdef __cplusplus
extern "C" {
#endif

const btstack_uart_t * btstack_uart_ctl_instance(void);

#ifdef __cplusplus
}
#endif

#endif
