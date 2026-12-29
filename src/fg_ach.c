/* Recomp Achievements: tells RecompLauncher when an area of the story is finished. Started any other way, the library
 * does nothing. The list that gives each event its name and points is achievements/list.json.
 *
 * The title keeps the game being played at [0x1373F8], and the four saved ones, laid out alike, at [0x1373FC]...:
 *   +0x1440  the levels reached so far, in the story's order: 14 bytes each, the name ("11_01") first
 *   +0x1B40  how many (16 bits)
 * A level is added when the story gets to it, so an area is finished once the first level after it is there. Some areas
 * are visited more than once: it is their last visit that counts. What a loaded game already had is told apart. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "recomp/gen/recomp_types.h"
#include "rl_achievements.h"

#define LEVELS 128
static const struct { const char *next, *event; } s_area[] = {
    { "11_01", "house_done" }, { "14_01", "hospital_done" }, { "15_01", "police_done" }, { "15_08", "cheesies_done" },
    { "21_05", "inside_peter_done" }, { "30_01", "channel5_done" }, { "40_01", "geronimos_done" }, { "32_01", "lair_done" },
    { "32_04", "dog_track_done" }, { "43_01", "docks_done" } };
#define LAST_LEVEL "43_04"      /* then the fights ("44_..."), which are not in the list, and the credits */

static char s_seen[LEVELS][6], s_before[LEVELS][6]; static int s_count, s_count_before, s_loaded, s_other;

static void name_at(uint32_t a, char *out) { int i; for (i = 0; i < 5 && (out[i] = (char)MEM8(a + i)); i++) ; out[i] = 0; }

static void tell(const char *event, int earlier)
{
    fprintf(stderr, "[ACH] %s%s\n", event, earlier ? " (already in this save)" : "");
    if (earlier) rl_ach_event_earlier(event); else rl_ach_event(event);
}

static void tell_areas(int from, int earlier)
{
    int i; size_t k;
    for (i = from; i < s_count; i++) for (k = 0; k < sizeof s_area / sizeof *s_area; k++)
        if (!strcmp(s_seen[i], s_area[k].next)) tell(s_area[k].event, earlier);
}

/* What the title's list holds now. What is new in it is told, unless it is another game's. */
static void look(int other)
{
    static char now[LEVELS][6]; uint32_t g = MEM32(0x1373F8); int n, i, same;
    if (g < 0x10000 || g > 0x3F00000) return;
    n = MEM16(g + 0x1B40);
    if (n > LEVELS || (n == s_count && !other)) return;
    memset(now, 0, sizeof now);
    for (i = 0; i < n; i++) name_at(g + 0x1440 + i * 14, now[i]);
    for (same = 0; same < n && same < s_count && !strcmp(now[same], s_seen[same]); same++) ;
    if (same < s_count) other = 1;                          /* not the one going on: nothing was earned */
    memcpy(s_seen, now, sizeof now); s_count = n;
    if (!other) tell_areas(same, 0);
}

static int at_last_level(void) { return s_count > 0 && !strcmp(s_seen[s_count - 1], LAST_LEVEL); }

void fg_ach_init(void) { if (rl_ach_init("", NULL, NULL)) fprintf(stderr, "[ACH] connected to RecompLauncher\n"); }

/* Each step of the game. */
void fg_ach_step(void) { look(0); rl_ach_frame(); }

/* A film begins. */
void fg_ach_film(uint32_t name)
{
    static const char credits[] = "FG_Credits"; int i;
    for (i = 0; credits[i] && MEM8(name + i) == (uint8_t)credits[i]; i++) ;
    look(0);
    if (!credits[i] && at_last_level()) { tell("playground_done", 0); tell("game_done", 0); }
}

/* A saved game takes the place of the one being played: one of the player's, or the automatic one. The title does this
 * for each it shows in its list of them too, then puts the first back, so only the next level to open (below) settles it. */
static void before(void) { look(0); if (!s_loaded) { memcpy(s_before, s_seen, sizeof s_seen); s_count_before = s_count; } }
static void after(void)
{
    look(1); s_loaded = 1;
    s_other = s_count != s_count_before || memcmp(s_seen, s_before, s_count * sizeof *s_seen);
}
extern void sub_00044350_orig(void), sub_00044390_orig(void);
void sub_00044350(void) { before(); sub_00044350_orig(); after(); }
void sub_00044390(void) { before(); sub_00044390_orig(); after(); }

/* Opens one of a level's files; the second argument has its name at +0x10. */
extern void sub_00071060_orig(void);
void sub_00071060(void)
{
    static char last[6]; char name[6]; name_at(MEM32(g_esp + 8) + 0x10, name);
    if ((s_loaded || strcmp(name, last)) &&                 /* a level has several files: once is enough */
        name[0] != '9' && strcmp(name + 2, "_00")) {        /* not a loading screen or what an area's levels share */
        int other;
        strcpy(last, name);
        look(0); other = s_other; s_loaded = s_other = 0;
        if (other) { rl_ach_save_loaded(); tell_areas(0, 1); }
        if (!strcmp(name, "44_01") && at_last_level()) tell("playground_done", other);
    }
    sub_00071060_orig();
}
