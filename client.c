#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <time.h>
#include <sys/wait.h>
#include <errno.h>
static struct termios old;
static int raw;
/* Consume terminal control sequences, including fragmented arrow-key input. */
static int escape_state;
static int terminal_control(unsigned char c)
{
    if (c == 27) { escape_state = 1; return 1; }
    if (escape_state == 1) {
        escape_state = (c == '[' || c == 'O') ? 2 : 0;
        return 1;
    }
    if (escape_state == 2) {
        if (c >= 0x40 && c <= 0x7e) escape_state = 0;
        return 1;
    }
    return 0;
}
static volatile sig_atomic_t quit;
static void restore(void)
{
    if (raw)
    {
        tcsetattr(0, TCSAFLUSH, &old);
        printf("\033[?1007l\033[?1049l\033[?25h");
        fflush(stdout);
        raw = 0;
    }
}
static void stop(int s)
{
    (void)s;
    quit = 1;
}
static char status[512] = "Waiting for lobby", hand[256], board[256], dealer[256], table[256],
            action[256], seat[4][256], loglines[64][512], input[256];
static int total, len;
static int game, started, joined, ended, busy, prompt;
static char name[25], choice[32], champion[256];
static int due, minimum;
static pid_t host_pid = -1;
static void stop_host(void)
{
    if (host_pid > 0) { kill(host_pid, SIGTERM); waitpid(host_pid, NULL, 0); }
}
static void menu_command(const char *entry, char *out, size_t size)
{
    out[0] = 0;
    if (!joined) {
        if (*entry && strlen(entry) <= 24 && !strchr(entry, ' ')) {
            snprintf(name, sizeof name, "%s", entry);
            snprintf(out, size, "JOIN %s", name);
        }
        return;
    }
    if (ended) return;
    if (!started) { if (!strcmp(entry,"1")) snprintf(out,size,"START"); return; }
    if (prompt) {
        char *end; long amount = strtol(entry,&end,10);
        if (!*entry || *end || amount < 0 || amount > 100000000) return;
        if (prompt == 5) {
            if (amount > 36) return;
            snprintf(choice,sizeof choice,"%ld",amount); prompt=3; return;
        }
        if (!amount) { prompt=0; return; }
        if (prompt==1) snprintf(out,size,"POKER %ld",amount);
        if (prompt==2) snprintf(out,size,"BET %ld",amount);
        if (prompt==3) snprintf(out,size,"ROULETTE %ld %s",amount,choice);
        if (prompt==4) snprintf(out,size,"SPIN %ld",amount);
        if (prompt==6) snprintf(out,size,"RAISE %ld",amount);
        prompt=0; return;
    }
    if (!strcmp(entry,"0") && !busy) { game=0; return; }
    if (!game) {
        if (strlen(entry)==1 && *entry>='1' && *entry<='4') snprintf(out,size,"GAME %c",*entry);
        return;
    }
    if (game==1 && busy) {
        if (!action[0]) return;
        if (!strcmp(entry,"1")) snprintf(out,size,"%s",due?"CALL":"CHECK");
        if (!strcmp(entry,"2")) prompt=6;
        if (!strcmp(entry,"3")) snprintf(out,size,"FOLD");
        if (!strcmp(entry,"4")) snprintf(out,size,"ALLIN");
    } else if (game==2 && busy) {
        if (!strcmp(entry,"1")) snprintf(out,size,"HIT");
        if (!strcmp(entry,"2")) snprintf(out,size,"STAND");
    } else if (!busy) {
        if (game==3) {
            const char *bets[]={"red","black","odd","even"};
            if (strlen(entry)==1 && *entry>='1' && *entry<='4') {
                snprintf(choice,sizeof choice,"%s",bets[*entry-'1']); prompt=3;
            } else if (!strcmp(entry,"5")) prompt=5;
        } else if (!strcmp(entry,"1")) prompt=game;
    }
}

