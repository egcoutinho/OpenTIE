#ifndef TIE_APP_APPLICATION_H
#define TIE_APP_APPLICATION_H

typedef struct TieLaunchOptions {
	const char* tie95_data;
	const char* tie98_data;
	const char* resource_root;
	const char* mission; /* Fly this mission at startup, such as "b12m1". */
} TieLaunchOptions;

int TieApplication_Run(const TieLaunchOptions* launch);

#endif
