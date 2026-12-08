// nn::account: the real device manages users via the acc:u0 service; the host keeps the users the front end gives it.
// Users: DM_USERS=<uid>:<name>,<uid>:<name>,... (uid: 32 hex digits, the Uid's two words; name: UTF-8, percent-encoded, at most 32 bytes) and DM_USER=<uid>, the user the game
// starts with (the console's preselected user). Without DM_USERS there is one user, the fixed k_uid named DM_NICK (default Player), as before. k_uid's save is the application's
// save directory (DM_SAVE), the one every earlier run kept; another user's is DM_SAVE_user_<uid> (dm_account_save_dir), so each user has a save of its own as on the console
// (Super Mario Bros. Wonder keeps a save file per user and adds one through the user selector, which with one user could offer nobody).
// The user selector (ShowUserSelector) asks the front end (front_user_select: the Android launcher's picker); without one it takes the preselected user, as before.
// Online accounts (network service account / Nintendo Account authorization / tokens) are out of scope and uniformly return RES_FAIL; the async context's completion event fires immediately.
#include "hle.h"
#include "hle_online.h"
#include "front.h"

typedef struct { uint64_t v[2]; } Uid;                 // nn::account::Uid, 16 bytes
typedef struct { uint64_t v[3]; } UserHandle;          // nn::account::UserHandle, 24 bytes
_Static_assert(sizeof(Uid) == 16, "Uid");
static const Uid k_uid = {{0x78626c0000000001ull, 0x53574e4154495645ull}};   // Non-zero means valid
// A host-issued handle has a session token in the third word. GetUserId also accepts handles made by a game.
#define HANDLE_MAGIC 0x55534552484e444cull                                    // "USERHNDL"
#define USERS_MAX 8                                                           // the console's limit
#define RES_ACC_CANCELLED ((Result)(124 | (1 << 9)))                          // account module 124, description 1: the user selector was cancelled (2124-0001)

typedef struct { Uid uid; char name[33]; } user_t;
static user_t g_users[USERS_MAX]; static int g_nusers, g_def;
static pthread_once_t g_users_once = PTHREAD_ONCE_INIT;

static int uid_eq(const Uid *a, const Uid *b) { return a->v[0] == b->v[0] && a->v[1] == b->v[1]; }
static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static int uid_parse(const char *s, Uid *out) {   // 32 hex digits → the Uid (v[0] first); 1 when valid and not zero
    uint64_t w[2] = {0, 0};
    for (int i = 0; i < 32; i++) { int h = hexv(s[i]); if (h < 0) return 0; w[i / 16] = w[i / 16] << 4 | (uint64_t)h; }
    out->v[0] = w[0]; out->v[1] = w[1];
    return (w[0] | w[1]) != 0;
}
static void uid_hex(const Uid *u, char out[33]) { snprintf(out, 33, "%016llx%016llx", (unsigned long long)u->v[0], (unsigned long long)u->v[1]); }
static void users_load(void) {
    const char *e = getenv("DM_USERS");
    int entry = 0;
    for (const char *p = e; p && *p && g_nusers < USERS_MAX; ) {
        const char *end = strchr(p, ','); size_t len = end ? (size_t)(end - p) : strlen(p);
        user_t u; memset(&u, 0, sizeof u); entry++;
        if (len > 33 && p[32] == ':' && uid_parse(p, &u.uid)) {
            size_t o = 0;
            for (size_t i = 33; i < len && o < 32; i++) {   // the name, percent-decoded (so a comma or a colon in it cannot end the entry)
                if (p[i] == '%' && i + 2 < len && hexv(p[i + 1]) >= 0 && hexv(p[i + 2]) >= 0) { u.name[o++] = (char)(hexv(p[i + 1]) << 4 | hexv(p[i + 2])); i += 2; }
                else u.name[o++] = p[i];
            }
            int dup = 0; for (int k = 0; k < g_nusers; k++) dup |= uid_eq(&g_users[k].uid, &u.uid);
            if (!dup) g_users[g_nusers++] = u; else LOG("[RED] account: DM_USERS entry %d names the user of an earlier entry: left out", entry);   // by place: a uid is a stable identifier, logs are shared
        } else LOG("[RED] account: DM_USERS entry %d (%zu bytes) is not <32 hex digits>:<name>: left out", entry, len);   // not its text: a name, logs are shared
        p = end ? end + 1 : p + len;
    }
    if (!g_nusers) {   // one local user, as before
        const char *n = getenv("DM_NICK");
        g_users[0].uid = k_uid; strncpy(g_users[0].name, n && *n ? n : "Player", 32); g_nusers = 1;
    }
    for (int k = 0; k < g_nusers; k++) if (!g_users[k].name[0]) snprintf(g_users[k].name, sizeof g_users[k].name, "Player %d", k + 1);
    const char *d = getenv("DM_USER"); Uid du;
    if (d && *d && uid_parse(d, &du)) {
        for (int k = 0; k < g_nusers; k++) if (uid_eq(&g_users[k].uid, &du)) g_def = k;
        if (!uid_eq(&g_users[g_def].uid, &du)) LOG("[RED] account: DM_USER is none of the %d users: the first starts", g_nusers);
    }
    if (g_nusers > 1 || e) {
        LOG("account: %d user(s), the game starts with user %d", g_nusers, g_def + 1);   // by number: neither the name nor the uid reaches the shared log
    }
}
static void users(void) { pthread_once(&g_users_once, users_load); }
static int user_index(const Uid *u) { users(); if (!u) return -1; for (int k = 0; k < g_nusers; k++) if (uid_eq(&g_users[k].uid, u)) return k; return -1; }

