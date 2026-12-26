#ifndef TIE_REMASTER_FLIGHT_REMASTERED_SHIP_TABLE_H
#define TIE_REMASTER_FLIGHT_REMASTERED_SHIP_TABLE_H

/* Which TFTC-C model replaces each original one, and how it is made to fit. The importer converts the models of this
 * table (remastered_import/import.c), and remastered_fit.c gives them their size and place.
 *
 * The fits were measured by laying the outlines of both models over each other from above, from the side and from the
 * front, until they covered each other best. The big ships are hit where they are drawn, so a good fit is what keeps
 * their size as in the original game. Smaller craft are hit in a cube around the original. */

#include "tie_runtime/species_id.h"

#include <stdbool.h>
#include <stdint.h>

/* The asteroid fields use species 100 to 105, which species_id.h doesn't name. */
enum { TIE_REMASTERED_SHIP_ASTEROID = 100 };

typedef struct TieRemasteredShipEntry {
	uint16_t species;
	const char* model; /* FlightModels/<model>.opt in TFTC-C, ships/<model>.glb in the TFRemastered folder */
	/* The game's axes are the side, the length (-y is forward) and the height. */
	float size[3];   /* how much the model grows along each axis */
	float offset[3]; /* then moves, in OPT units */

	/* How many squadron colours the original shows (FG.camoflage). With 1, the ship always looks the same, even when
	 * TFTC-C has more colours for it. */
	uint32_t colours;

	/* How many parts the model has, for a ship in remastered_ship_parts.h, which names them by number. */
	uint32_t parts;

	/* The fields below are 0 when a ship doesn't need them. */

	/* For a model that was built facing another way: the model axis (1, 2 or 3, negative to reverse it) that becomes
	 * each of the game's axes. Not used together with stern_width or engine_size. */
	int8_t axes[3];
	/* size[0] is the width at the bow, and it changes evenly along the hull to this width at the stern. */
	float stern_width;
	/* Keeps the engine nozzles round on a hull that is stretched: each engine moves with the hull, but grows by this
	 * much both ways. The engines are the parts with engine glows, and each glow is the centre of one. */
	float engine_size;
	/* The first part and the number of parts that hold the engines and have no glow of their own. */
	uint8_t engine_mounts[2];
	/* How much higher than on the original a craft that docks with this one is drawn, in OPT units, because this hull
	 * is higher at the docking point (lower when negative). */
	float dock_lift;
} TieRemasteredShipEntry;

