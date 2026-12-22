#ifndef BTSINK_COVER_ART_H
#define BTSINK_COVER_ART_H

#include <stdint.h>
#include "bluetooth.h"

// S6: AVRCP 1.6 cover art. A second connection to the phone (BIP over OBEX over L2CAP ERTM) that fetches the image
// belonging to the handle in the track metadata (attribute 8). Phones only hand out handles while this connection
// is up, so media_ctl.c requests the metadata again when on_ready fires.
//
// The image is saved as <state_dir>/artwork-<n>.jpg. n changes with every image, so a new path means a new image;
// the previous file is deleted.

void cover_art_setup(const char * state_dir, void (*on_ready)(void), void (*on_changed)(void));   // before power on
void cover_art_connect(bd_addr_t addr);         // AVRCP is up. No-op while connected; gives up after repeated failures
void cover_art_avrcp_released(void);            // AVRCP is gone: close, forget the image
int cover_art_connected(void);
void cover_art_set_handle(const char * handle); // from the current track's metadata; "" = the track has no image
const char * cover_art_path(void);              // current image file, NULL if none
void cover_art_shutdown(void);                  // delete the image file

#endif