// A user's save directory under the application's save directory base (DM_SAVE, no trailing slash): base itself for k_uid (the save every earlier run kept) and for no user
// (the device save's caller), base_user_<uid> for every other user. 1 when it is base. hle_fs.c MountSaveData / EnsureSaveData / IsSaveDataExisting
int dm_account_save_dir(const void *uid, const char *base, char *out, size_t cap) {
    const Uid *u = uid;
    if (!u || uid_eq(u, &k_uid) || !(u->v[0] | u->v[1])) { snprintf(out, cap, "%s", base); return 1; }
    char h[33]; uid_hex(u, h);
    snprintf(out, cap, "%s_user_%s", base, h);
    return 0;
}
// How many users the console has (DM_USERS, else the one fixed user): hle_fs.c frees a save's mount name on Unmount only when there is more than one
int dm_account_users(void) { users(); return g_nusers; }

// The front end's user picker (front.h): without one (the Mac, iOS, the unit tests) -2, and the host takes the preselected user
__attribute__((weak)) int front_user_select(const char *const *names, const int *offered, int n, int def) { (void)names; (void)offered; (void)n; (void)def; return -2; }

HLE_FORCE("_ZN2nn7account10InitializeEv", "connects to the acc:u0 account service; the host keeps the front end's users (DM_USERS)", void, h_acc_Init, void) { users(); }

