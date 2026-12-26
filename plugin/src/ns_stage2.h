/*
 * Nightsilk Stats - stage 2: the sensors and the files.
 *
 * Every 5 seconds the thread reads the temperatures, memory, network
 * counters and the running program. It keeps three files of fixed size in
 * Hdd1:\Nightsilk\ and, only if Aurora's own nightsilk.xml already
 * exists, refreshes that file while Aurora is on screen.
 */
#ifndef NS_STAGE2_H
#define NS_STAGE2_H

#include "ns_core.h"

#define NS_PATH_SENS  NS_DIR "\\sens.txt"
#define NS_PATH_GAMES NS_DIR "\\games.txt"
#define NS_PATH_NOW   NS_DIR "\\now.txt"

/* One reading every 5 seconds. */
#define NS_TICK_MS 5000u
/* Away from games: now.txt and the ticker file every 3 readings (15 s). */
#define NS_HOME_EVERY 3u
/* In a game: at most one write every 12 readings (60 s). */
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
 * games.txt: 200 lines of 160 bytes. A session's line is its number
 * modulo 200, so the file holds the last 200 and never grows. Fields are
 * separated by '|' and have fixed widths:
 *
 *   G1|NNNNNN|TTTTTTTT|YYYY-MM-DD HH:MM:SS|SSSSSS|E|AAA PPP|AAA PPP|AAA PPP|AAA PPP|UUUU MMMM|RRRRRRRRR|XXXXXXXXX|name
 *
 *   NNNNNN    session number            TTTTTTTT  title id (hex)
 *   date      start, UTC                SSSSSS    length in seconds
 *   E         R while running, E once ended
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

/* now.txt: 9 lines of 80 bytes, the latest reading as key=value text. */
#define NS_NOW_LINE  80u
#define NS_NOW_LINES 9u
#define NS_NOW_SIZE  (NS_NOW_LINE * NS_NOW_LINES)

/* Aurora's ticker file, written at this size, in the format Main.lua uses. */
#define NS_XML_SIZE 1024u
#define NS_XML_TAIL "\\Plugins\\WebRoot\\nightsilk.xml"

/* The official dashboard's title id: never a game. */
#define NS_TITLE_DASHBOARD 0xFFFE07D1u

void ns_sens_format(ns_u8 out[NS_SENS_SIZE], ns_u32 trying, ns_u32 off, ns_u32 ok);
int ns_sens_parse(const ns_u8 *text, ns_u32 length, ns_u32 *trying, ns_u32 *off, ns_u32 *ok);

/*
 * The whole life of the stage 2 thread. On the console it returns only
 * when the start-up checks say stop (an NS_RUN_ value); once past them it
 * runs until power-off.
 */
int ns_run_stage2(void);

#endif
