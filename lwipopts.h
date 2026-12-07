// lwipopts.h - settings for the lwIP network stack (required by pico_cyw43_arch_lwip_*).
// From the wireless prototype, but trimmed hard: the game leaves very little RAM free, and the
// boards only ever send tiny UDP packets to each other.
//   VGA board       = Wi-Fi access point, 192.168.4.1
//   Slingshot board = joins that network,  192.168.4.2  (set in CMakeLists.txt)
#ifndef _LWIPOPTS_H
#define _LWIPOPTS_H

#define NO_SYS                      1
#define LWIP_SOCKET                 0
#define LWIP_NETCONN                0
#define MEM_LIBC_MALLOC             0
#define MEM_ALIGNMENT               4
#define MEM_SIZE                    2048   // lwIP's own heap (outgoing packets + ARP replies). 1200 was too small:
                                           // the link died for good after a few minutes.
#define PBUF_POOL_SIZE              8      // incoming packet buffers (~600 B each)
#define MEMP_NUM_ARP_QUEUE          4

#define LWIP_ARP                    1
#define LWIP_ETHERNET               1
#define LWIP_ICMP                   1      // lets you ping the boards
#define LWIP_RAW                    0
#define LWIP_UDP                    1
#define LWIP_TCP                    0      // not used

#define LWIP_DHCP                   0      // static IPs, no router needed
#define LWIP_DNS                    0
#define LWIP_IPV4                   1
#define LWIP_IPV6                   0

#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_NETIF_LINK_CALLBACK    1
#define LWIP_NETIF_HOSTNAME         1
#define LWIP_NETIF_TX_SINGLE_PBUF   1
#define LWIP_CHKSUM_ALGORITHM       3

#define LWIP_STATS                  0
#define LWIP_DEBUG                  0

#endif