static int list_users(Uid *out, int max) { users(); int k = 0; for (; out && k < max && k < g_nusers; k++) out[k] = g_users[k].uid; return k; }
HLE_FORCE("_ZN2nn7account13ListOpenUsersEPiPNS0_3UidEi", "list of open users; the preselected user", Result, h_acc_ListOpen, int *n, Uid *out, int max) {
    users(); *n = 0;
    if (max > 0 && out) { out[0] = g_users[g_def].uid; *n = 1; }
    return RES_OK;
}
HLE_FORCE("_ZN2nn7account12ListAllUsersEPiPNS0_3UidEi", "list of all users (DM_USERS; Super Mario 3D World + Bowser's Fury)", Result, h_acc_ListAll, int *n, Uid *out, int max) {
    *n = list_users(out, max); return RES_OK;
}
// UserSelectionSettings: the users not to offer (8 Uids at 0: a game lists the users that already have a save, for instance) and isSkipEnabled at 0x80 (with one user to
// offer, the console takes it without showing the selector)
HLE_FORCE_BIG("_ZN2nn7account16ShowUserSelectorEPNS0_3UidERKNS0_21UserSelectionSettingsE", "user selection applet; the front end's picker (DM_USERS), else the preselected user", Result, h_acc_ShowSel, Uid *out, const void *settings) { DM_APPLET("user selector");
    users();
    const Uid *inv = settings; const uint8_t *s = settings;
    int offered[USERS_MAX], nof = 0, last = -1;
    for (int k = 0; k < g_nusers; k++) {
        offered[k] = 1;
        for (int j = 0; settings && j < 8; j++) if ((inv[j].v[0] | inv[j].v[1]) && uid_eq(&inv[j], &g_users[k].uid)) offered[k] = 0;
        if (offered[k]) { nof++; last = k; }
    }
    if (!nof) { LOG("account: user selector: every user is on the game's list of users not to offer: cancelled"); return RES_ACC_CANCELLED; }
    int pick;
    if (g_nusers == 1 || (nof == 1 && settings && s[0x80])) pick = last;   // one user (as before), or one to offer with skipping allowed
    else {
        const char *names[USERS_MAX]; for (int k = 0; k < g_nusers; k++) names[k] = g_users[k].name;
        pick = front_user_select(names, offered, g_nusers, g_def);
        if (pick == -2) pick = offered[g_def] ? g_def : last;   // no picker: the preselected user, else one the game offers
        if (pick < 0 || pick >= g_nusers || !offered[pick]) { LOG("account: user selector cancelled"); return RES_ACC_CANCELLED; }
    }
    LOG("account: user selector: user %d (%d of %d offered)", pick + 1, nof, g_nusers);
    *out = g_users[pick].uid; return RES_OK;
}
typedef struct account_session {
    uint64_t token;
    unsigned user;
    struct account_session *next;
} account_session;
static pthread_mutex_t g_account_mu = PTHREAD_MUTEX_INITIALIZER;
static account_session *g_accounts;
static uint64_t g_account_token = HANDLE_MAGIC;
static unsigned g_pushed_users;
static int g_open_popped;

static void open_user_handle(UserHandle *h, const Uid *uid) {
    int user = user_index(uid);
    *h = (UserHandle){{uid->v[0], uid->v[1], HANDLE_MAGIC}};
    if (user < 0) return;   // retain the ABI for a handle the game constructed itself
    account_session *session = malloc(sizeof *session);
    if (!session) die("account: out of memory opening a user");
    pthread_mutex_lock(&g_account_mu);
    h->v[2] = ++g_account_token;
    *session = (account_session){h->v[2], (unsigned)user, g_accounts};
    g_accounts = session;
    pthread_mutex_unlock(&g_account_mu);
}

static int account_handle_open(const UserHandle *h) {
    if (!h) return 0;
    if (h->v[2] == HANDLE_MAGIC) return 1;   // fallback handle issued by open_user_handle
    pthread_mutex_lock(&g_account_mu);
    const account_session *session = g_accounts;
    while (session && session->token != h->v[2]) session = session->next;
    int open = session && g_users[session->user].uid.v[0] == h->v[0]
                       && g_users[session->user].uid.v[1] == h->v[1];
    pthread_mutex_unlock(&g_account_mu);
    return open;
}

static unsigned open_users_mask(const char *text) {
    unsigned mask = 0;
    for (const char *p = text; p && *p; p++) {
        int digit = hexv(*p);
        if (digit < 0) return 0;
        mask = (mask << 4) | (unsigned)digit;
        if (mask >= (1u << USERS_MAX)) return 0;
    }
    return mask;
}

unsigned dm_account_pushed_users(void) {
    pthread_mutex_lock(&g_account_mu);
    unsigned mask = g_pushed_users;
    pthread_mutex_unlock(&g_account_mu);
    return mask;
}

HLE_FORCE("_ZN2nn7account12PopOpenUsersEPiPNS0_10UserHandleEi", "consume users handed over by the previous program", void, h_acc_PopOpen, int *n, UserHandle *out, int max) {
    users();
    pthread_mutex_lock(&g_account_mu);
    unsigned mask = g_open_popped ? 0 : open_users_mask(getenv("DM_OPEN_USERS"));
    g_open_popped = 1;
    pthread_mutex_unlock(&g_account_mu);
    int count = 0;
    for (int i = 0; out && i < g_nusers && count < max; i++)
        if (mask & (1u << i)) open_user_handle(out + count++, &g_users[i].uid);
    if (n) *n = count;
}