static long stamp;
static int seconds = -1;
static long now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}
static void clearhand(void)
{
    hand[0] = board[0] = dealer[0] = table[0] = action[0] = 0;
    memset(seat, 0, sizeof seat);
}
static void line(char *s)
{
    if (!strncmp(s,"START ",6)) started=1;
    if (!strncmp(s,"NEW_HAND Game ",14)) { game=atoi(s+14); busy=0; prompt=0; }
    if (!strncmp(s,"NEW_HAND Poker",14)) { game=1; busy=1; prompt=0; }
    if (!strcmp(s,"NEW_HAND Blackjack")) { game=2; busy=1; prompt=0; }
    if (!strncmp(s,"ROUND_END",9)) { busy=0; prompt=0; game=0; }
    if (!strncmp(s,"PAYOUT",6) || !strncmp(s,"RESULT",6)) { busy=0; prompt=0; }
    if (!strncmp(s,"ACTION",6)) {
        sscanf(s,"ACTION CHECK / CALL %d / FOLD / RAISE <total> (min %d)",&due,&minimum);
    }
    if (!strncmp(s,"WINNER",6)) { ended=1; snprintf(champion,sizeof champion,"%.255s",s+7); }

    if (!strncmp(s, "STATE ", 6))
    {
        snprintf(status, sizeof status, "%.511s", s + 6);
        char key[40]; snprintf(key,sizeof key,"| %s $",name);
        char *me = *name ? strstr(s,key) : NULL;
        if (me) { joined=1; char *end=strstr(me+2," | "); char *out=strstr(me+2," OUT"); if(out && (!end || out<end)) { ended=1; snprintf(champion,sizeof champion,"You are eliminated. Watch the remaining players."); } }
        int r, m, t;
        if (sscanf(s, "STATE Round %d | %d:%d", &r, &m, &t) == 3)
        {
            seconds = m * 60 + t;
            stamp = now();
        }
        return;
    }
    if (!strncmp(s, "NEW_HAND", 8) || !strncmp(s, "ROUND_END", 9))
        clearhand();
    if (!strncmp(s, "WINNER", 6))
    {
        seconds = -1;
        action[0] = 0;
    }
    char *dest = NULL;
    if (!strncmp(s, "PRIVATE", 7) || !strncmp(s, "HAND ", 5))
        dest = hand;
    else if (!strncmp(s, "BOARD", 5))
        dest = board;
    else if (!strncmp(s, "DEALER", 6))
        dest = dealer;
    else if (!strncmp(s, "TABLE", 5))
    {
        dest = table;
        action[0] = 0;
    }
    else if (!strncmp(s, "ACTION", 6))
        dest = action;
    else if (!strncmp(s, "SEAT ", 5) && s[5] >= '1' && s[5] <= '4')
        dest = seat[s[5] - '1'];
    if (dest)
    {
        snprintf(dest, 256, "%.255s", s);
        return;
    }
    if (!strncmp(s, "PAYOUT", 6) || !strncmp(s, "RESULT", 6))
        action[0] = 0;
    snprintf(loglines[total++ % 64], 512, "%.511s", s);
}
static void row(int y, int w, const char *s)
{
    printf("\033[%d;1H\033[2K%.*s", y, w - 1, s);
}
static void draw(void)
{
    struct winsize z = {0};
    ioctl(1, TIOCGWINSZ, &z);
    int h = z.ws_row ? z.ws_row : 24, w = z.ws_col ? z.ws_col : 80;
    printf("\033[?25l");
    if (h < 22 || w < 45)
    {
        row(1, w, "Resize terminal to at least 45 x 22");
        fflush(stdout);
        return;
    }
    char b[512];
    row(1, w, "=== CASINO ROYALE | VIRTUAL CHIPS ===");
    row(2, w, status);
    int t = seconds < 0 ? 0 : seconds - (int)(now() - stamp);
    if (t < 0)
        t = 0;
    snprintf(b, sizeof b, "Countdown %02d:%02d | Virtual chips only",
             t / 60, t % 60);
    row(3, w, b);
    row(4, w, hand);
    row(5, w, board);
    row(6, w, dealer);
    row(7, w, table);
    for (int i = 0; i < 4; i++)
        row(8 + i, w, seat[i]);
    row(12, w, action);
    row(13, w, "--- Recent events ---");
    int room = h - 19;
    for (int i = 0; i < room; i++)
    {
        int k = total - room + i;
        row(14 + i, w, k >= 0 ? loglines[k % 64] : "");
    }
    const char *m1="", *m2="", *m3="";
    char options[256];
    if (ended) { m1=champion; m2="Ctrl-C to exit"; }
    else if (!joined) m1="Enter your player name (one word):";
    else if (!started) { m1="1 Start tournament (2-4 players required)"; m2="Wait for friends to join, then press 1 and Enter."; }
    else if (prompt) {
        m1=prompt==5?"Choose a number from 0 to 36:":prompt==1?"Enter big blind (2-1000; small blind is half):":prompt==6?"Enter total street bet to raise to:":"Enter wager in chips:";
        m2=prompt==5?"Enter 0 for roulette zero.":"Enter 0 to cancel.";
    } else if (!game) { m1="1 Texas Hold'em     2 Blackjack"; m2="3 Roulette         4 Slots"; m3="Choose a game and press Enter."; }
    else if (game==1 && busy) {
        if (action[0]) { snprintf(options,sizeof options,"1 %s %d   2 Raise (min %d)",due?"Call":"Check",due,minimum); m1=options; m2="3 Fold   4 All-in"; }
        else m1="Waiting for other poker players...";
    } else if (game==2 && busy) m1="1 Hit (draw card)    2 Stand (keep hand)";
    else if (game==3) { m1="1 Red   2 Black   3 Odd   4 Even"; m2="5 Specific number   0 Casino menu"; }
    else { m1=game==1?"1 Start poker hand (CPU fills empty seats)":game==2?"1 Place blackjack bet":"1 Spin slots (pair returns stake; triple pays 10x)"; m2="0 Return to casino menu"; }
    row(h-5,w,m1); row(h-4,w,m2); row(h-3,w,m3);
    row(h-2,w,"Enter a number or amount, then press Enter.");
    row(h-1,w,"Ctrl-C exits | Recent results stay above");
    snprintf(b, sizeof b, "> %s", input + (len > w - 4 ? len - w + 4 : 0));
    row(h, w, b);
    printf("\033[%d;%dH\033[?25h", h, (int)strlen(b) + 1);
    fflush(stdout);
}
int main(int argc, char **argv)
{
    char host[256]="127.0.0.1", port[16]="8080";
    if (argc==1) {
        char selection[32];
        puts("CASINO ROYALE\n1 Host a casino\n2 Join a casino\n3 How to play\n0 Exit");
        for (;;) {
            printf("Choose: "); fflush(stdout);
            if (!fgets(selection,sizeof selection,stdin)) return 0;
            if (selection[0]=='0') return 0;
            if (selection[0]=='3') { puts("Join with a name. Start with 2-4 players. Choose games using numbered menus. Lowest balance at five minutes or bankruptcy ends a round. Last survivor wins."); continue; }
            if (selection[0]=='1') {
                host_pid=fork();
                if (host_pid==0) { freopen("casino_server.log","w",stdout); freopen("casino_server.log","a",stderr); execl("./casino_server","casino_server",port,(char*)NULL); _exit(127); }
                if (host_pid<0) { perror("fork"); return 1; }
                atexit(stop_host); struct timespec delay={0,300000000}; nanosleep(&delay,NULL);
                int result; if(waitpid(host_pid,&result,WNOHANG)==host_pid) { host_pid=-1; fprintf(stderr,"Server failed; check casino_server.log\n"); return 1; } break;
            }
            if (selection[0]=='2') { printf("Host IP (Enter for this computer): "); fflush(stdout); if(!fgets(host,sizeof host,stdin)) return 0; host[strcspn(host,"\r\n")]=0; if(!*host) strcpy(host,"127.0.0.1"); break; }
        }
    } else if (argc==3) { snprintf(host,sizeof host,"%s",argv[1]); snprintf(port,sizeof port,"%s",argv[2]); }
    else { fprintf(stderr,"Usage: %s [host port]\n",argv[0]); return 1; }
    struct addrinfo hints = {0}, *r, *q;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &r))
        return 1;
    int fd = -1;
    for (q = r; q; q = q->ai_next)
    {
        fd = socket(q->ai_family, q->ai_socktype, q->ai_protocol);
        if (fd >= 0 && !connect(fd, q->ai_addr, q->ai_addrlen))
            break;
        if (fd >= 0)
            close(fd);
        fd = -1;
    }
    freeaddrinfo(r);
    if (fd < 0)
    {
        perror("connect");
        return 1;
    }
    if (!isatty(0) || !isatty(1))
    {
        fprintf(stderr, "Interactive terminal required\n");
        return 1;
    }
    if (tcgetattr(0, &old))
        return 1;
    struct termios t = old;
    t.c_lflag &= ~(ICANON | ECHO);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(0, TCSAFLUSH, &t))
        return 1;
    raw = 1;
    atexit(restore);
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    signal(SIGPIPE, SIG_IGN);
    printf("\033[?1049h\033[?1007l\033[2J");
    char buf[1024];
    int used = 0;
    while (!quit)
    {
        struct pollfd f[2] = {{fd, POLLIN, 0}, {0, POLLIN, 0}};
        poll(f, 2, 100);
        if (f[0].revents)
        {
            char b[1024];
            int n = recv(fd, b, sizeof b, 0);
            if (n <= 0)
                break;
            for (int i = 0; i < n; i++)
            {
                if (b[i] == '\n')
                {
                    buf[used] = 0;
                    line(buf);
                    used = 0;
                }
                else if (used < 1023 && b[i] != '\r')
                    buf[used++] = b[i];
            }
        }
        if (f[1].revents & POLLIN)
        {
            char c;
            while (read(0, &c, 1) == 1)
            {
                if (terminal_control((unsigned char)c))
                    continue;
                if (c == '\n' || c == '\r')
                {
                    char command[512];
                    menu_command(input,command,sizeof command);
                    int length = (int)strlen(command);
                    if (length) command[length++] = '\n';
                    int off = 0;
                    while (off < length)
                    {
                        int n = send(fd, command + off, length - off, 0);
                        if (n <= 0)
                        {
                            quit = 1;
                            break;
                        }
                        off += n;
                    }
                    len = 0;
                    input[0] = 0;
                }
                else if (c == 127 || c == 8)
                {
                    if (len)
                        input[--len] = 0;
                }
                else if (c >= 32 && c < 127 && len < 254)
                {
                    input[len++] = c;
                    input[len] = 0;
                }
            }
        }
        draw();
    }
    close(fd);
    return 0;
}
