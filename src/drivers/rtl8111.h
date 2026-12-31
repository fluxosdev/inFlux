#pragma once

/* Look for Realtek RTL8111 network cards, and start to use them. net_init() has to come first. */
void rtl8111_init(void);