HLE_FORCE("_ZN2nn7account13PushOpenUsersEv", "snapshot current open users for the next program", void, h_acc_PushOpen, void) {
    pthread_mutex_lock(&g_account_mu);
    g_pushed_users = 0;
    for (account_session *session = g_accounts; session; session = session->next)
        g_pushed_users |= 1u << session->user;
    pthread_mutex_unlock(&g_account_mu);
}
HLE_FORCE("_ZN2nn7account22TryOpenPreselectedUserEPNS0_10UserHandleE", "user preselected at launch: DM_USER (returns bool)", unsigned, h_acc_TryOpenPre, UserHandle *h) {
    users(); open_user_handle(h, &g_users[g_def].uid); return 1;
}
// The aborting form (Super Mario Odyssey, SDK 7): without the hook the SDK's IPC call fails and aborts with no message. In SDK 6 the same symbol returns a Result, and Fire Emblem: Three Houses
// skips its save mount when it is non-zero (main+0x53b7e0); returning void left the handle pointer in w0, so the game never mounted "save" and its loading screen waited forever for save:/system.
// It returns 0 now, which SDK 7+ callers ignore
HLE_FORCE("_ZN2nn7account19OpenPreselectedUserEPNS0_10UserHandleE", "user preselected at launch: DM_USER (returns a Result in SDK 6, later versions abort on failure)", Result, h_acc_OpenPre, UserHandle *h) {
    users(); open_user_handle(h, &g_users[g_def].uid); return RES_OK;
}
HLE_FORCE("_ZN2nn7account17GetLastOpenedUserEPNS0_3UidE", "last opened user: the preselected user (Super Mario Odyssey)", Result, h_acc_LastOpened, Uid *out) { users(); *out = g_users[g_def].uid; return RES_OK; }
HLE_FORCE("_ZN2nn7account8OpenUserEPNS0_10UserHandleERKNS0_3UidE", "open user; the handle holds the Uid itself", Result, h_acc_OpenUser, UserHandle *h, const Uid *uid) {
    open_user_handle(h, uid); return RES_OK;
}
HLE_FORCE("_ZN2nn7account9GetUserIdEPNS0_3UidERKNS0_10UserHandleE", "gets the Uid from the handle", Result, h_acc_GetUserId, Uid *out, const UserHandle *h) {
    // The SDK's accessor copies the Uid, the handle's first 16 bytes, and returns 0; it never reads the third word (FC 27: nn::account::GetUserId sdk+0x1c0040 calls
    // detail::GetUserId sdk+0x1bede0, ldp x8, x1, [x0]). EA SPORTS FC 27 passes a handle it built and never filled for a second controller's player (third word 0x2)
    out->v[0] = h->v[0]; out->v[1] = h->v[1]; return RES_OK;
}
// nn::account::Nickname = struct { char name[33]; }, UTF-8
HLE_FORCE("_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE", "user nickname: the user's name in DM_USERS (DM_NICK for the one default user)", Result, h_acc_GetNick, char *nick, const Uid *uid) {
    int k = user_index(uid);
    memset(nick, 0, 33); strncpy(nick, g_users[k < 0 ? g_def : k].name, 32);
    return RES_OK;
}

