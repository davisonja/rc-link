// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#ifndef RCLINK_BT_PAD_H
#define RCLINK_BT_PAD_H

#include <stdbool.h>
#include <stdint.h>

#include <uni.h>

#include "rclink_spi.h"

struct uni_platform* bt_pad_platform(void);
void bt_pad_snapshot(rclink_spi_control_t* controls,
                                   bool* connected);

#endif
