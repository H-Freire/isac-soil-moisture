// SPDX-FileCopyrightText: 2026 Henrique Freire <hfreire10@hotmail.com>
//
// SPDX-License-Identifier: MIT

#pragma once

#include <inttypes.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#include <wifi_sensing.h>

#define LORA_NODE DT_ALIAS(lora0)

typedef struct {
  atomic_t refs;
  uint8_t data[MSG_HDR_SIZE + 1 + MAX_MSG_PAYLOAD * CSI_DATA_SIZE];
} csi_item_t;

extern struct k_event g_ap_events;
extern struct k_msgq g_lora_msgq;
extern struct k_msgq g_storage_msgq;
extern struct k_mem_slab g_csi_slab;

void release_item(csi_item_t *item);
void create_storage_thread(void);
void ap_init(void);
int sd_card_init(void);
int rtc_sync(void);
uint64_t get_timestamp(void);
int get_current_utc(char *buf, size_t buf_size);