// Local Mystery Gift and the in-host services use the host's local account.
// Otherwise the account check returns the SDK applet's cancellation result (2124-0001).
static int local_gift_account(const UserHandle *h) { return dm_bcat_local_gifts() && account_handle_open(h); }
HLE_FORCE("_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE", "check account availability for an in-host service",
          Result, h_acc_EnsureNsa, const UserHandle *h) {
    return (local_gift_account(h) || dm_onl_on()) ? RES_OK : RES_ACC_CANCELLED;
}
HLE_FORCE("_ZN2nn7account26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE", "account ID for an in-host service",
          Result, h_acc_GetNsaId, uint64_t *id, const UserHandle *h) {
    int gift = local_gift_account(h);
    if (!gift && !dm_onl_on()) return RES_FAIL;
    *id = gift ? h->v[0] : 1;
    return RES_OK;
}
HLE_FORCE("_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE", "network service account token, out of scope; cut", Result, h_acc_LoadTok, uint64_t *n, char *buf, uint64_t sz, const UserHandle *h) {
    static const char local_token[] = "local-bcat";
    if (local_gift_account(h) && buf && sz >= sizeof local_token) {
        memcpy(buf, local_token, sizeof local_token);
        if (n) *n = sizeof local_token - 1;
        return RES_OK;
    }
    // With the in-host services (hle_online.h): a token for their sign-in, which takes any. A JWT in form, algorithm "none", subject "1", no signature
    static const char tok[] = "eyJhbGciOiJub25lIn0.eyJzdWIiOiIxIn0.";
    if (dm_onl_on() && buf && sz >= sizeof tok) { memcpy(buf, tok, sizeof tok); if (n) *n = sizeof tok - 1; return RES_OK; }
    if (n) *n = 0; return RES_FAIL;
}
HLE_FORCE("_ZN2nn7account40ShowLicenseRequirementsForNetworkServiceERKNS0_10UserHandleE", "online membership notice applet, out of scope; cut", Result, h_acc_ShowLic, const UserHandle *h) { (void)h; return RES_FAIL; }
// The Nintendo Account's cached profile (birthday, country): no Nintendo Account is linked on the host, so loading fails and the game skips its getters (Big Brain Academy: Brain vs. Brain, main+0xab8bc)
HLE_FORCE("_ZN2nn7account29LoadCachedNintendoAccountInfoEPNS0_25CachedNintendoAccountInfoERKNS0_10UserHandleEPvm", "cached Nintendo Account info: none linked, fails", Result, h_acc_LoadNaInfo,
          void *info, const UserHandle *h, void *buf, uint64_t sz) { (void)info; (void)h; (void)buf; (void)sz; return RES_FAIL; }

