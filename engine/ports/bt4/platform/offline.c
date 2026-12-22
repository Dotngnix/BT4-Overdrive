/* WiiU-PORT-LAB: the decomp's online-service API (port/src/gs/match_supabase.h, implemented upstream in C++ over
 * libcurl) answered as "no service": no rooms, no ranking, nicknames disabled. Online play is out of scope for the
 * Wii U port (docs/bt4-decomp-strategy.md). Built with wpl-le, like its callers.
 */
#include <string.h>
#include "match_supabase.h"

void Bt4Discovery_CreatePrivacy(int listed, int tournament) { (void)listed, (void)tournament; }
void Bt4Discovery_Directory(int protocol, uint64_t content, uint64_t tagContent, Bt4PublicDirectory *out)
{
    (void)protocol, (void)content, (void)tagContent;
    memset(out, 0, sizeof *out);
    out->state = -1;
}
/* (Port_LobbyDirectory: gs/net.c) */
int Bt4Discovery_Begin(unsigned generation, int role, int protocol, uint64_t content, const char *name, const char *code,
                       const char *addresses_json, const char *queue)
{
    (void)generation, (void)role, (void)protocol, (void)content, (void)name, (void)code, (void)addresses_json, (void)queue;
    return 0;
}
int Bt4Discovery_Poll(unsigned generation, Bt4DiscoveryStatus *out)
{
    (void)generation;
    memset(out, 0, sizeof *out);
    out->state = -1;
    strcpy(out->error, "online play is not available in this build");
    return -1;
}
int Bt4Discovery_TakeTurn(unsigned generation, Bt4RoomTurn *out)
{
    (void)generation;
    memset(out, 0, sizeof *out);
    return 0;
}
void Bt4Discovery_TurnReady(unsigned generation, const char *address) { (void)generation, (void)address; }
void Bt4Discovery_End(unsigned generation) { (void)generation; }
int Bt4Discovery_Counts(int protocol, uint64_t content, int counts[5])
{
    (void)protocol, (void)content;
    memset(counts, 0, 5 * sizeof *counts);
    return 0;
}
int Port_OnlinePresence(int active) { (void)active; return -1; }
int Bt4Discovery_TagCounts(uint64_t content, int counts[3])
{
    (void)content;
    memset(counts, 0, 3 * sizeof *counts);
    return 0;
}
void Port_RankedRefresh(int refreshStatus) { (void)refreshStatus; }
void Port_RankedView(Bt4RankedView *out)
{
    memset(out, 0, sizeof *out);
    out->state = -1;
    out->topState = -1;
}
int Port_RankedTopTen(Bt4RankedEntry out[10])
{
    memset(out, 0, 10 * sizeof *out);
    return 0;
}
void Port_RankedPage(int direction) { (void)direction; }
void Port_RankedSearch(int selected) { (void)selected; }
int Port_RankedActive(void) { return 0; }
int Port_RankedRivalPoints(const char *name) { (void)name; return 0; }
unsigned Port_RankedRockSeed(void) { return 0; }
void Port_RankedObserveRock(int state, unsigned event, unsigned tick, unsigned confirmed) { (void)state, (void)event, (void)tick, (void)confirmed; }
void Port_OnlineDuelObserve(int state, int bits, unsigned tick, unsigned confirmed, int resim, unsigned seed, const char *nameA, const char *nameB)
{
    (void)state, (void)bits, (void)tick, (void)confirmed, (void)resim, (void)seed, (void)nameA, (void)nameB;
}
void Port_OnlineTagObserve(const struct TtRoom *room, const char *descriptor, int state, int bits) { (void)room, (void)descriptor, (void)state, (void)bits; }
void Port_RankedObserve(int battleState, int outcomeBits, unsigned tick, unsigned confirmed, int resimulating, int localConcession)
{
    (void)battleState, (void)outcomeBits, (void)tick, (void)confirmed, (void)resimulating, (void)localConcession;
}
int Port_RankedResult(int *rating, int *delta)
{
    *rating = *delta = 0;
    return 0;
}
void Port_RankedDisconnected(int peerGone) { (void)peerGone; }
int Port_RankedTakeSettlement(int *rating, int *delta)
{
    *rating = *delta = 0;
    return 0; /* none */
}
void Port_OnlineNicknameBegin(void) {}
int Port_OnlineNicknameView(char name[20])
{
    name[0] = 0;
    return BT4_NICKNAME_DISABLED;
}
int Port_OnlineNicknameSubmit(const char *name) { (void)name; return BT4_NICKNAME_DISABLED; }
