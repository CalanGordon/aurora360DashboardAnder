/*
 * Nightsilk Stats - stage 2: the sensors and the files.
 *
 * The recorder is loaded into a game by PeerPressure and lives as long as
 * that game runs. Every 5 seconds its thread reads the temperatures,
 * memory, network counters and the running program, and it remembers the
 * last ten minutes as one point every 10 seconds. It keeps three files of
 * fixed size in Hdd1:\Nightsilk\. It never runs while Aurora is on
 * screen, so anything Aurora shows has to be read from these files.
 */
#ifndef NS_STAGE2_H
#define NS_STAGE2_H

#include "ns_core.h"

#define NS_PATH_SENS  NS_DIR "\\sens.txt"
#define NS_PATH_GAMES NS_DIR "\\games.txt"
#define NS_PATH_NOW   NS_DIR "\\now.txt"

/* One reading every 5 seconds. */
#define NS_TICK_MS 5000u
/* At most one write every 12 readings (60 s). */
#define NS_GAME_EVERY 12u

/*
 * sens.txt, 32 bytes: "NSSENS1 try=N off=H ok=H      \r\n".
 *   try  the sensor being called for the first time (0: none). If the
 *        console dies inside that call, the next start finds the number
 *        still here and switches that sensor off.
 *   off  sensors switched off, as bits in one hex digit.
 *   ok   sensors that have answered once and are not tried again.
 * Bit 0 temperatures, bit 1 memory, bit 2 wired network, bit 3 wireless.
 */
#define NS_SENS_SIZE 32u
#define NS_SENSOR_TEMPS  1u
#define NS_SENSOR_MEMORY 2u
#define NS_SENSOR_WIRED  3u
#define NS_SENSOR_WIFI   4u
#define NS_SENSOR_COUNT  4u

/*
 * games.txt: 200 lines of 160 bytes. A session is one run of one game
 * that lasted three minutes or more. Its line is its number modulo 200,
 * so the file holds the last 200 and never grows. The line is rewritten
 * once a minute while the game runs; nothing is written when the game
 * closes, so a line is up to two minutes behind the true end. Fields are
 * separated by '|' and have fixed widths:
 *
 *   G1|NNNNNN|TTTTTTTT|YYYY-MM-DD HH:MM:SS|SSSSSS|E|AAA PPP|AAA PPP|AAA PPP|AAA PPP|UUUU MMMM|RRRRRRRRR|XXXXXXXXX|name
 *
 *   NNNNNN    session number            TTTTTTTT  title id (hex)
 *   date      when the game was loaded, UTC
 *   SSSSSS    seconds from loading to the last time the line was written
 *   E         always R (kept so the columns stay where they were)
 *   AAA PPP   average and peak degrees C, four sensors in the order the
 *             console reports them (believed CPU, GPU, memory, case)
 *   UUUU MMMM peak memory used and total, MB
 *   RRRRRRRRR kB received, XXXXXXXXX kB sent (wired plus wireless)
 *   name      the end of the program's path, up to 48 characters
 */
#define NS_GAME_LINE   160u
#define NS_GAME_LINES  200u
#define NS_GAMES_SIZE  (NS_GAME_LINE * NS_GAME_LINES)
#define NS_GAME_NAME   48u

/*
 * now.txt: 70 lines of 80 bytes (5,600 bytes). Written four minutes into a
 * game and every second minute after, so in Aurora it shows the last
 * reading taken in the last game and the ten minutes before it.
 *
 *   lines 0 to 8   the latest reading as key=value text
 *   line 9         "hist points=NN step=10 s oldest first"
 *   lines 10 to 69 the last 60 points, one every 10 seconds, oldest first;
 *                  the lines after the last point are blank:
 *
 *   h|SSSSSS|CCC.C|GGG.G|RRR.R|BBB.B|MMMM|DDDDDD.D|UUUUUU.U
 *
 *   SSSSSS    seconds from loading the game to the point
 *   CCC.C ... degrees C, the four sensors in the console's order
 *   MMMM      memory used, MB
 *   DDDDDD.D  kB a second received, UUUUUU.U sent, over the 10 seconds
 *   A value that could not be read is dashes of the same width.
 */
#define NS_NOW_LINE  80u
#define NS_NOW_HEAD  9u
#define NS_HIST_POINTS 60u
/* One point every 2 readings (10 s). */
#define NS_HIST_EVERY 2u
#define NS_NOW_LINES (NS_NOW_HEAD + 1u + NS_HIST_POINTS)
#define NS_NOW_SIZE  (NS_NOW_LINE * NS_NOW_LINES)

/* The official dashboard's title id: never a game. */
#define NS_TITLE_DASHBOARD 0xFFFE07D1u

void ns_sens_format(ns_u8 out[NS_SENS_SIZE], ns_u32 trying, ns_u32 off, ns_u32 ok);
int ns_sens_parse(const ns_u8 *text, ns_u32 length, ns_u32 *trying, ns_u32 *off, ns_u32 *ok);

/*
 * The whole life of the stage 2 thread. On the console it returns only
 * when the start-up checks say stop (an NS_RUN_ value); once past them it
 * runs until the game closes.
 */
int ns_run_stage2(void);

#endif