// AsyncContext / NintendoAccountAuthorizationRequestContext: completion is immediate and local.
// AsyncContext is built by the SDK's own constructor, which is not taken over: it writes the class's vtable and nulls the IPC object pointer at +0x18, and sends
// nothing (SDK 19.3.11: sdk+0x1ad6c8). No interface below sets that pointer, so the SDK's destructor, reached through the vtable, finds no session to close.
// The object is polymorphic: Pokémon Friends' C# binding deletes it from nn.account.AsyncContext's finalizer through the virtual deleting destructor, inlined
// in main (main+0x5b64f0), which the D1Ev takeover below never sees. A host constructor that wrote no memory left the allocator's bytes in the vtable word,
// and that call jumped through them (docs/reference/services.md, "An account AsyncContext needs its SDK constructor").
// NintendoAccountAuthorizationRequestContext has no vtable: its constructor writes no memory, and its contents are read and written only by the interfaces below.
HLE_FORCE("_ZN2nn7account44EnsureNetworkServiceAccountIdTokenCacheAsyncEPNS0_12AsyncContextERKNS0_10UserHandleE",
          "the in-host account credential is available immediately", Result, h_acc_EnsureTokAsync, void *ctx, const UserHandle *h) {
    (void)ctx;
    return (local_gift_account(h) || dm_onl_on()) ? RES_OK : RES_FAIL;
}
HLE_FORCE("_ZN2nn7account12AsyncContext14GetSystemEventEPNS_2os11SystemEventE", "async completion event; fires immediately", Result, h_acc_AcGetEv, void *self, void *ev) { (void)self; hle_signal_system_event(ev); return RES_OK; }
HLE_FORCE("_ZN2nn7account12AsyncContext9GetResultEv", "result of the local account request", Result, h_acc_AcGetRes, void *self) {
    (void)self;
    return (dm_bcat_local_gifts() || dm_onl_on()) ? RES_OK : RES_FAIL;
}
HLE_FORCE("_ZN2nn7account42NintendoAccountAuthorizationRequestContextC1Ev", "Nintendo Account authorization, out of scope; the constructor writes no memory", void, h_acc_NaCtor, void *self) { (void)self; }
HLE_FORCE("_ZN2nn7account42NintendoAccountAuthorizationRequestContextD1Ev", "Nintendo Account authorization, out of scope", void, h_acc_NaDtor, void *self) { (void)self; }
HLE_FORCE("_ZN2nn7account41CreateNintendoAccountAuthorizationRequestEPNS0_42NintendoAccountAuthorizationRequestContextERKNS0_10UserHandleERKNS0_45NintendoAccountAuthorizationRequestParametersEPvm",
          "Nintendo Account authorization, out of scope; cut", Result, h_acc_NaCreate, void *ctx, const UserHandle *h, const void *prm, void *buf, uint64_t sz) {
    (void)ctx; (void)h; (void)prm; (void)buf; (void)sz; return RES_FAIL;
}
HLE_FORCE("_ZN2nn7account42NintendoAccountAuthorizationRequestContext14GetSystemEventEPNS_2os11SystemEventE", "authorization completion event; fires immediately", Result, h_acc_NaGetEv, void *self, void *ev) { (void)self; hle_signal_system_event(ev); return RES_OK; }
HLE_FORCE("_ZN2nn7account42NintendoAccountAuthorizationRequestContext34GetResultWithInteractionIfRequiredEv", "authorization result; always fails", Result, h_acc_NaGetRes, void *self) { (void)self; return RES_FAIL; }
HLE_FORCE("_ZN2nn7account42NintendoAccountAuthorizationRequestContext10GetIdTokenEPmPcm", "authorization token; always fails", Result, h_acc_NaGetTok, void *self, uint64_t *n, char *buf, uint64_t sz) {
    (void)self; (void)buf; (void)sz; if (n) *n = 0; return RES_FAIL;
}
HLE_FORCE("_ZN2nn7account42NintendoAccountAuthorizationRequestContext20GetAuthorizationCodeEPmPcm", "authorization code; always fails", Result, h_acc_NaGetCode, void *self, uint64_t *n, char *buf, uint64_t sz) {
    (void)self; (void)buf; (void)sz; if (n) *n = 0; return RES_FAIL;
}
HLE_FORCE("_ZN2nn7account42NintendoAccountAuthorizationRequestContext8GetStateEPmPcm", "authorization state string; always fails", Result, h_acc_NaGetState, void *self, uint64_t *n, char *buf, uint64_t sz) {
    (void)self; (void)buf; (void)sz; if (n) *n = 0; return RES_FAIL;
}

// ---------- Account interfaces used by newer SDKs: user enumeration / existence / profile image, the remaining AsyncContext members ----------
HLE_FORCE("_ZN2nn7account12GetUserCountEPi", "user count (DM_USERS)", Result, h_acc_UserCount, int *n) { users(); *n = g_nusers; return RES_OK; }
HLE_FORCE("_ZN2nn7account18ListQualifiedUsersEPiPNS0_3UidEi", "list of qualified users: every user (DM_USERS)", Result, h_acc_ListQual, int *n, Uid *out, int max) {
    *n = list_users(out, max); return RES_OK;
}
HLE_FORCE("_ZN2nn7account16GetUserExistenceEPbRKNS0_3UidE", "whether a user exists: one of DM_USERS", Result, h_acc_Exists, uint8_t *out, const Uid *uid) {
    *out = user_index(uid) >= 0; return RES_OK;
}
HLE_FORCE_BIG("_ZN2nn7account15ShowUserCreatorEv", "user creation applet; users are added in the launcher's settings", Result, h_acc_ShowCreator, void) { DM_APPLET("user creator"); return RES_OK; }
// Every user on a console has a profile image, a 256x256 JPEG, and games decode it without checking the Result: Burnout Paradise Remastered handed the empty buffer of a failed load to
// nn::image::JpegDecoder, which asserted (GitHub issue #1118). Every host user's is the same plain 256x256 baseline JPEG (670 bytes); the size is the image's, the copy what the buffer holds
static const char k_profile_jpeg[] =
    "\xff\xd8\xff\xe0\x00\x10\x4a\x46\x49\x46\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00\xff\xdb\x00\x43\x00\x08\x06\x06\x07\x06\x05\x08\x07\x07\x07\x09\x09\x08\x0a\x0c"
    "\x14\x0d\x0c\x0b\x0b\x0c\x19\x12\x13\x0f\x14\x1d\x1a\x1f\x1e\x1d\x1a\x1c\x1c\x20\x24\x2e\x27\x20\x22\x2c\x23\x1c\x1c\x28\x37\x29\x2c\x30\x31\x34\x34\x34\x1f\x27"
    "\x39\x3d\x38\x32\x3c\x2e\x33\x34\x32\xff\xdb\x00\x43\x01\x09\x09\x09\x0c\x0b\x0c\x18\x0d\x0d\x18\x32\x21\x1c\x21\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32"
    "\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\x32\xff\xc0"
    "\x00\x11\x08\x01\x00\x01\x00\x03\x01\x22\x00\x02\x11\x01\x03\x11\x01\xff\xc4\x00\x15\x00\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x05"
    "\xff\xc4\x00\x14\x10\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xff\xc4\x00\x15\x01\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x05\xff\xc4\x00\x14\x11\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xff\xda\x00\x0c\x03\x01\x00\x02\x11\x03\x11\x00\x3f"
    "\x00\x8e\x02\xe2\x50\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x3f\xff\xd9";
