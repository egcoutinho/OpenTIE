#ifndef TIE_REMASTER_FLIGHT_COCKPIT_RADAR_SCOPE_H
#define TIE_REMASTER_FLIGHT_COCKPIT_RADAR_SCOPE_H

/* The radar scope art of the 3D cockpit screens: images 4500 (left radar) and 400 (right radar) of group 12000
 * in TFTC-C's Resdata/Hud_XWAU.dat (HUD.DAT as a fallback), the ones OpenXWA draws. The importer writes each as
 * "TRS1" and then 128 x 128 straight-alpha RGBA bytes. */
#define TIE_RADAR_SCOPE_MAGIC "TRS1"
#define TIE_RADAR_SCOPE_SIZE 128
#define TIE_RADAR_SCOPE_BYTES (4 + TIE_RADAR_SCOPE_SIZE * TIE_RADAR_SCOPE_SIZE * 4)

/* Where the importer puts them, relative to the Remastered folder (index 0 = left radar). */
#define TIE_RADAR_SCOPE_FILE_LEFT "cockpits/radar_scope_left.rgba"
#define TIE_RADAR_SCOPE_FILE_RIGHT "cockpits/radar_scope_right.rgba"
#define TIE_RADAR_SCOPE_IMAGE_LEFT 4500
#define TIE_RADAR_SCOPE_IMAGE_RIGHT 400

#endif
