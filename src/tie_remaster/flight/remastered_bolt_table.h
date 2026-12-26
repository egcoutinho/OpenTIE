#ifndef TIE_REMASTER_FLIGHT_REMASTERED_BOLT_TABLE_H
#define TIE_REMASTER_FLIGHT_REMASTERED_BOLT_TABLE_H

/* The TFTC-C models of the shots, and which of their colours each craft fires. The importer converts the models of this
 * table (remastered_import/import.c). They have the size and the origin of the original ones, so nothing is fitted. */

#include "tie_runtime/species_id.h"

#include <stdint.h>

/* The columns of TieRemasteredBoltPalette, named after TFTC-C's object types 280 to 285 and 288 to 290. A gun with a
 * full charge fires the TURBO one. */
typedef enum TieRemasteredBoltWeapon {
	TIE_BOLT_REBEL,			/* 280 */
	TIE_BOLT_REBEL_TURBO,	/* 281 */
	TIE_BOLT_EMPIRE,		/* 282 */
	TIE_BOLT_EMPIRE_TURBO,	/* 283 */
	TIE_BOLT_ION,			/* 284 */
	TIE_BOLT_ION_TURBO,		/* 285 */
	TIE_BOLT_REBEL_HEAVY,	/* 288 */
	TIE_BOLT_EMPIRE_HEAVY,	/* 289 */
	TIE_BOLT_ION_HEAVY,		/* 290 */
	TIE_BOLT_WARHEAD,		/* always the same colour */
} TieRemasteredBoltWeapon;

typedef struct TieRemasteredBoltEntry {
	uint16_t species;
	const char* model; /* FlightModels/<model>.opt in TFTC-C, ships/bolts/<model>.glb in the TFRemastered folder */
	TieRemasteredBoltWeapon weapon;
} TieRemasteredBoltEntry;

/* FlightModels/EQUIPMENT0.LST of TFTC-C has the same weapons in the same order. */
static const TieRemasteredBoltEntry kTieRemasteredBolts[] = {
	{ TIE_SPECIES_PROJECTILE_REBEL_LASER, "RebelLaser280", TIE_BOLT_REBEL },
	{ TIE_SPECIES_PROJECTILE_REBEL_TURBOLASER, "TurboRebelLaser281", TIE_BOLT_REBEL_TURBO },
	{ TIE_SPECIES_PROJECTILE_IMPERIAL_LASER, "EmpireLaser282", TIE_BOLT_EMPIRE },
	{ TIE_SPECIES_PROJECTILE_IMPERIAL_TURBOLASER, "TurboEmpireLaser283", TIE_BOLT_EMPIRE_TURBO },
	{ TIE_SPECIES_PROJECTILE_ION_CANNON, "LaserIon", TIE_BOLT_ION },
	{ TIE_SPECIES_PROJECTILE_TURBO_ION_CANNON, "LaserIonTurbo", TIE_BOLT_ION_TURBO },
	{ TIE_SPECIES_PROJECTILE_REBEL_TURBOLASER_2, "SuperRebelLaser288", TIE_BOLT_REBEL_HEAVY },
	{ TIE_SPECIES_PROJECTILE_IMPERIAL_TURBOLASER_2, "SuperEmpireLaser289", TIE_BOLT_EMPIRE_HEAVY },
	{ TIE_SPECIES_PROJECTILE_TURBO_ION_CANNON_2, "SuperIonCannonLaser290", TIE_BOLT_ION_HEAVY },
	{ TIE_SPECIES_PROJECTILE_PROTON_TORPEDO, "ProtonTorpedo", TIE_BOLT_WARHEAD },
	{ TIE_SPECIES_PROJECTILE_CONCUSSION_MISSILE, "ConcussionMissile", TIE_BOLT_WARHEAD },
	{ TIE_SPECIES_PROJECTILE_ADVANCED_PROTON_TORPEDO, "AdvancedTorpedo", TIE_BOLT_WARHEAD },
	{ TIE_SPECIES_PROJECTILE_ADVANCED_CONCUSSION_MISSILE, "AdvancedMissile", TIE_BOLT_WARHEAD },
	{ TIE_SPECIES_PROJECTILE_SPACE_BOMB, "SpaceBomb", TIE_BOLT_WARHEAD },
	{ TIE_SPECIES_PROJECTILE_HEAVY_ROCKET, "HeavyRocket", TIE_BOLT_WARHEAD },
	{ TIE_SPECIES_PROJECTILE_MAGNETIC_PULSE, "MagPulse", TIE_BOLT_WARHEAD },
};
#define TIE_REMASTERED_BOLT_COUNT (sizeof kTieRemasteredBolts / sizeof kTieRemasteredBolts[0])