HLE_FORCE("_ZN2nn7account16LoadProfileImageEPmPvmRKNS0_3UidE", "user profile image: every user's is a plain 256x256 JPEG", Result, h_acc_LoadImage, uint64_t *n, void *buf, uint64_t sz, const Uid *uid) {
    (void)uid; uint64_t len = sizeof k_profile_jpeg - 1;
    if (buf) memcpy(buf, k_profile_jpeg, sz < len ? sz : len);
    if (n) *n = len; return RES_OK;
}
// The save-data thumbnail is what the system's data management screen shows next to a save (The Great Ace Attorney Chronicles, SDK 10); the host has no such screen and keeps none
HLE_FORCE("_ZN2nn7account27StoreSaveDataThumbnailImageERKNS0_3UidEPKvm", "save-data thumbnail for the system's data management screen; the host keeps none", Result, h_acc_StoreThumb, const Uid *uid, const void *img, uint64_t n) {
    (void)uid; (void)img; (void)n; return RES_OK;
}
HLE_FORCE("_ZN2nn7account28DeleteSaveDataThumbnailImageERKNS0_3UidE", "save-data thumbnail; the host keeps none", Result, h_acc_DeleteThumb, const Uid *uid) { (void)uid; return RES_OK; }
HLE_FORCE("_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE", "network service account availability for local gifts and in-host services", Result, h_acc_NsaAvail, uint8_t *out, const UserHandle *h) { *out = (uint8_t)(local_gift_account(h) || dm_onl_on()); return RES_OK; }
HLE_FORCE("_ZN2nn7account9CloseUserERKNS0_10UserHandleE", "close an opened user", void, h_acc_CloseUser, const UserHandle *h) {
    if (!h) return;
    pthread_mutex_lock(&g_account_mu);
    account_session **link = &g_accounts;
    while (*link && (*link)->token != h->v[2]) link = &(*link)->next;
    account_session *session = *link;
    if (session) *link = session->next;
    pthread_mutex_unlock(&g_account_mu);
    free(session);
}
HLE_FORCE("_ZN2nn7account12AsyncContext6CancelEv", "async context cancel; no request", Result, h_acc_AcCancel, void *self) { (void)self; return RES_OK; }
HLE_FORCE("_ZN2nn7account12AsyncContext7HasDoneEPb", "async context: always done", Result, h_acc_AcHasDone, void *self, uint8_t *done) { (void)self; *done = 1; return RES_OK; }
HLE_FORCE("_ZN2nn7account12AsyncContextD1Ev", "async context destructor; no session to close", void, h_acc_AcDtor, void *self) { (void)self; }
HLE_FORCE("_ZN2nn7account12AsyncContextaSEOS1_", "async context move assignment; the object holds no host state", void *, h_acc_AcMove, void *self, void *other) { (void)other; return self; }
