// DM_PAD_STYLE (Android): the style each controller is shown in (dm_pad_style), by player or by input device name. No input state: android/input_android.c applies it
#pragma once
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "dm_input.h"

enum { PAD_STYLE_RULES = 8, PAD_STYLE_NAME = 64 };
// player: 0-based; -1 with no device: every controller
typedef struct { int player; char device[PAD_STYLE_NAME]; dm_pad_style_kind style; } pad_style_rule;
typedef struct { int n; pad_style_rule rule[PAD_STYLE_RULES]; } pad_style_rules;

static const char *const PAD_STYLE_NAMES[] = {[DM_PAD_STYLE_AUTO] = "auto", [DM_PAD_STYLE_PRO] = "pro", [DM_PAD_STYLE_DUAL] = "dual",
                                              [DM_PAD_STYLE_LEFT] = "left", [DM_PAD_STYLE_RIGHT] = "right"};
static inline const char *pad_style_kind_name(dm_pad_style_kind kind) { return PAD_STYLE_NAMES[kind]; }
static inline int pad_style_kind_parse(const char *s, size_t n, dm_pad_style_kind *out) {
    for (size_t i = 0; i < sizeof PAD_STYLE_NAMES / sizeof PAD_STYLE_NAMES[0]; i++)
        if (strlen(PAD_STYLE_NAMES[i]) == n && !strncmp(s, PAD_STYLE_NAMES[i], n)) { *out = (dm_pad_style_kind)i; return 1; }
    return 0;
}
static inline int pad_style_all_digits(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) if (s[i] < '0' || s[i] > '9') return 0;
    return n > 0;
}
// One entry, n characters: "<style>" for every controller, or "<player>=<style>" (1..players) / "<device name>=<style>", split at the last '=' (a name may hold one). 0 when
// it is none of these
static inline int pad_style_rule_parse(const char *entry, size_t n, int players, pad_style_rule *r) {
    memset(r, 0, sizeof *r);
    r->player = -1;
    const char *eq = NULL;
    for (size_t i = 0; i < n; i++) if (entry[i] == '=') eq = entry + i;
    if (!eq) return pad_style_kind_parse(entry, n, &r->style);
    size_t who = (size_t)(eq - entry);
    if (!pad_style_kind_parse(eq + 1, n - who - 1, &r->style) || !who || who >= PAD_STYLE_NAME) return 0;
    if (!pad_style_all_digits(entry, who)) { memcpy(r->device, entry, who); return 1; }
    int player = 0;
    for (size_t i = 0; i < who && player <= players; i++) player = player * 10 + (entry[i] - '0');
    if (player < 1 || player > players) return 0;
    r->player = player - 1;
    return 1;
}
// Returns 0 and leaves r empty on bad input
static inline int pad_style_rules_parse(const char *s, int players, pad_style_rules *r) {
    memset(r, 0, sizeof *r);
    if (!s) return 1;
    size_t len = strlen(s);
    if (len && s[len - 1] == ',') return 0;
    pad_style_rules parsed = {0};
    for (const char *entry = s; *entry;) {
        const char *comma = strchr(entry, ',');
        size_t n = comma ? (size_t)(comma - entry) : strlen(entry);
        if (parsed.n == PAD_STYLE_RULES || !pad_style_rule_parse(entry, n, players, &parsed.rule[parsed.n])) return 0;
        parsed.n++;
        entry += n + (comma != NULL);
    }
    *r = parsed;
    return 1;
}
// The rules for the log, as "player 1 dual, a named device left, every controller pro": a device's name is the player's own text, so it is left out
static inline void pad_style_rules_describe(const pad_style_rules *r, char *out, size_t cap) {
    size_t at = 0;
    if (cap) *out = 0;
    for (int i = 0; i < r->n && at < cap; i++) {
        const pad_style_rule *rule = &r->rule[i]; const char *sep = i ? ", " : "", *style = pad_style_kind_name(rule->style);
        int n = rule->device[0] ? snprintf(out + at, cap - at, "%sa named device %s", sep, style)
              : rule->player < 0 ? snprintf(out + at, cap - at, "%severy controller %s", sep, style)
              : snprintf(out + at, cap - at, "%splayer %d %s", sep, rule->player + 1, style);
        if (n < 0) return;
        at += (size_t)n;
    }
}
// A rule naming the device wins over one naming the player, which wins over one for every controller; the first of each
static inline dm_pad_style_kind pad_style_for(const pad_style_rules *r, int player, const char *device) {
    const pad_style_rule *by_player = NULL, *by_all = NULL;
    for (int i = 0; i < r->n; i++) {
        const pad_style_rule *rule = &r->rule[i];
        if (rule->device[0]) { if (device && !strcmp(rule->device, device)) return rule->style; }
        else if (rule->player == player) { if (!by_player) by_player = rule; }
        else if (rule->player < 0 && !by_all) by_all = rule;
    }
    return by_player ? by_player->style : by_all ? by_all->style : DM_PAD_STYLE_AUTO;
}
