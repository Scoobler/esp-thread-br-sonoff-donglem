/* SPDX-License-Identifier: CC0-1.0 */

#include "dongle_eth_link.h"
#include "sdkconfig.h"

#if CONFIG_ESP_BR_BOARD_ETH_IP101

#include "example_common_private.h"
#include "protocol_examples_common.h"

esp_err_t dongle_eth_link_connect(void)
{
    return example_ethernet_connect();
}

#endif
