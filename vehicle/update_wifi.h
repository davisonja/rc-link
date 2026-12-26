// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Firmware upload over Wi-Fi, for a vehicle on the bench that is powered but
// not cabled to a computer. Compiled in only when RCLINK_VEHICLE_OTA is 1 in
// local.env; otherwise the request is ignored and USB is the only way in.
//
// The vehicle never joins Wi-Fi in normal running. On request it leaves the
// radio link, joins the network, and serves one upload page protected by a
// password (tools/vehicle-ota.sh). It restarts into the new image, or back
// into the old one if nothing arrives within five minutes.
#pragma once

bool updateWifiAvailable();
void updateWifiBegin();
void updateWifiPoll();
