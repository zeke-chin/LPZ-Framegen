// SPDX-License-Identifier: GPL-3.0-or-later
// Host checks and draw lists for menu_preview.py. Run only in its temporary directory.
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include "state.h"

static FILE *local_open(const char *path, const char *mode) {
  if (!strcmp(path, "/data/lpz/config.txt")) return fopen("config.txt", mode);
  if (!strcmp(path, "/data/lpz/config.txt.tmp")) return fopen("config.txt.tmp", mode);
  return NULL;
}
#define LPZ_G6
#define LPZ_VERSION "2.0.0"
#define kernel_proc_copyin(...) abort()
#define fopen local_open
#define rename(a,b) rename("config.txt.tmp", "config.txt")
#include "menu_logic.h"
#undef fopen
#undef rename
static void notify(const char *s) { abort(); }
static float tune_num(const char *key, float v) { return v; }
static int sy_out4k(void) { return 1; }
static const char *opt_eff_why(int id) { return NULL; }

static int failures, max_words, views;
static void check(const char *s, float width, int limit) {
  if (width > limit) {
    fprintf(stderr, "width %.1f > %d: %s\n", width, limit, s);
    failures++;
  }
}
static void value_check(const char *s) {
  if (!s || !*s || !strcmp(s, "i") || !strcmp(s, ">")) return;
  s = menu_tr(s);
  int f = v_tabw(MGF_S24, s) > 196 ? MGF_S16 : MGF_S24;
  check(s, v_tabw(f, s), 196);
}
static void coverage(void) {
  size_t text_bytes = 0;
  for (int f = 0; f < MG_NFONT; ++f) {
    const struct mg_font *font = &MG_FONTS[f];
    for (int i = 0; i < font->ncp; ++i) {
      const struct mg_glyph *g = &font->g[i];
      assert(!i || font->cp[i-1] < font->cp[i]);
      assert(g->ax + g->w <= MG_AW && g->ay + g->h <= MG_AH);
      assert(mg_lookup(f, font->cp[i]) == g);
    }
  }
  for (size_t i = 0; i < sizeof menu_strings / sizeof *menu_strings; i++) {
    const char *s = menu_strings[i].zh;
    text_bytes += strlen(menu_strings[i].en) + strlen(s) + 2;
    assert(!strcmp(menu_tr(menu_strings[i].en), s));
    check(s, v_tw(MGF_R21, s), 500);
    for (const char *p = s; *p;) {
      uint32_t c = mg_utf8(&p);
      assert(mg_find(MGF_R21, c));
    }
  }
  assert(text_bytes <= MG_TEXT_BYTES);
  printf("strings %d, atlas %zu, metrics %d, dictionary %zu, literals %zu bytes\n",
         MG_STRINGS, sizeof MG_ATLAS, MG_TABLE_BYTES, sizeof menu_strings, text_bytes);
  for (int k = 0; k < NCOMBOS; k++) value_check(combo_pretty(k));
  for (int k = 0; k < NBTK; k++)
    for (int j = 0; j < BTK[k].n; j++) value_check(BTK[k].nm[j]);
  for (int k = 0; k < NPRE; k++) value_check(PRESET_NM[k]);
  for (int k = 0; k < NPRESET; k++) value_check(PRESETS[k].name);
  value_check("Recommended (HDR)");
  for (int k = 0; k < CODE_NL; k++) value_check(code_str(g_cbuf, k));
  const char *messages[] = {"Sent! Your ID: ------", "Ready: MihawkGen + Guard",
                            "Not at 1080p: MihawkGen + Guard", "Lossless at 1440p: make a new lossless.pack"};
  for (int i = 0; i < BN(messages); ++i) {
    const char *msg = menu_message(messages[i]);
    assert(strcmp(msg, messages[i]));
    check(msg, md_text_w(&F_DESC, msg), MT_PW-2*MT_PAD);
  }
}
static void layout(void) {
  for (int id = 0; id < B_NIDS; ++id) {
    const char *t, *lines[4];
    big_help(id, &t, lines);
    if (t) {
      if (strcmp(t, "XRS Sync") && strcmp(t, "HDR")) assert(strcmp(t, menu_tr(t)));
      check(t, v_tw(MGF_S24, menu_tr(t)), 500);
    }
    for (int j = 0; j < 4; ++j) if (lines[j]) {
      const char *s = menu_tr(lines[j]);
      assert(strcmp(s, lines[j]));
      if (*s == '~' || *s == '!') ++s;
      check(s, v_tw(MGF_R21, s), 500);
    }
  }
  for (g_btab = 0; g_btab < NBTAB; ++g_btab) {
    int n;
    const struct brow *rows = big_rows(&n);
    for (int i = 0; i < n; ++i) {
      const char *label = menu_tr(rows[i].label), *val, *ex;
      int dim;
      if (rows[i].id != B_SYNC && rows[i].id != B_HDR) assert(strcmp(label, rows[i].label));
      big_value(rows[i].id, &val, &ex, &dim);
      if (rows[i].kind == V13_SEC) {
        check(label, v_tw(MGF_S16, label), 1000);
        continue;
      }
      value_check(val);
      check(label, v_tw(MGF_S24, label) + (ex ? v_tw(MGF_R19, menu_tr(ex)) : 0), 730);
      g_bfocus = i;
      big_build();
      static uint32_t list[16384];
      int words = mg_finish(list, 16384);
      assert(words > 0 && g_mgn < MG_MAXCMD);
      if (words > max_words) max_words = words;
      ++views;
    }
  }
}
static void config_test(void) {
  settings_load();
  assert(!menu_en);
  FILE *fp = fopen("config.txt", "w");
  assert(fp);
  fputs("lang=en\r\n", fp);
  fclose(fp);
  settings_load();
  assert(menu_en);
  settings_save();
  menu_en = 0;
  settings_load();
  assert(menu_en);
  fp = fopen("config.txt", "w");
  assert(fp);
  fputs("lang=english\n", fp);
  fclose(fp);
  settings_load();
  assert(!menu_en);
  settings_save();
  menu_en = 1;
  settings_load();
  assert(!menu_en);
}
static void dump(const char *name, const char *kind, const void *data, size_t bytes) {
  char path[80];
  snprintf(path, sizeof path, "%s-%s.%s", menu_en ? "en" : "zh", name, kind);
  FILE *fp = fopen(path, "wb");
  assert(fp && fwrite(data, 1, bytes, fp) == bytes);
  fclose(fp);
}
static void capture(const char *name, int tab, int id) {
  g_btab = tab;
  int n;
  const struct brow *rows = big_rows(&n);
  for (g_bfocus = 0; g_bfocus < n && rows[g_bfocus].id != id; ++g_bfocus) {}
  assert(g_bfocus < n);
  big_build();
  dump(name, "cmd", g_mg, g_mgn * sizeof *g_mg);
}
static void compact(void) {
  static uint32_t buf[MD_OW*MD_OH_MAX];
  for (g_tab = 0; g_tab <= 1; ++g_tab) {
    for (g_focus = 1; g_focus <= tab_count(); ++g_focus) {
      tab_sync();
      ui_build();
      struct mt_view v;
      menu_view_tabs(&v);
      if (!menu_en) {
        check(v.help1, md_text_w(&F_DESC, v.help1), MT_PW-2*MT_PAD);
        check(v.help2, md_text_w(&F_DESC, v.help2), MT_PW-2*MT_PAD);
        for (int i = 0; i < v.n; ++i) {
          const struct mt_row *r = &v.r[i];
          check(r->label, md_text_w(&F_LABEL, r->label) +
                (r->value ? md_text_w(&F_VALUE, r->value) : 100), MT_PW-2*MT_PAD-90);
        }
      }
      if (g_focus == 1) {
        int h = mt_render(buf, MD_OW, MD_OH_MAX, &v);
        dump(g_tab ? "settings" : "short", "rgba", buf, MD_OW*h*4);
      }
    }
  }
}
int main(void) {
  config_test();
  settings_load();  // start previews from saved defaults, after config migration
  g_big_ok = g_bmid_ok = g6_enabled = 1;
  g_bmid_ms = 6.3f;
  g_set.c_menu = 7;
  g_ovmode = 2;
  for (int en = 0; en <= 1; ++en) {
    menu_en = en;
    dump("font", "raw", MG_ATLAS, sizeof MG_ATLAS);
    capture("frame", 0, B_ENG);
    capture("advanced", 1, B_T_B2);
    capture("patches", 2, B_VIG);
    capture("load", 3, B_BVH);
    capture("interface", 4, B_G6);
    capture("share", 5, B_SHARE);
    g_ced = 1;
    memset(g_cbuf, (int)(strchr(CODE_AB, 'W')-CODE_AB), sizeof g_cbuf);
    capture("code", 5, B_USE);
    g_ced = 0;
    g_bconfirm = 1;
    capture("reset", 0, B_PRESET);
    g_bconfirm = 2;
    g_eng_pend = 7;
    capture("switch", 0, B_ENG);
    g_eng_pend = -1;
    g_bconfirm = 0;
    compact();
  }
  menu_en = 0;
  coverage();
  for (int k = 0; k < 12; ++k) {
    g_set.modo = (int[]){8, 6, 7}[k % 3];
    g_set.fg = k != 11;
    g_set.blur = k & 1;
    g_ovmode = k % 4;
    g_ovpos = k % 3;
    g_set.res = k % NRES;
    g_ced = k & 1;
    g_bconfirm = k % 3;
    layout();
  }
  printf("%d focused views, peak list %d/16384 words, %d failures\n", views, max_words, failures);
  return failures != 0;
}
