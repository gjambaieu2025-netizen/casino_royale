#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <poll.h>
#include <time.h>
#include <signal.h>
#include <limits.h>
#define N 4
#define CAP 100000000
typedef struct
{
    int fd, alive, game, bet, hand[7], n;
    long long chips;
    char name[25], buf[1024];
    size_t used;
} Player;
Player p[N];
int started, finished, roundno = 1, duration = 300;
long deadline;
int deck[52], pos;
int dealer[12], dn, bj;
int board[5], holes[4][2], seats[4], folded[4], pot, poker, street, acted[4], turn;
int stake[4], botstack[4];
int paid[4], livebet[4], need[4], raiseok[4], lastprice[4], button = -1, blind, price, minraise;
long action_deadline;
long now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}
void msg(int i, const char *fmt, ...)
{
    if (i < 0 || p[i].fd < 0)
        return;
    char b[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b - 2, fmt, a);
    va_end(a);
    strcat(b, "\n");
    size_t n = strlen(b), k = 0;
    while (k < n)
    {
        ssize_t r = send(p[i].fd, b + k, n - k, 0);
        if (r <= 0)
            break;
        k += r;
    }
}
void all(const char *s)
{
    for (int i = 0; i < N; i++)
        msg(i, "%s", s);
}
int count(void)
{
    int n = 0;
    for (int i = 0; i < N; i++)
        n += p[i].alive;
    return n;
}
void state(void)
{
    char b[512];
    int k = snprintf(b, sizeof b, "STATE Round %d | %02ld:%02ld | ", roundno,
                     started && !finished && deadline > now() ? (deadline - now()) / 60 : 0,
                     started && !finished && deadline > now() ? (deadline - now()) % 60 : 0);
    for (int i = 0; i < N; i++)
        if (p[i].name[0])
            k += snprintf(b + k, sizeof b - k, "%s $%lld%s | ", p[i].name, p[i].chips,
                          p[i].alive ? "" : " OUT");
    all(b);
}
int dice(int *ids, int n, int high)
{
    while (n > 1)
    {
        int best = high ? 0 : 7, tmp[4], m = 0;
        for (int j = 0; j < n; j++)
        {
            int r = 1 + rand() % 6;
            char b[100];
            snprintf(b, sizeof b, "DICE %s rolled %d", p[ids[j]].name, r);
            all(b);
            if ((high && r > best) || (!high && r < best))
            {
                best = r;
                m = 0;
            }
            if (r == best)
                tmp[m++] = ids[j];
        }
        memcpy(ids, tmp, m * sizeof(int));
        n = m;
    }
    return ids[0];
}
void winner(int i)
{
    finished = 1;
    char b[100];
    snprintf(b, sizeof b, "WINNER %s wins Casino Royale!", p[i].name);
    all(b);
    state();
}
/* Unrelated unfinished hands are voided and stakes refunded at a round boundary. */
void cancel(void)
{
    for (int i = 0; i < N; i++)
    {
        p[i].chips += p[i].bet;
        p[i].bet = 0;
        p[i].n = 0;
    }
    bj = poker = 0;
}
void resolve(int timer)
{
    int z[4], n = 0;
    long long low = LLONG_MAX;
    for (int i = 0; i < N; i++)
        if (p[i].alive)
        {
            if (!p[i].chips && !p[i].bet)
                z[n++] = i;
            else if (p[i].chips + p[i].bet < low)
                low = p[i].chips + p[i].bet;
        }
    if (!n && !timer)
        return;
    cancel();
    if (n == count())
    {
        int w = dice(z, n, 1);
        for (int j = 0; j < N; j++)
            p[j].alive = (j == w);
        winner(w);
        return;
    }
    int out;
    if (n)
    {
        int copy[4];
        memcpy(copy, z, n * sizeof(int));
        out = dice(copy, n, 0);
        for (int j = 0; j < n; j++)
            if (z[j] != out)
                p[z[j]].chips = low / 2 > 0 ? low / 2 : 1;
    }
    else
    {
        n = 0;
        low = LLONG_MAX;
        for (int i = 0; i < N; i++)
            if (p[i].alive && p[i].chips < low)
                low = p[i].chips;
        for (int i = 0; i < N; i++)
            if (p[i].alive && p[i].chips == low)
                z[n++] = i;
        out = dice(z, n, 0);
    }
    p[out].alive = 0;
    char b[100];
    snprintf(b, sizeof b, "ROUND_END %s eliminated", p[out].name);
    all(b);
    if (count() == 1)
    {
        for (int i = 0; i < N; i++)
            if (p[i].alive)
                winner(i);
    }
    else if (count() > 1)
    {
        roundno++;
        deadline = now() + duration;
        state();
    }
}
void shuffle(void)
{
    for (int i = 0; i < 52; i++)
        deck[i] = i;
    for (int i = 51; i > 0; i--)
    {
        int j = rand() % (i + 1), t = deck[i];
        deck[i] = deck[j];
        deck[j] = t;
    }
    pos = 0;
}
/* Separate decks for concurrent tables. */
int bd[52], bp, pd[52], pp;
void fresh(int *d, int *q)
{
    shuffle();
    memcpy(d, deck, sizeof deck);
    *q = 0;
}
int value(int *h, int n)
{
    int v = 0, a = 0;
    for (int i = 0; i < n; i++)
    {
        int r = h[i] % 13;
        v += r == 12 ? 11 : r >= 8 ? 10 : r + 2;
        a += r == 12;
    }
    while (v > 21 && a-- > 0)
        v -= 10;
    return v;
}
void cards(int i, const char *label, int *h, int n)
{
    char b[200];
    int k = snprintf(b, sizeof b, "%s ", label);
    for (int j = 0; j < n; j++)
        k +=
            snprintf(b + k, sizeof b - k, "[%c%c] ", "23456789TJQKA"[h[j] % 13], "CDHS"[h[j] / 13]);
    msg(i, "%s", b);
}
int wager(int i, int a)
{
    if (a <= 0 || a > p[i].chips || a > CAP || p[i].bet)
    {
        msg(i, "ERROR invalid wager or hand pending");
        return 0;
    }
    p[i].chips -= a;
    p[i].bet = a;
    return 1;
}
void bjfinish(void)
{
    for (int i = 0; i < N; i++)
        if (p[i].game == 2 && p[i].bet && p[i].n > 0)
            return;
    while (value(dealer, dn) < 17 && dn < 12)
        dealer[dn++] = bd[bp++];
    int d = value(dealer, dn);
    for (int i = 0; i < N; i++)
        if (p[i].game == 2 && p[i].bet)
        {
            int v = value(p[i].hand, -p[i].n), a = p[i].bet;
            p[i].bet = 0;
            if (v <= 21 && (d > 21 || v > d))
                p[i].chips += 2LL * a;
            else if (v <= 21 && v == d)
                p[i].chips += a;
            cards(i, "DEALER", dealer, dn);
            msg(i, "RESULT blackjack %d vs %d", v, d);
        }
    bj = 0;
    resolve(0);
    state();
}
/* Five-card rank, then best of 21 five-card subsets. */
long rank5(int *h)
{
    int c[15] = {0}, s = 1, straight = 0, quad = 0, tr = 0, pairs[2] = {0}, np = 0;
    for (int i = 0; i < 5; i++)
    {
        c[h[i] % 13 + 2]++;
        if (h[i] / 13 != h[0] / 13)
            s = 0;
    }
    for (int r = 14; r >= 5; r--)
    {
        int ok = 1;
        for (int j = 0; j < 5; j++)
            if (!c[r - j == 1 ? 14 : r - j])
                ok = 0;
        if (ok)
        {
            straight = r;
            break;
        }
    }
    for (int r = 14; r >= 2; r--)
    {
        if (c[r] == 4)
            quad = r;
        if (c[r] == 3)
            tr = r;
        if (c[r] == 2)
            pairs[np++] = r;
    }
    int cat = 0, k[5] = {0}, n = 0;
    if (s && straight)
    {
        cat = 8;
        k[n++] = straight;
    }
    else if (quad)
    {
        cat = 7;
        k[n++] = quad;
    }
    else if (tr && np)
    {
        cat = 6;
        k[n++] = tr;
        k[n++] = pairs[0];
    }
    else if (s)
    {
        cat = 5;
    }
    else if (straight)
    {
        cat = 4;
        k[n++] = straight;
    }
    else if (tr)
    {
        cat = 3;
        k[n++] = tr;
    }
    else if (np == 2)
    {
        cat = 2;
        k[n++] = pairs[0];
        k[n++] = pairs[1];
    }
    else if (np)
    {
        cat = 1;
        k[n++] = pairs[0];
    }
    if (cat != 8 && cat != 4 && cat != 6)
        for (int r = 14; r >= 2; r--)
            if (c[r] && (cat == 5 || cat == 0 || c[r] == 1))
                k[n++] = r;
    long v = cat;
    for (int i = 0; i < 5; i++)
        v = v * 15 + k[i];
    return v;
}
long rank7(int *h)
{
    long best = 0;
    for (int a = 0; a < 7; a++)
        for (int b = a + 1; b < 7; b++)
        {
            int f[5], n = 0;
            for (int j = 0; j < 7; j++)
                if (j != a && j != b)
                    f[n++] = h[j];
            long v = rank5(f);
            if (v > best)
                best = v;
        }
    return best;
}
/* No-limit Hold'em: all contributions remain in escrow until settlement. */
int stack(int j)
{
    return seats[j] < 0 ? botstack[j] : (int)p[seats[j]].chips;
}
void credit(int j, int n)
{
    if (seats[j] < 0)
        botstack[j] += n;
    else
        p[seats[j]].chips += n;
}
void pay(int j, int n)
{
    credit(j, -n);
    paid[j] += n;
    livebet[j] += n;
    pot += n;
    if (seats[j] >= 0)
        p[seats[j]].bet += n;
}
int next(int j)
{
    return (j + 1) % 4;
}
int remaining(void)
{
    int n = 0;
    for (int j = 0; j < 4; j++)
        n += !folded[j];
    return n;
}
void tablemsg(const char *s)
{
    for (int j = 0; j < 4; j++)
        if (seats[j] >= 0)
            msg(seats[j], "%s", s);
}
void pokerfinish(void)
{
    long ranks[4];
    int won[4] = {0};
    for (int j = 0; j < 4; j++)
    {
        int h[7];
        memcpy(h, board, 5 * sizeof(int));
        memcpy(h + 5, holes[j], 2 * sizeof(int));
        ranks[j] = folded[j] ? -1 : rank7(h);
    }
    int prev = 0;
    while (1)
    {
        int level = INT_MAX;
        for (int j = 0; j < 4; j++)
            if (paid[j] > prev && paid[j] < level)
                level = paid[j];
        if (level == INT_MAX)
            break;
        int amount = 0, eligible = 0, last = -1;
        long best = -1;
        for (int j = 0; j < 4; j++)
            if (paid[j] >= level)
            {
                amount += level - prev;
                last = j;
                if (!folded[j] && ranks[j] > best)
                    best = ranks[j];
            }
        for (int j = 0; j < 4; j++)
            if (paid[j] >= level && !folded[j] && ranks[j] == best)
                eligible++;
        if (!eligible)
        { /* unmatched contribution: return to contributors */
            for (int j = 0; j < 4; j++)
                if (paid[j] >= level)
                    won[j] += level - prev;
        }
        else
        {
            int extra = amount % eligible;
            for (int k = 1; k <= 4; k++)
            {
                int j = (button + k) % 4;
                if (paid[j] >= level && !folded[j] && ranks[j] == best)
                    won[j] += amount / eligible + (extra-- > 0);
            }
        }
        (void)last;
        prev = level;
    }
    for (int j = 0; j < 4; j++)
    {
        credit(j, won[j]);
        if (seats[j] >= 0)
            p[seats[j]].bet = 0;
    }
    for (int j = 0; j < 4; j++)
        if (seats[j] >= 0)
        {
            if (remaining() > 1)
            {
                cards(seats[j], "BOARD", board, 5);
                for (int k = 0; k < 4; k++)
                    if (!folded[k])
                    {
                        char label[32];
                        snprintf(label, sizeof label, "SHOW seat %d", k + 1);
                        cards(seats[j], label, holes[k], 2);
                    }
            }
            for (int k = 0; k < 4; k++)
                msg(seats[j], "PAYOUT seat %d: %d", k + 1, won[k]);
        }
    poker = 0;
    resolve(0);
    state();
}
void advance(void);
int action(int j, const char *cmd, int target)
{
    int st = stack(j), due = price - livebet[j];
    if (!strcmp(cmd, "FOLD"))
    {
        folded[j] = 1;
    }
    else if (!strcmp(cmd, "CHECK"))
    {
        if (due)
            return 0;
    }
    else if (!strcmp(cmd, "CALL"))
    {
        pay(j, due < st ? due : st);
    }
    else if (!strcmp(cmd, "RAISE") || !strcmp(cmd, "ALLIN"))
    {
        if (!strcmp(cmd, "ALLIN"))
            target = livebet[j] + st;
        if (target <= price)
        {
            if (strcmp(cmd, "ALLIN"))
                return 0;
            pay(j, st);
        }
        else
        {
            int inc = target - price;
            if (!raiseok[j] || target - livebet[j] > st ||
                (inc < minraise && target - livebet[j] != st))
                return 0;
            pay(j, target - livebet[j]);
            price = target;
            for (int k = 0; k < 4; k++)
                if (k != j && !folded[k] && stack(k) > 0)
                {
                    if (livebet[k] < price)
                        need[k] = 1;
                    if (inc >= minraise || price - lastprice[k] >= minraise)
                        raiseok[k] = 1;
                }
            if (inc >= minraise)
                minraise = inc;
        }
    }
    else
        return 0;
    lastprice[j] = price;
    need[j] = raiseok[j] = 0;
    char b[100];
    snprintf(b, sizeof b, "POKER seat %d %s | pot %d", j + 1, cmd, pot);
    tablemsg(b);
    return 1;
}
void advance(void)
{
    while (poker)
    {
        if (remaining() == 1)
        {
            pokerfinish();
            return;
        }
        int j = -1;
        for (int k = 1; k <= 4; k++)
        {
            int x = (turn + k) % 4;
            if (!folded[x] && stack(x) > 0 && need[x])
            {
                j = x;
                break;
            }
        }
        if (j < 0)
        {
            if (++street == 4)
            {
                pokerfinish();
                return;
            }
            price = 0;
            minraise = blind;
            int active = 0;
            for (int k = 0; k < 4; k++)
                active += !folded[k] && stack(k) > 0;
            for (int k = 0; k < 4; k++)
            {
                livebet[k] = 0;
                lastprice[k] = 0;
                need[k] = raiseok[k] = !folded[k] && stack(k) > 0 && active > 1;
                if (seats[k] >= 0)
                    cards(seats[k], "BOARD", board, street == 1 ? 3 : street == 2 ? 4 : 5);
            }
            turn = button;
            continue;
        }
        turn = j;
        if (seats[j] >= 0)
        {
            for (int k = 0; k < 4; k++)
                if (seats[k] >= 0)
                {
                    msg(seats[k], "TABLE pot %d | seat %d to act | current bet %d", pot, j + 1,
                        price);
                    for (int t = 0; t < 4; t++)
                        msg(seats[k], "SEAT %d %s stack %d committed %d%s", t + 1,
                            seats[t] < 0 ? "CPU" : p[seats[t]].name, stack(t), livebet[t],
                            folded[t] ? " FOLD" : "");
                }
            msg(seats[j], "ACTION CHECK / CALL %d / FOLD / RAISE <total> (min %d) / ALLIN",
                price - livebet[j], price + minraise);
            action_deadline = now() + 20;
            return;
        }
        int due = price - livebet[j], r = rand() % 100;
        int strength = (holes[j][0] % 13 == holes[j][1] % 13 ? 30 : 0) +
                       (holes[j][0] % 13 + holes[j][1] % 13) * 2;
        if (street)
        {
            int h[7], n = street == 1 ? 5 : street == 2 ? 6 : 7;
            memcpy(h, holes[j], 2 * sizeof(int));
            memcpy(h + 2, board, (n - 2) * sizeof(int));
            long best = 0;
            for (int a = 0; a < n; a++)
                for (int b = a + 1; b < n; b++)
                    for (int c = b + 1; c < n; c++)
                        for (int d = c + 1; d < n; d++)
                            for (int e = d + 1; e < n; e++)
                            {
                                int f[5] = {h[a], h[b], h[c], h[d], h[e]};
                                long v = rank5(f);
                                if (v > best)
                                    best = v;
                            }
            strength = (int)(best / 759375) * 18 + 15;
        }
        if (raiseok[j] && stack(j) > due + minraise && r < strength / 4 && price < blind * 12)
            action(j, "RAISE", price + minraise);
        else if (due && r > strength + 35 && due > blind)
            action(j, "FOLD", 0);
        else
            action(j, due ? "CALL" : "CHECK", 0);
    }
}
void startpoker(int i, int a)
{
    if (a < 2 || a > 1000 || p[i].chips < 1)
    {
        msg(i, "ERROR big blind must be 2-1000");
        return;
    }
    int n = 0;
    for (int j = 0; j < N; j++)
        if (p[j].alive && p[j].game == 1 && !p[j].bet && p[j].chips > 0)
            seats[n++] = j;
    while (n < 4)
        seats[n++] = -1;
    fresh(pd, &pp);
    blind = a;
    price = a;
    minraise = a;
    pot = 0;
    street = 0;
    poker = 1;
    button = next(button);
    for (int j = 0; j < 4; j++)
    {
        folded[j] = 0;
        paid[j] = livebet[j] = lastprice[j] = 0;
        need[j] = raiseok[j] = 1;
        botstack[j] = 1000;
        holes[j][0] = pd[pp++];
        holes[j][1] = pd[pp++];
        if (seats[j] >= 0)
        {
            msg(seats[j], "NEW_HAND Poker | seat %d", j + 1);
            cards(seats[j], "PRIVATE", holes[j], 2);
        }
    }
    pp++;
    for (int j = 0; j < 3; j++)
        board[j] = pd[pp++];
    pp++;
    board[3] = pd[pp++];
    pp++;
    board[4] = pd[pp++];
    int sb = next(button), bb = next(sb);
    pay(sb, stack(sb) < a / 2 ? stack(sb) : a / 2);
    pay(bb, stack(bb) < a ? stack(bb) : a);
    turn = bb;
    advance();
}
void command(int i, char *s)
{
    int a = 0, b = 0;
    char cmd[32], arg[32] = "";
    if (sscanf(s, "%31s %31s %d", cmd, arg, &b) < 1)
        return;
    char *e;
    long x = strtol(arg, &e, 10);
    if (*arg && !*e && x > 0 && x <= CAP)
        a = (int)x;
    if (!strcmp(cmd, "JOIN") && !started && !p[i].name[0])
    {
        if (!*arg)
            return;
        for (char *q = arg; *q; q++)
            if ((unsigned char)*q < 33 || (unsigned char)*q > 126)
                return;
        snprintf(p[i].name, sizeof p[i].name, "%.24s", arg);
        p[i].alive = 1;
        p[i].chips = 1000;
        state();
        return;
    }
    if (!strcmp(cmd, "START") && !started && count() >= 2 && p[i].alive)
    {
        started = 1;
        deadline = now() + duration;
        all("START Choose GAME 1 poker, 2 blackjack, 3 roulette, 4 slots");
        state();
        return;
    }
    if (!started || finished || !p[i].alive)
    {
        msg(i, "ERROR join/start or tournament inactive");
        return;
    }
    if (!strcmp(cmd, "STATUS"))
    {
        state();
        return;
    }
    if (!strcmp(cmd, "GAME") && a >= 1 && a <= 4 && !p[i].bet && !(poker && p[i].game == 1))
    {
        p[i].game = a;
        msg(i, "NEW_HAND Game %d selected", a);
        return;
    }
    if (!strcmp(cmd, "SPIN") && p[i].game == 4 && wager(i, a))
    {
        int x = rand() % 6, y = rand() % 6, z = rand() % 6;
        p[i].bet = 0;
        int mult = x == y && y == z ? 10 : x == y || y == z || x == z ? 1 : 0;
        p[i].chips += (long long)a * mult;
        msg(i, "RESULT slots [%d] [%d] [%d] payout %d", x, y, z, a * mult);
        resolve(0);
        state();
        return;
    }
    if (!strcmp(cmd, "ROULETTE") && p[i].game == 3)
    {
        char choice[32];
        if (sscanf(s, "%*s %d %31s", &a, choice) != 2)
            return;
        int num = -1;
        char *end;
        long v = strtol(choice, &end, 10);
        if (!*end && v >= 0 && v <= 36)
            num = v;
        if (num < 0 && strcmp(choice, "red") && strcmp(choice, "black") && strcmp(choice, "odd") &&
            strcmp(choice, "even"))
        {
            msg(i, "ERROR invalid roulette choice");
            return;
        }
        if (!wager(i, a))
            return;
        int r = rand() % 37, red = r && ((r <= 10 || (r >= 19 && r <= 28)) ? r % 2 : !(r % 2));
        int ok = num >= 0 ? r == num
                          : r && (!strcmp(choice, "red")     ? red
                                  : !strcmp(choice, "black") ? !red
                                  : !strcmp(choice, "odd")   ? r % 2
                                                             : !(r % 2));
        p[i].bet = 0;
        if (ok)
            p[i].chips += (long long)a * (num >= 0 ? 36 : 2);
        msg(i, "RESULT roulette %d %s", r, ok ? "WIN" : "LOSE");
        resolve(0);
        state();
        return;
    }
    if (!strcmp(cmd, "BET") && p[i].game == 2)
    {
        if (bj && bp >= 30)
        {
            msg(i, "ERROR wait for current hand");
            return;
        }
        if (!wager(i, a))
            return;
        if (!bj)
        {
            fresh(bd, &bp);
            dealer[0] = bd[bp++];
            dealer[1] = bd[bp++];
            dn = 2;
            bj = 1;
        }
        msg(i, "NEW_HAND Blackjack");
        p[i].n = 2;
        p[i].hand[0] = bd[bp++];
        p[i].hand[1] = bd[bp++];
        cards(i, "HAND", p[i].hand, 2);
        cards(i, "DEALER", dealer, 1);
        return;
    }
    if (p[i].game == 2 && p[i].bet && p[i].n > 0 && (!strcmp(cmd, "HIT") || !strcmp(cmd, "STAND")))
    {
        if (!strcmp(cmd, "HIT") && p[i].n < 7)
        {
            p[i].hand[p[i].n++] = bd[bp++];
            cards(i, "HAND", p[i].hand, p[i].n);
        }
        if (!strcmp(cmd, "STAND") || value(p[i].hand, p[i].n) >= 21 || p[i].n == 7)
            p[i].n = -p[i].n;
        bjfinish();
        return;
    }
    if (!strcmp(cmd, "POKER") && p[i].game == 1 && !poker)
    {
        startpoker(i, a);
        return;
    }
    if (poker && p[i].game == 1 && seats[turn] == i && need[turn])
    {
        if (action(turn, cmd, a))
        {
            advance();
            return;
        }
    }
    msg(i, "ERROR invalid action");
}
int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    srand((unsigned)time(NULL));
    int port = argc > 1 ? atoi(argv[1]) : 8080;
    if (argc > 2)
        duration = atoi(argv[2]);
    if (duration < 1 || port < 1 || port > 65535)
        return 1;
    for (int i = 0; i < N; i++)
        p[i].fd = -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in ad = {
        .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = INADDR_ANY};
    if (bind(fd, (void *)&ad, sizeof ad) || listen(fd, 8))
    {
        perror("listen");
        return 1;
    }
    printf("Casino Royale server :%d\n", port);
    fflush(stdout);
    long tick = 0;
    while (1)
    {
        struct pollfd f[5] = {{fd, POLLIN, 0}};
        for (int i = 0; i < N; i++)
            f[i + 1] = (struct pollfd){p[i].fd, POLLIN, 0};
        poll(f, 5, 100);
        if (f[0].revents & POLLIN)
        {
            int c = accept(fd, NULL, NULL), i;
            for (i = 0; i < N; i++)
                if (p[i].fd < 0 && !p[i].name[0])
                    break;
            if (i == N || started)
                close(c);
            else
            {
                p[i].fd = c;
                msg(i, "WELCOME JOIN name; START when 2-4 players ready");
            }
        }
        for (int i = 0; i < N; i++)
            if (f[i + 1].revents)
            {
                char b[512];
                ssize_t n = recv(p[i].fd, b, sizeof b, 0);
                if (n <= 0)
                {
                    close(p[i].fd);
                    p[i].fd = -1;
                    if (started && p[i].alive && !finished)
                    {
                        cancel();
                        p[i].chips = 0;
                        resolve(0);
                    }
                    else if (!started)
                        memset(&p[i], 0, sizeof p[i]), p[i].fd = -1;
                    continue;
                }
                for (int j = 0; j < n; j++)
                {
                    if (b[j] == '\n')
                    {
                        p[i].buf[p[i].used] = 0;
                        command(i, p[i].buf);
                        p[i].used = 0;
                    }
                    else if (b[j] != '\r')
                    {
                        if (p[i].used < sizeof p[i].buf - 1)
                            p[i].buf[p[i].used++] = b[j];
                        else
                        {
                            p[i].used = 0;
                            msg(i, "ERROR line too long");
                        }
                    }
                }
            }
        if (started && !finished && now() >= deadline)
            resolve(1);
        if (poker && now() >= action_deadline)
        {
            action(turn, price == livebet[turn] ? "CHECK" : "FOLD", 0);
            advance();
        }
        if (started && !finished && now() - tick >= 30)
        {
            tick = now();
            state();
        }
    }
}
