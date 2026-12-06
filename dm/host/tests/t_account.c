// account::GetUserId copies the Uid of any handle, as the SDK's accessor does: the host's own handles and handles a game built itself, whatever their third word.
#include "../hle_account.c"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

void hle_signal_system_event(void *g) { (void)g; }
void dm_applet_enter(const char *name) { (void)name; }
void dm_applet_leave(void) {}

int main(void) {
    // A DM_USERS entry the host leaves out, and the user it starts with, are named in the log by place and length only: logs are shared, user names are the player's
    setenv("DM_USERS", "78626c000000000153574e4154495645:Alice,SecretName,78626c000000000153574e4154495645:Bob", 1);
    setenv("DM_USER", "00000000000000000000000000000abc", 1);
    fflush(stderr); FILE *cap = tmpfile(); int saved = dup(2); dup2(fileno(cap), 2);
    users();
    fflush(stderr); dup2(saved, 2); close(saved);
    char logbuf[4096] = {0}; rewind(cap); size_t got = fread(logbuf, 1, sizeof logbuf - 1, cap); fclose(cap); (void)got;
    fputs(logbuf, stderr);
    assert(g_nusers == 1 && !strcmp(g_users[0].name, "Alice"));
    assert(!strstr(logbuf, "SecretName") && !strstr(logbuf, "Alice") && !strstr(logbuf, "Bob"));
    assert(!strstr(logbuf, "78626c") && !strstr(logbuf, "0abc"));   // no uid: a stable identifier would link shared logs
    assert(strstr(logbuf, "entry 3"));   // the duplicate, by its place
    assert(strstr(logbuf, "entry 2") && strstr(logbuf, "10 bytes"));
    UserHandle h; Uid out;
    assert(h_acc_TryOpenPre(&h));
    assert(h_acc_GetUserId(&out, &h) == RES_OK);
    assert(!memcmp(&out, &k_uid, sizeof out));
    assert(h.v[2] != HANDLE_MAGIC && account_handle_open(&h));
    UserHandle wrong_user = h;
    wrong_user.v[0] ^= 1;
    assert(!account_handle_open(&wrong_user));
    h_acc_CloseUser(&h);
    assert(!account_handle_open(&h));
    // A handle the game built: EA SPORTS FC 27's second controller passes third word 0x2, the FC 26 patch reports 8
    const uint64_t third[] = {2, 8, 0, UINT64_MAX};
    for (unsigned i = 0; i < sizeof third / sizeof third[0]; i++) {
        h = (UserHandle){{0x7012222b20, 0x400000001, third[i]}};
        assert(h_acc_GetUserId(&out, &h) == RES_OK);
        assert(out.v[0] == 0x7012222b20 && out.v[1] == 0x400000001);
        assert(h.v[2] == third[i]);
        h.v[0] = h.v[1] = 0;
        assert(h_acc_GetUserId(&out, &h) == RES_OK);
        assert(out.v[0] == 0 && out.v[1] == 0);
    }
    // The network service account check of a local account is the account applet's cancellation, ResultCancelledByUser (2124-0001)
    assert(h_acc_TryOpenPre(&h) && h_acc_EnsureNsa(&h) == 0x27c);
    unsetenv("DM_USER");
    puts("t_account: OK");
    return 0;
}