static const TieRemasteredShipEntry kTieRemasteredShips[] = {
	{ TIE_SPECIES_X_WING, "Xwing", { 1.0f, 1.0f, 1.0f }, { 0.0f, -28.0f, 0.0f }, .colours = 4, .parts = 46 },
	{ TIE_SPECIES_Y_WING, "Ywing", { 1.4f, 1.4f, 1.4f }, { 0.0f, -44.0f, 26.0f }, .colours = 4, .parts = 42 },
	{ TIE_SPECIES_A_WING, "Awing", { 1.35f, 1.35f, 1.35f }, { 0.0f, 27.0f, 1.0f },
	  .colours = 4, .parts = 37 },
	{ TIE_SPECIES_B_WING, "Bwing", { 1.0f, 1.0f, 1.0f }, { 0.0f, -10.0f, 0.0f }, .colours = 4, .parts = 31 },
	{ TIE_SPECIES_TIE_FIGHTER, "TieFighter", { 1.0f, 1.0f, 1.0f }, { 0.0f, 0.0f, 0.0f },
	  .colours = 4, .parts = 30 },
	{ TIE_SPECIES_TIE_INTERCEPTOR, "TieInterceptor", { 1.35f, 1.35f, 1.35f }, { 0.0f, -14.0f, -3.0f },
	  .colours = 4, .parts = 24 },
	{ TIE_SPECIES_TIE_BOMBER, "TieBomber", { 1.3f, 1.3f, 1.3f }, { 0.0f, 56.0f, 0.0f },
	  .colours = 4, .parts = 20 },
	{ TIE_SPECIES_TIE_ADVANCED, "TieAvenger", { 0.93f, 0.93f, 0.93f }, { 0.0f, 17.0f, 0.0f },
	  .colours = 4, .parts = 16 },
	{ TIE_SPECIES_TIE_DEFENDER, "TieDefender", { 0.9f, 0.9f, 0.9f }, { 0.0f, 13.0f, -4.0f },
	  .colours = 1, .parts = 20 },
	{ TIE_SPECIES_MISSILE_BOAT, "MissileBoat", { 1.0f, 1.0f, 1.0f }, { 0.0f, 21.0f, -25.0f },
	  .colours = 1, .parts = 31 },
	{ TIE_SPECIES_T_WING, "Twing", { 1.35f, 1.35f, 1.35f }, { 0.0f, 34.0f, -1.0f },
	  .colours = 4, .parts = 27 },
	{ TIE_SPECIES_Z_95_HEADHUNTER, "Z-95", { 1.18f, 1.18f, 1.18f }, { 0.0f, -105.0f, 11.0f },
	  .colours = 4, .parts = 22 },
	{ TIE_SPECIES_R_41_STARCHASER, "R41Starchaser", { 1.15f, 1.15f, 1.15f }, { 0.0f, -4.0f, 4.0f },
	  .colours = 4, .parts = 21 },
	{ TIE_SPECIES_ASSAULT_GUNBOAT, "AssaultGunboat", { 1.0f, 1.0f, 1.0f }, { 0.0f, -56.0f, 10.0f },
	  .colours = 4, .parts = 29 },
	{ TIE_SPECIES_SHUTTLE, "ShuttleTFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, -129.0f, -12.0f },
	  .colours = 1, .parts = 42, .dock_lift = 175.0f },
	{ TIE_SPECIES_ESCORT_SHUTTLE, "EscortShuttle", { 1.08f, 1.08f, 1.08f }, { 0.0f, -163.0f, 6.0f },
	  .colours = 1, .parts = 18 },
	{ TIE_SPECIES_PATROL_CRAFT, "SystemPatrolCraft", { 1.03f, 0.97f, 2.09f }, { 0.0f, 60.0f, 116.0f },
	  .colours = 1, .parts = 19, .engine_size = 1.47f, .dock_lift = 141.0f },
	{ TIE_SPECIES_SCOUT_CRAFT, "ScoutCraft", { 1.0f, 1.0f, 1.0f }, { 0.0f, 62.0f, -3.0f },
	  .colours = 1, .parts = 19 },
	{ TIE_SPECIES_TRANSPORT, "StormtrooperTransport", { 0.95f, 0.95f, 0.95f }, { 0.0f, -117.0f, -5.0f },
	  .colours = 1 },
	{ TIE_SPECIES_ASSAULT_TRANSPORT, "AssaultTransportTFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, 7.0f, 56.0f },
	  .colours = 1, .parts = 19 },
	{ TIE_SPECIES_ESCORT_TRANSPORT, "EscortTransport", { 1.0f, 1.0f, 1.0f }, { 0.0f, 1.0f, -4.0f },
	  .colours = 1, .parts = 27 },
	{ TIE_SPECIES_TUG, "Tug", { 1.0f, 1.0f, 1.0f }, { 0.0f, -65.0f, 17.0f }, .colours = 1 },
	{ TIE_SPECIES_UTILITY_TUG, "CombatUtilityVehicle", { 1.0f, 1.0f, 1.0f }, { 0.0f, 22.0f, 33.0f },
	  .colours = 1, .parts = 5 },
	{ TIE_SPECIES_CONTAINER_A, "ContainerBrick", { 1.0f, 1.0f, 1.0f }, { 0.0f, -4.0f, -61.0f }, .colours = 1 },
	{ TIE_SPECIES_CONTAINER_B, "ContainerHexBox", { 1.0f, 1.0f, 1.0f }, { 0.0f, -4.0f, 0.0f },
	  .colours = 1, .axes = { -2, 1, 3 } },
	{ TIE_SPECIES_CONTAINER_C, "ContainerTube", { 1.33f, 1.06f, 1.25f }, { 0.0f, 0.0f, 0.0f }, .colours = 1 },
	{ TIE_SPECIES_CONTAINER_D, "ContainerPronged", { 1.0f, 1.0f, 1.0f }, { 0.0f, 0.0f, 0.0f }, .colours = 1 },
	{ TIE_SPECIES_HEAVY_LIFTER, "HeavyLifter", { 1.19f, 1.0f, 0.92f }, { 0.0f, -3.0f, -62.0f },
	  .colours = 1, .engine_size = 1.05f },
	{ TIE_SPECIES_FREIGHTER, "BulkFreighter", { 0.94f, 0.82f, 0.89f }, { 0.0f, 35.0f, 50.0f }, .colours = 1,
	  .dock_lift = 165.0f },
	{ TIE_SPECIES_CARGO_FERRY, "CargoFerryTFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, 22.0f, 4.0f },
	  .colours = 1, .parts = 21 },
	{ TIE_SPECIES_MODULAR_CONVEYOR, "ModularConveyorTFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, -121.0f, -12.0f },
	  .colours = 1, .parts = 15 },
	{ TIE_SPECIES_CONTAINER_TRANSPORT, "ContainerTransport", { 1.29f, 0.79f, 1.46f }, { 0.0f, -11.0f, 44.0f },
	  .colours = 1, .parts = 24 },
	{ TIE_SPECIES_MUURIAN_TRANSPORT, "MuurianTransportTFTC-C", { 2.62f, 2.62f, 2.09f }, { 0.0f, 117.0f, -62.0f },
	  .colours = 1, .parts = 13 },
	{ TIE_SPECIES_CORELLIAN_TRANSPORT, "CorellianTransport2", { 1.0f, 1.0f, 1.0f }, { 0.0f, -80.0f, -62.0f },
	  .colours = 1, .parts = 44 },
	{ TIE_SPECIES_CORELLIAN_CORVETTE, "Corvette2TFTC-C", { 1.36f, 0.97f, 0.94f }, { 0.0f, -357.0f, -12.0f },
	  .colours = 1, .parts = 45, .engine_size = 1.1f, .engine_mounts = { 21, 12 }, .dock_lift = 83.0f },
	{ TIE_SPECIES_MODIFIED_CORVETTE, "ModCorvetteTFTC-C", { 1.4f, 1.03f, 1.02f }, { 0.0f, -160.0f, 318.0f },
	  .colours = 1, .parts = 33, .engine_size = 1.1f, .engine_mounts = { 9, 6 } },
	{ TIE_SPECIES_NEBULON_B_FRIGATE, "Frigate2CarrierTFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, -530.0f, -52.0f },
	  .colours = 1, .parts = 43, .dock_lift = -275.0f },
	{ TIE_SPECIES_NEBULON_B_2_FRIGATE, "ModFrigateTFTC-C", { 0.97f, 0.97f, 0.82f }, { 0.0f, 222.0f, 174.0f },
	  .colours = 1, .parts = 30, .engine_size = 0.89f },
	{ TIE_SPECIES_C_3_PASSENGER_LINER, "PassengerLiner", { 0.91f, 0.98f, 0.88f }, { 0.0f, -115.0f, 1.0f },
	  .colours = 1 },
	{ TIE_SPECIES_CARRACK_CRUISER, "CarrackCruiserTFTC-C", { 1.33f, 0.94f, 1.19f }, { 0.0f, -164.0f, 255.0f },
	  .colours = 1, .parts = 25, .engine_size = 1.26f },
	{ TIE_SPECIES_STRIKE_CRUISER, "StrikeCruiserTFTC-C", { 0.84f, 0.97f, 0.69f }, { 0.0f, 693.0f, 749.0f },
	  .colours = 1, .parts = 25, .engine_size = 0.76f },
	{ TIE_SPECIES_ESCORT_CARRIER, "EscortCarrierTFTC-C", { 0.94f, 1.0f, 0.92f }, { 0.0f, 76.0f, -209.0f },
	  .colours = 1, .parts = 21 },
	{ TIE_SPECIES_DREADNAUGHT, "Dreadnaught2TFTC-C", { 0.93f, 1.03f, 1.14f }, { 0.0f, -1462.0f, 433.0f },
	  .colours = 1, .parts = 36, .stern_width = 2.54f },
	{ TIE_SPECIES_CALAMARI_CRUISER, "CalamariCruiserNewTFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, 1961.0f, -906.0f },
	  .colours = 1, .parts = 48 },
	{ TIE_SPECIES_LIGHT_CALAMARI_CRUISER, "CalamariLightCruiserTFTC-C", { 1.12f, 1.03f, 0.78f },
	  { 0.0f, 2366.0f, -13.0f }, .colours = 1, .parts = 49, .engine_size = 0.93f },
	{ TIE_SPECIES_INTERDICTOR, "Interdictor2TFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, -2648.0f, 447.0f },
	  .colours = 1, .parts = 35 },
	{ TIE_SPECIES_VICTORY_STAR_DESTROYER, "VictoryStarDestroyerTFTC-C", { 0.8f, 1.0f, 0.89f },
	  { 0.0f, -4965.0f, -173.0f }, .colours = 1, .parts = 49, .engine_size = 0.84f },
	{ TIE_SPECIES_IMPERIAL_STAR_DESTROYER, "ImperialStarDestroyerTFTC-C", { 1.0f, 1.0f, 1.0f },
	  { 0.0f, -7000.0f, -600.0f }, .colours = 1, .parts = 78 },
	{ TIE_SPECIES_CONTAINER_E, "ContainerHemisphere", { 1.0f, 1.0f, 1.0f }, { 0.0f, 2.0f, -7.0f },
	  .colours = 1 },
	{ TIE_SPECIES_CONTAINER_F, "ContainerSlotted", { 1.0f, 1.0f, 1.0f }, { 0.0f, 0.0f, 0.0f }, .colours = 1 },
	{ TIE_SPECIES_CONTAINER_G, "ContainerHourglass", { 1.13f, 1.01f, 1.13f }, { 0.0f, 0.0f, 1.0f },
	  .colours = 1 },
	{ TIE_SPECIES_CONTAINER_H, "ContainerGem", { 1.0f, 1.0f, 1.0f }, { 0.0f, 0.0f, 50.0f }, .colours = 1 },
	{ TIE_SPECIES_CONTAINER_I, "ContainerYshaped", { 1.0f, 1.0f, 1.0f }, { 0.0f, 0.0f, -73.0f }, .colours = 1 },
	{ TIE_SPECIES_PLATFORM_XQ1, "Platform1TFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, -472.0f, -230.0f },
	  .colours = 1, .parts = 37 },
	{ TIE_SPECIES_PLATFORM_XQ2, "Platform2TFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, -833.0f, 9.0f },
	  .colours = 1, .parts = 40 },
	{ TIE_SPECIES_PLATFORM_XQ3, "Platform3TFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, -596.0f, -705.0f },
	  .colours = 1, .parts = 49 },
	{ TIE_SPECIES_PLATFORM_XQ4, "Platform4TFTC-C", { 1.03f, 0.95f, 0.92f }, { 0.0f, -801.0f, -208.0f },
	  .colours = 1, .parts = 43 },
	{ TIE_SPECIES_PLATFORM_XQ5, "Platform5TFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, -16.0f, 85.0f },
	  .colours = 1, .parts = 21 },
	{ TIE_SPECIES_PLATFORM_XQ6, "Platform6TFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, -513.0f, -750.0f },
	  .colours = 1, .parts = 46 },
	{ TIE_SPECIES_PLATFORM_1, "AsteroidBaseTFTC-C", { 1.0f, 1.0f, 1.0f }, { 0.0f, 3005.0f, -3095.0f },
	  .colours = 1, .parts = 33 },
	{ TIE_SPECIES_PLATFORM_2, "AsteroidLaserBattery", { 1.0f, 1.0f, 1.0f }, { 0.0f, 67.0f, -32.0f },
	  .colours = 1, .parts = 5 },
	{ TIE_SPECIES_PLATFORM_3, "AsteroidWarheadLauncher", { 1.0f, 1.0f, 1.0f }, { 0.0f, -55.0f, 76.0f },
	  .colours = 1, .parts = 2 },
	{ TIE_SPECIES_FACTORY, "Factory", { 1.0f, 1.0f, 1.0f }, { 0.0f, 0.0f, 2.0f }, .colours = 1, .parts = 62 },
	{ TIE_SPECIES_COMM_SATELLITE_1, "SatB", { 0.5f, 0.5f, 0.5f }, { 0.0f, 4.0f, 37.0f },
	  .colours = 1, .axes = { -1, -2, 3 } },
	{ TIE_SPECIES_MINE_1, "MineA", { 0.82f, 0.82f, 0.82f }, { 0.0f, 7.0f, 11.0f }, .colours = 1 },
	{ TIE_SPECIES_MINE_2, "MineB", { 0.8f, 0.8f, 0.8f }, { 0.0f, 5.0f, 18.0f }, .colours = 1 },
	{ TIE_SPECIES_MINE_3, "MineC", { 0.6f, 0.6f, 0.6f }, { 0.0f, -121.0f, 10.0f },
	  .colours = 1, .axes = { -2, 3, -1 } },
	{ TIE_SPECIES_PROBE_1, "Probe", { 0.86f, 0.86f, 0.86f }, { 0.0f, -25.0f, -2.0f },
	  .colours = 1, .axes = { -3, -2, -1 } },
	{ TIE_SPECIES_PROBE_2, "ProbeCapsule", { 0.91f, 0.91f, 0.91f }, { 0.0f, 0.0f, 13.0f },
	  .colours = 1, .axes = { 1, 3, -2 } },
	{ TIE_SPECIES_NAV_BUOY_1, "ProbeCapsule", { 0.91f, 0.91f, 0.91f }, { 0.0f, 0.0f, 13.0f },
	  .colours = 1, .axes = { 1, 3, -2 } },
	{ TIE_SPECIES_NAV_BUOY_2, "ProbeCapsule", { 0.91f, 0.91f, 0.91f }, { 0.0f, 0.0f, 13.0f },
	  .colours = 1, .axes = { 1, 3, -2 } },
	{ TIE_REMASTERED_SHIP_ASTEROID, "AsteroidHR2", { 0.263f, 0.297f, 0.391f }, { 0.0f, 13.0f, -21.0f },
	  .colours = 1, .axes = { 2, -3, -1 } },
	{ TIE_REMASTERED_SHIP_ASTEROID + 1, "AsteroidHR4", { 0.763f, 0.845f, 0.437f }, { 0.0f, 38.0f, -333.0f },
	  .colours = 1, .axes = { -3, 1, -2 } },
	{ TIE_REMASTERED_SHIP_ASTEROID + 2, "AsteroidHR1", { 0.832f, 1.166f, 0.973f }, { 0.0f, 219.0f, -109.0f },
	  .colours = 1, .axes = { -3, -2, -1 } },
	{ TIE_REMASTERED_SHIP_ASTEROID + 3, "AsteroidHR1", { 1.166f, 0.96f, 0.883f }, { 0.0f, -117.0f, -147.0f },
	  .colours = 1, .axes = { -2, 3, -1 } },
	{ TIE_REMASTERED_SHIP_ASTEROID + 4, "AsteroidHR1", { 1.068f, 0.649f, 1.166f }, { 0.0f, -72.0f, -488.0f },
	  .colours = 1, .axes = { -3, -1, 2 } },
	{ TIE_REMASTERED_SHIP_ASTEROID + 5, "AsteroidHR2", { 1.783f, 1.088f, 1.398f }, { 0.0f, -15.0f, -211.0f },
	  .colours = 1, .axes = { 3, -2, 1 } },
};
#define TIE_REMASTERED_SHIP_COUNT (sizeof kTieRemasteredShips / sizeof kTieRemasteredShips[0])

/* Whether the ship uses the effect pictures (hull wear and moving lights). The asteroids only have fine detail there and
 * the factory only slow lights, 53 and 75 MB of pictures, so those aren't imported. */
static inline bool TieRemasteredShip_HasEffects(const TieRemasteredShipEntry* entry) {
	return entry->species != TIE_SPECIES_FACTORY &&
		   (entry->species < TIE_REMASTERED_SHIP_ASTEROID || entry->species > TIE_REMASTERED_SHIP_ASTEROID + 5);
}

#endif
