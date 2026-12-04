/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _LINUX_NETDEVICE_XMIT_H
#define _LINUX_NETDEVICE_XMIT_H

#include <linux/android_kabi.h>

struct netdev_xmit {
	u16 recursion;
	u8  more;
#ifdef CONFIG_NET_EGRESS
	u8  skip_txqueue;
#endif
#if IS_ENABLED(CONFIG_NETFILTER)
	/* fills the hole after softnet_data::xmit, see below */
	ANDROID_KABI_IGNORE(1, u8 nf_xmit_skb_recursion);
#endif
};
ANDROID_KABI_BYTE_SIZE(netdev_xmit, 4);

#endif
