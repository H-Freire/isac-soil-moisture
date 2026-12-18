// SPDX-FileCopyrightText: 2026 Henrique Freire <hfreire10@hotmail.com>
//
// SPDX-License-Identifier: MIT

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/disk_access.h>

#include <ff.h>

#include <wifi_sensing.h>

#include "relay.h"

#define STORAGE_PRIORITY   5
#define STORAGE_STACK_SIZE 4096

#define DISK_DRIVE_NAME "SD"
#define DISK_MOUNT_PT   "/" DISK_DRIVE_NAME ":"

typedef struct {
  bool is_open;
  uint32_t key;
  struct fs_file_t file;
} file_node_t;

LOG_MODULE_DECLARE(relay);

static FATFS s_fat_fs;
static struct fs_mount_t s_mp = {
    .type      = FS_FATFS,
    .fs_data   = &s_fat_fs,
    .mnt_point = DISK_MOUNT_PT,
};

static void storage_thread(void *p1, void *p2, void *p3);

static struct k_thread s_storage_thread;

struct z_thread_stack_element __attribute__((section(".bss")))
__aligned(ARCH_THREAD_STACK_OBJ_ALIGN(ARCH_THREAD_STACK_SIZE_ADJUST((STORAGE_STACK_SIZE) +
                                                                    K_THREAD_STACK_RESERVED)))
    storage_stack[K_THREAD_STACK_LEN(STORAGE_STACK_SIZE)];

void create_storage_thread(void) {
  k_thread_create(&s_storage_thread, storage_stack, K_THREAD_STACK_SIZEOF(storage_stack),
                  storage_thread, NULL, NULL, NULL, STORAGE_PRIORITY, 0, K_NO_WAIT);
}

int sd_card_init(void) {
  int ret = disk_access_ioctl(DISK_DRIVE_NAME, DISK_IOCTL_CTRL_INIT, NULL);
  if (ret < 0) {
    LOG_ERR("Failed to initialize SD card: %d", ret);
    return ret;
  }

  ret = fs_mount(&s_mp);
  if (ret < 0) {
    LOG_ERR("Failed to mount SD card: %d", ret);
    return ret;
  }

  LOG_INF("SD card mounted successfully");
  return 0;
}

static void storage_thread(void *p1 __unused, void *p2 __unused, void *p3 __unused) {
  csi_item_t *pkt;
  // Lower half corresponds to CSI files, while the upper half corresponds to reference sensors
  file_node_t open_files[2 * MAX_DEVICES] = {};

  if (sd_card_init() < 0) {
    return;
  }

  while (true) {
    void *write_data;
    size_t write_size, start_idx, end_idx;
    const uint8_t (*mac_addr)[MAC_ADDR_LEN];

    if (k_msgq_get(&g_storage_msgq, &pkt, K_FOREVER)) {
      LOG_ERR("Failed to acquire message for storage");
      continue;
    }

    const msg_t *const msg = (const msg_t *)pkt->data;
    switch (msg->hdr.id) {
    case MSG_ID_CSI: {
      start_idx  = 0;
      end_idx    = MAX_DEVICES;
      write_data = (void *)msg->payload.csi.data;
      write_size = msg->payload.csi.count * CSI_DATA_SIZE;
      mac_addr   = &msg->payload.csi.data[0].mac;
      break;
    }
    case MSG_ID_SENSORS: {
      start_idx  = MAX_DEVICES;
      end_idx    = 2 * MAX_DEVICES;
      write_data = (void *)&msg->payload.sensor;
      write_size = SENSOR_DATA_SIZE;
      mac_addr   = &msg->payload.sensor.mac;
      break;
    }
    default: {
      LOG_WRN("Storage unrecognized message type");
      release_item(pkt);
      continue;
    }
    }

    uint32_t dev_key = ((uint32_t)(*mac_addr)[2] << 24) | ((uint32_t)(*mac_addr)[3] << 16) |
                       ((uint32_t)(*mac_addr)[4] << 8) | (uint32_t)(*mac_addr)[5];

    int8_t free_idx   = -1;
    int8_t target_idx = -1;

    /* Search for an open file */
    for (size_t i = start_idx; i < end_idx; i++) {
      if (open_files[i].is_open && open_files[i].key == dev_key) {
        target_idx = i;
        break;
      }
      if (!open_files[i].is_open && free_idx == -1) {
        free_idx = i;
      }
    }

    /* Create new file (none open for the given device) */
    if (target_idx == -1) {
      if (free_idx != -1) {
        char file_path[40];

        /*
         * Filename for MAC address 01:23:45:67:89:AB
         *
         * CSI    file: 01-23-45-67-89-ab_csi.bin
         * Sensor file: 01-23-45-67-89-ab_sensor.bin
         *
         */
        snprintf(file_path, sizeof(file_path),
                 DISK_MOUNT_PT "/" MACSTR "%s"
                               ".bin",
                 MAC2STR(*mac_addr), free_idx < MAX_DEVICES ? "_csi" : "_sensor");

        fs_file_t_init(&open_files[free_idx].file);

        int err =
            fs_open(&open_files[free_idx].file, file_path, FS_O_CREATE | FS_O_APPEND | FS_O_WRITE);
        if (!err) {
          target_idx                   = free_idx;
          open_files[free_idx].key     = dev_key;
          open_files[free_idx].is_open = true;

          LOG_INF("Opened new file stream for " MACSTR " at index %d", MAC2STR(*mac_addr),
                  target_idx);
        } else {
          LOG_ERR("Failed to open file %s (%d)", file_path, err);
          release_item(pkt);
          continue;
        }
      } else {
        LOG_ERR("Max devices reached. Cannot open new file");
        release_item(pkt);
        continue;
      }
    }

    uint64_t time = get_timestamp();

    fs_write(&open_files[target_idx].file, &time, sizeof(time));
    fs_write(&open_files[target_idx].file, write_data, write_size);
    fs_sync(&open_files[target_idx].file);

    if (atomic_dec(&pkt->refs) == 1) {
      k_mem_slab_free(&g_csi_slab, (void *)pkt);
    }
  }
}
