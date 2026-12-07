// lzaserver's accounts and save sync (lzaserver_accounts.c; protocol: runtime/acct_proto.h)
#pragma once
#include <stdbool.h>

typedef struct {
    int port;           // TCP (the same number as the UDP port)
    char bind[64];      // the address to listen on ("" all)
    char data[512];     // the server's folder: accounts, saves, its certificate
    char cert[512], key[512];  // the operator's own certificate + key (PEM); "" = our own in <data>/tls
    bool signup;        // new accounts from the game (false: only lzaserver --add-user)
    int save_max_mb;    // one save at most
    int versions;       // versions of a game's save kept per account
    int quota_mb;       // per account, every game's versions together
    int max_accounts;
} AccountsOptions;

int accounts_start(const AccountsOptions *o);  // 0: listening (its own threads)
// (lzaserver.c) a listening socket on that port: bind "" = IPv6 and IPv4 both, else that address; *fam its family.
// The socket as an integer (Windows' SOCKET, else the file descriptor); NO_SOCK on failure.
#ifdef _WIN32
#include <winsock2.h>
SOCKET lza_listen(int type, const char *bind_addr, int port, int *fam);
#else
int lza_listen(int type, const char *bind_addr, int port, int *fam);
#endif
int accounts_add_user(const AccountsOptions *o, const char *name);
// The console's account commands (any thread, server running or not): make NAME with that password, or (reset) give
// it a new one - signed out everywhere. 0 done (err = the account's name); else err says why.
int accounts_admin_user(const char *name, const char *password, bool reset, char *err, size_t en);
void accounts_set_signup(bool open);  // (new accounts from the game: on / off)
bool accounts_signup_open(void);
int accounts_count(void);
void accounts_random_password(char *out, size_t n);
// A play ticket (JOIN, acct_proto.h) by its id: its key and account name; false: unknown or expired (any thread)
#include <stdint.h>
#include <stddef.h>
bool accounts_ticket(const uint8_t id[8], uint8_t key[16], char *name, size_t n);
