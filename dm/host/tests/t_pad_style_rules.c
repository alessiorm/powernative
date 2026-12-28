// DM_PAD_STYLE parsing and lookup (pad_style_rules.h)
#include "../pad_style_rules.h"
#include <stdio.h>

static int g_checks, g_failed;
#define CHECK(c, what) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL: %s (line %d)\n", what, __LINE__); } } while (0)

int main(void) {
    pad_style_rules r;
    CHECK(pad_style_rules_parse(NULL, 8, &r) && r.n == 0 && pad_style_for(&r, 0, "Pad") == DM_PAD_STYLE_AUTO, "unset: the host's choice for everyone");
    CHECK(pad_style_rules_parse("dual", 8, &r) && pad_style_for(&r, 3, "Pad") == DM_PAD_STYLE_DUAL, "a bare style: every controller");
    CHECK(pad_style_rules_parse("2=right", 8, &r) && pad_style_for(&r, 1, NULL) == DM_PAD_STYLE_RIGHT && pad_style_for(&r, 0, NULL) == DM_PAD_STYLE_AUTO,
          "a player number, 1-based");
    CHECK(pad_style_rules_parse("Joy-Con Virtual Gamepad 1=dual,Joy-Con Virtual Gamepad 2=left", 8, &r)
          && pad_style_for(&r, 2, "Joy-Con Virtual Gamepad 1") == DM_PAD_STYLE_DUAL && pad_style_for(&r, 0, "Joy-Con Virtual Gamepad 2") == DM_PAD_STYLE_LEFT
          && pad_style_for(&r, 0, "Other") == DM_PAD_STYLE_AUTO, "a device name, on whichever player it is");
    CHECK(pad_style_rules_parse("pro,1=dual,Pad=right", 8, &r) && pad_style_for(&r, 0, "Pad") == DM_PAD_STYLE_RIGHT && pad_style_for(&r, 0, "Other") == DM_PAD_STYLE_DUAL
          && pad_style_for(&r, 1, "Other") == DM_PAD_STYLE_PRO, "device beats player beats every controller");
    CHECK(pad_style_rules_parse("2nd pad=left", 8, &r) && pad_style_for(&r, 1, "2nd pad") == DM_PAD_STYLE_LEFT && pad_style_for(&r, 1, NULL) == DM_PAD_STYLE_AUTO,
          "a name that starts with a digit is a name");
    CHECK(pad_style_rules_parse("Pad=2=dual", 8, &r) && pad_style_for(&r, 0, "Pad=2") == DM_PAD_STYLE_DUAL, "a name holding '=': split at the last one");
    CHECK(!strcmp(pad_style_kind_name(DM_PAD_STYLE_DUAL), "dual") && !strcmp(pad_style_kind_name(DM_PAD_STYLE_AUTO), "auto"), "style names for the log");
    char text[PAD_STYLE_RULES * 32];
    pad_style_rules_parse("pro,1=dual,My Pad=right", 8, &r); pad_style_rules_describe(&r, text, sizeof text);
    CHECK(!strcmp(text, "every controller pro, player 1 dual, a named device right"), "the log's text: each rule's style, without the device's name");
    pad_style_rules_parse("a=right,b=right,c=right,d=right,e=right,f=right,g=right,h=right", 8, &r); pad_style_rules_describe(&r, text, sizeof text);
    CHECK(strlen(text) == 8 * strlen("a named device right") + 7 * strlen(", "), "the log's text: every rule fits");
    pad_style_rules_describe(&r, text, 10);
    CHECK(strlen(text) == 9, "the log's text: cut to a short buffer");
    pad_style_rules_parse("My Pad=sideways", 8, &r); pad_style_rules_describe(&r, text, sizeof text);
    CHECK(!*text, "the log's text: a rejected value leaves nothing");
    pad_style_rules_parse("dual", 8, &r);
    CHECK(!pad_style_rules_parse("sideways", 8, &r) && r.n == 0, "an unknown style: rejected, no rules");
    CHECK(!pad_style_rules_parse("9=dual", 8, &r) && !pad_style_rules_parse("0=dual", 8, &r), "a player out of range");
    CHECK(!pad_style_rules_parse("=dual", 8, &r) && !pad_style_rules_parse("Pad=", 8, &r) && !pad_style_rules_parse("dual,", 8, &r), "an empty part");
    CHECK(!pad_style_rules_parse("dual,dual,dual,dual,dual,dual,dual,dual,dual", 8, &r), "more rules than fit");
    printf("t_pad_style_rules: %d/%d passed\n", g_checks - g_failed, g_checks);
    return g_failed != 0;
}