/* The number of a model's colour for each weapon: [WeaponColor] in FlightModels/<craft>.ini of TFTC-C. */
typedef struct TieRemasteredBoltPalette {
	uint8_t first, last; /* the shooters' species */
	uint8_t colour[TIE_BOLT_WARHEAD];
} TieRemasteredBoltPalette;

/* The first line that has the shooter counts. A shooter in none of them fires colour 0. */
static const TieRemasteredBoltPalette kTieRemasteredBoltPalettes[] = {
	/* The craft whose ion cannons differ from the other small craft's. */
	{ TIE_SPECIES_Y_WING, TIE_SPECIES_Y_WING, { 1, 2, 10, 0, 1, 1 } },
	{ TIE_SPECIES_B_WING, TIE_SPECIES_B_WING, { 1, 2, 10, 0, 1, 1 } },
	{ TIE_SPECIES_ESCORT_SHUTTLE, TIE_SPECIES_ESCORT_SHUTTLE, { 1, 2, 10, 0, 1, 1 } },
	{ TIE_SPECIES_ASSAULT_GUNBOAT, TIE_SPECIES_ASSAULT_GUNBOAT, { 1, 2, 10, 0, 3, 3 } },
	{ TIE_SPECIES_PATROL_CRAFT, TIE_SPECIES_PATROL_CRAFT, { 1, 2, 10, 0, 3, 3 } },
	{ TIE_SPECIES_SCOUT_CRAFT, TIE_SPECIES_SCOUT_CRAFT, { 0 } },
	/* The other fighters, shuttles, transports and small freighters. */
	{ TIE_SPECIES_X_WING, TIE_SPECIES_ESCORT_TRANSPORT, { 1, 2, 10, 0 } },
	{ TIE_SPECIES_CARGO_FERRY, TIE_SPECIES_MUURIAN_TRANSPORT, { 1, 2, 10, 0 } },
	{ TIE_SPECIES_UTILITY_TUG, TIE_SPECIES_UTILITY_TUG, { 3, 3, 3, 3, 0, 0, 3, 3, 3 } },
	/* The big ships and the platforms. */
	{ TIE_SPECIES_NEBULON_B_FRIGATE, TIE_SPECIES_NEBULON_B_FRIGATE, { 0, 0, 0, 0, 0, 0, 9, 12 } },
	{ TIE_SPECIES_C_3_PASSENGER_LINER, TIE_SPECIES_C_3_PASSENGER_LINER, { 0 } },
	{ TIE_SPECIES_ESCORT_CARRIER, TIE_SPECIES_ESCORT_CARRIER, { 0, 0, 0, 0, 3, 3 } },
	{ TIE_SPECIES_CORELLIAN_CORVETTE, TIE_SPECIES_SUPER_STAR_DESTROYER, { 0, 9, 0, 7, 0, 0, 12, 8 } },
	{ TIE_SPECIES_PLATFORM_XQ1, TIE_SPECIES_PLATFORM_XQ6, { 0, 9, 0, 7, 0, 0, 12, 8 } },
	{ TIE_SPECIES_PLATFORM_1, TIE_SPECIES_PLATFORM_1, { 3, 3, 3, 3, 3, 3, 3, 3, 3 } },
	{ TIE_SPECIES_PLATFORM_2, TIE_SPECIES_PLATFORM_2, { 1, 1, 1, 1, 1, 1, 1, 1, 1 } },
	{ TIE_SPECIES_FACTORY, TIE_SPECIES_FACTORY, { 0, 9, 0, 7, 0, 0, 12, 8 } },
	{ TIE_SPECIES_MINE_1, TIE_SPECIES_MINE_5, { 9, 9, 7, 7, 0, 0, 12, 8 } },
};
#define TIE_REMASTERED_BOLT_PALETTE_COUNT (sizeof kTieRemasteredBoltPalettes / sizeof kTieRemasteredBoltPalettes[0])

#endif
