// libFuzzer harness: lzaserver's accounts requests (acct_proto.h framing, CREATE / LOGIN / JOIN / INFO / GET / PUT ...),
// the fuzzer's bytes standing in for what a client sends over TLS. "@T@" in the input becomes a live session token of
// the account "fuzzer" (made at the start), so signed-in requests are reached too. Data in /tmp. Build + run: fuzz/run.sh
#include "../lzaserver_accounts.c"
sock_t lza_listen(int type, const char *bind_addr, int port, int *fam) { (void)type, (void)bind_addr, (void)port, (void)fam; return NO_SOCK; }

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    static bool init;
    static char tok[ACCT_TOKEN_MAX + 1];
    if (!init) {
        init = true;
        freopen("/dev/null", "w", stdout);
        snprintf(g_o.data, sizeof g_o.data, "/tmp/lzafuzz-%d", (int)getpid());
        g_o.signup = true, g_o.save_max_mb = 1, g_o.versions = 3, g_o.quota_mb = 3, g_o.max_accounts = 40;
        char err[100];
        accounts_admin_user("fuzzer", "password123", false, err, sizeof err);
        pthread_mutex_lock(&g_store);
        session_new("fuzzer", "dev", tok);
        pthread_mutex_unlock(&g_store);
    }
    if (n > (1u << 20)) return 0;
    uint8_t *b = malloc(n * 40 + 16);
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (i + 2 < n && d[i] == '@' && d[i + 1] == 'T' && d[i + 2] == '@') {
            size_t tl = strlen(tok);
            memcpy(b + k, tok, tl), k += tl, i += 2;
        } else b[k++] = d[i];
    }
    Conn c;
    memset(&c, 0, sizeof c);
    snprintf(c.ip, sizeof c.ip, "10.0.%u.%u", n ? d[0] : 0, n > 1 ? d[1] : 0);
    c.fz = b, c.fzn = k;
    serve(&c);
    free(b);
    return 0;
}
