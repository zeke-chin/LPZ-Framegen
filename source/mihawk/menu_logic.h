/* Copyright (C) 2026 LPZ — SPDX-License-Identifier: GPL-3.0-or-later */
/* Menoli - frame generation settings menu (logic in the injector; drawing in the menu shaders).
 * The injector reads the pad (hook on the game's scePadReadState), handles the 3-button combos,
 * builds the menu text in mh_state.ui and saves the choices to /data/lpz/config.txt.
 * Included from main.c (uses kernel_proc_copyin/out, MH_STATE_ADDR and struct mh_state). */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "menu_zh.h"

/* scePadReadState buttons */
#define BT_UP 0x10u
#define BT_RIGHT 0x20u
#define BT_DOWN 0x40u
#define BT_LEFT 0x80u
#define BT_L1 0x400u
#define BT_R1 0x800u
#define BT_TRI 0x1000u
#define BT_CIRCLE 0x2000u
#define BT_CROSS 0x4000u
#define BT_SQUARE 0x8000u
#define BT_OPTIONS 0x8u
#define BT_L3 0x2u
#define BT_R3 0x4u
#define BT_TOUCH 0x100000u

static void big_cfg_line(const char *l); static void big_cfg_save(FILE *c);   /* big menu (menu_big.h) */
struct combo { uint32_t mask; const char *name; };
static const struct combo COMBOS[] = {
  {BT_L1 | BT_R1 | BT_RIGHT, "L1+R1+Right"},
  {BT_L1 | BT_R1 | BT_LEFT, "L1+R1+Left"},
  {BT_L1 | BT_R1 | BT_UP, "L1+R1+Up"},
  {BT_L1 | BT_R1 | BT_DOWN, "L1+R1+Down"},
  {BT_L1 | BT_R1 | BT_SQUARE, "L1+R1+Square"},
  {BT_L1 | BT_R1 | BT_TOUCH, "L1+R1+Touchpad"},
  {BT_L1 | BT_R1 | BT_OPTIONS, "L1+R1+Options"},
  {BT_L3 | BT_R3 | BT_RIGHT, "L3+R3+Right"},   /* no L1+R1 here: avoids clashing with cheat shortcuts that use L1+R1 */
  {BT_L3 | BT_R3 | BT_LEFT, "L3+R3+Left"},
};
#define NCOMBOS ((int)(sizeof COMBOS / sizeof COMBOS[0]))

static const char *SHARP_NAME[] = {"Off", "1 (soft)", "2", "3", "4 (default)", "5", "6 (strong)"};
static const float SHARP_VAL[] = {-1.0f, 2.0f, 1.5f, 1.1f, 0.7f, 0.45f, 0.2f};   /* RCAS: scale = 2^-value */
#define NSHARP 7
static const int RES_VAL[] = {50, 55, 60, 65, 67};
#define NRES 5

struct settings {
  int fg, modo, res, sharp, fila, fps, c_menu, c_fg, fluxo, preset, gfx, fx, blur; /* res, sharp, c_menu, c_fg, fluxo: indices; gfx: 0 Performance, 1 Native; fx: Guard switches (1 subtitles, 2 border, 4 text, 16 car zone unchecked, 32 everything unchecked); blur: XRS motion blur 0 Off, 1 On (tune blur2) */
};
static struct settings g_set = {1, 8, 1, 4, 2, 0, 0, 1, 0, 1, 0, 49, 0};   /* (RC21c) XRS Smoothing Off by default */   /* (RC18) Recommended: 55%, sharpness 4, XRS Smoothing On */   /* (RC13) 55%, XRS Smoothing (blur2) off = the approved XRS */   /* defaults: (RC9) XRS Sync, Recommended preset, queue 2, no on-screen FPS, motion blur on */
static const int FLUXO_PCT[] = {50, 65, 75};
static const char *const MODO_CFG[] = {"mihawk", "lossless", "qualidade", "vetores", "captura", "hibrido", "guard", "mihawkguard", "baixalat", "warp", "fsr3", "fsr3h", "fsr3p", "fsr3o"};
static const char *const MODO_NAME[] = {"MihawkGen (no Guard)", "Lossless", "Lossless Quality", "Game vectors", "Capture (test)", "Lossless + vectors", "Lossless + Guard", "MihawkGen + Guard", "XRS", "Camera Warp (test)", "FSR 3 + Guard (test)", "FSR 3 + Guard HUD (test)", "FSR 3 + Guard safe (test)", "FSR 3 optical flow (test)"};
/* order in the menu (Quality and Capture only through the config) */
static const int MODO_CICLO[] = {6, 7, 1, 0};
#define NCICLO 4
#define NMODO 4   /* the 5th (capture) only through the config */
#define NFLUXO 3
/* Presets: what most people need to choose. Changing an advanced setting turns it into "Custom". */
struct preset { const char *name, *d1, *d2; int fx, blur; };
/* A preset only selects the image fixes (Guard switches, fx) and the motion blur; the generator is chosen separately. */
static const struct preset PRESETS[] = {
  {"Balanced",    "Best image: all image fixes.",          "Heavier. Needs SDR.",             23, 0},   /* no motion blur */
  {"Recommended", "Lightest: character + subtitle fix.",      "What most players should use.",   49, 0},
  {"Custom",      "Your own mix, set in More settings:",   "image fixes and sharpness.", -1, 0},
};
#define NPRESET 3
#define PRESET_CUSTOM 2
#define PRESET_PADRAO 1   /* Recommended (was "Performance") */
#ifdef NO_LSFG
static int g_has_lsfg = 0;   /* distribution build: Lossless only with the player's own pack (/data/lpz/lossless.pack) */
#else
static int g_has_lsfg = 1;   /* Lossless available */
#endif
static void preset_apply(int i) { if (i != PRESET_CUSTOM) g_set.fx = PRESETS[i].fx; g_set.preset = i; }   /* motion blur is not part of these presets (it is the XRS one) */
/* Whether Lossless can be selected. */
static char g_pack_msg[96] = "built in";   /* result of loading the pack (goes to the log) */
static int lossless_ready(void) { return g_has_lsfg; }
static int preset_guess(void) {   /* old config without a preset: find the one that matches */
  for (int i = 0; i < PRESET_CUSTOM; i++) if (PRESETS[i].fx == g_set.fx) return i;
  return PRESET_CUSTOM;
}
static int g_res_dyn = 0;   /* (RC21e) off by default, in every preset */   /* (RC9) Dynamic resolution (config res_dyn, default off): your resolution <-> 50% when the game is late (main.c res_auto_tick), no test file */
static int g_res_boot = 2, g_gfx_boot;                             /* resolution the game started with */
static int g_vg_stage = 2;   /* game vectors: 1 = measure/project/fill only (generated = copy of current), 2 = full */
static int g_vg_hold = 0;    /* game vectors: frame generation held until the final textures are found */
static int g_ib = 0; /* list through INDIRECT_BUFFER (lista_ib); off by default */
static int g_hdr_opt = 1, g_hdr_boot = 1;   /* "hdr=1": frame generation also with the game in HDR (boot3 reads it at game start) */
static int g_bvh = 1, g_bvh_boot = 1, g_lod = 70, g_lod_boot = 70;   /* (RC21c) Game load tab: gfx_bvh (default On), lod_scale % (100 = the game; (RC21f) default 70) */
static int g_refl = 1, g_refl_boot = 1, g_rtsh = 1, g_rtsh_boot = 1;   /* (RC21f) gfx_refl, gfx_rtsh */
static int g_cfg21, g_bvh_seen, g_lod_seen, g_refl_seen, g_rtsh_seen, g_mig21; static void cfg21_migrate(void); static void settings_save(void);   /* (RC21f) menu_big.h */
static int g_vig_boot = 1;   /* value in effect when the game started (boot3 applies it at start) */
static int g_hdr_guard = 1, g_no_vig = 1, g_weather = 1, g_weather_boot = 1, g_network = 1; /* g_weather: built-in weather fix; g_network: 0 = no web page and no report */
static int g_hdr_guard_dummy_0004;
static int g_hdr_now = 0;                   /* the game is in HDR this session (set by the injector) */
/* In HDR the game provides the same vectors/depth as in SDR (2304x1296). The file
 * /data/lpz/hdr_sem_vetores (read live) selects the fallback: Performance only, Guard without vectors, no blur. */
static int g_hdr_novec = 0;
#define HDR_LIM (g_hdr_now && g_hdr_novec)
static int g_modo_saved = 0, g_fluxo_saved = 0;        /* saved mode/flow: only after 10 s running without problems */
/* Native 1440p (by thegl0w): boot3 reads these keys at game start; the injector keeps them in the file,
 * follows the scale and shows the "Native 1440p" item. saida=1440 enables the 2560x1440 swapchain;
 * nativo also swaps the video mode table; res_1440: scene scale at 1440p. -1 = not in the file. */
static int g_tv_res;   /* Auto: the TV resolution boot3 found (/data/lpz/tv_res.txt), for display only */
#ifdef LPZ_XRS1080
static int g_xrs1080 = -1;   /* (RC25) test build only: config.txt xrs_1080, kept when the menu rewrites the file; not in the menu */
#endif
static int g_saida = 0, g_saida_boot = -1,   /* no key = 4K */
       g_nativo = -1, g_res1440 = -1, g_res1080 = -1, g_saida_cb = -1, g_ui1440 = -1;   /* saida=1080, res_1080 */
static int g_out_res;   /* 1440 or 1080: output smaller than 4K this session (0 = 4K) */
static int g_native;       /* native 1440p found active this session (mode table at 2560x1440) */
static int g_rb_hold;      /* 1440p: tables/lists being rebuilt, or the rebuild failed: frame generation paused until one completes */
/* The TAA2U scale applies to the size of the game's display buffers. In HDR the buffers are always 4K,
 * so HDR does not use native output (see apply_saida); in native (SDR only) the scale is relative to the output. */
static int res_native_of(int pct) { int p = pct * 3 / 2; return p > 100 ? 100 : p; }   /* same render size as pct% of 4K */
/* scale boot3 used: native = res_1440 from the config, else the start-up render resolution x 1.5; non-native = 67 */
__attribute__((unused)) static int res1440n_pct(void) { return g_res1440 >= 50 && g_res1440 <= 100 ? g_res1440 : res_native_of(RES_VAL[g_res_boot]); }
/* same rule as boot3: res_1080 from the config (50..100), else render resolution x 2 up to 100% */
__attribute__((unused)) static int res1080n_pct(void) { int p = RES_VAL[g_res_boot] * 2; return g_res1080 >= 50 && g_res1080 <= 100 ? g_res1080 : p > 100 ? 100 : p; }
/* Motion blur = the XRS blur (tune blur2, EXT 96/97, live): only with XRS. NULL = available; otherwise the short reason. */
static const char *blur_off_why(void) { return g_set.modo == 8 ? 0 : "XRS only"; }
static void blur_apply(void);   /* menu_big.h: writes blur2/blur2m to tune.txt (live, no list rebuild) */
__attribute__((unused)) static int res1440_pct(void) { return g_res1440 >= 50 && g_res1440 < 67 ? g_res1440 : 67; }

#define CFG_PATH "/data/lpz/config.txt"

static int cfg_int(const char *l, const char *key, int *out) {
  size_t n = strlen(key);
  if (strncmp(l, key, n) || l[n] != '=') return 0;
  *out = atoi(l + n + 1); return 1;
}
static int g_cfg13, g_cfg18; static void cfg13_migrate(void);   /* (RC13) menu_big.h */
static void settings_load(void) {
  menu_en = 0;
  { FILE *t = fopen("/data/lpz/tv_res.txt", "r"); if (t) { if (fscanf(t, "%d", &g_tv_res) != 1) g_tv_res = 0; fclose(t); } }   /* Auto */
  FILE *c = fopen(CFG_PATH, "r"); int have_preset = 0, have_file = c != 0; g_cfg21 = g_bvh_seen = g_lod_seen = g_refl_seen = g_rtsh_seen = 0;
  if (c) {
    char l[128]; int v;
    while (fgets(l, sizeof l, c)) {
      if (cfg_int(l, "frame_gen", &v)) g_set.fg = v != 0;
      if (!strncmp(l, "modo=", 5)) g_set.modo = !strncmp(l + 5, "fsr3h", 5) ? 11 : !strncmp(l + 5, "fsr3p", 5) ? 12 : !strncmp(l + 5, "fsr3o", 5) ? 13 : !strncmp(l + 5, "fsr3", 4) ? 10 : !strncmp(l + 5, "warp", 4) ? 9 : !strncmp(l + 5, "baixalat", 8) ? 8 : !strncmp(l + 5, "mihawkguard", 11) ? 7 : !strncmp(l + 5, "guard", 5) ? 6 : !strncmp(l + 5, "hibrido", 7) ? 5 : !strncmp(l + 5, "captura", 7) ? 4 : !strncmp(l + 5, "vetores", 7) ? 3 : !strncmp(l + 5, "qualidade", 9) ? 2 : !strncmp(l + 5, "lossless", 8) ? 1 : 0;
      if (cfg_int(l, "fluxo", &v) && v >= 0 && v < NFLUXO) g_set.fluxo = v;
      if (cfg_int(l, "res_dyn", &v)) g_res_dyn = v != 0;
      if (cfg_int(l, "res_pct", &v)) { if (v < 50 || v > 67) v = 55;   /* (RC23) same rule as boot3 read_res_pct */ if (v > 60 && v < 67) v = 60;   /* (RC9) 67% is selectable again (menu warning "Heavy"); 65 -> 60 */ int best = 0; for (int i = 0; i < NRES; i++) if (abs(RES_VAL[i] - v) < abs(RES_VAL[best] - v)) best = i; g_set.res = best; }
      if (cfg_int(l, "lista_ib", &v)) g_ib = v != 0;
      if (cfg_int(l, "hdr_mode", &v)) g_hdr_opt = 1;   /* hdr_mode=0 from old configs is ignored */
      if (cfg_int(l, "hdr_guard", &v)) g_hdr_guard = v != 0;
      if (cfg_int(l, "no_vignette", &v)) g_no_vig = v != 0;
      if (cfg_int(l, "network", &v)) g_network = v != 0;   /* idea from danidomi */
      if (cfg_int(l, "weather_fix", &v)) g_weather = v != 0;   /* 0 = built-in weather fix off (danidomi) */
      if (cfg_int(l, "gfx_leve", &v)) g_set.gfx = v == 0;   /* gfx: 1 = game defaults, 0 = lighter shadows/volumetrics */
      if (cfg_int(l, "vg_etapa", &v)) g_vg_stage = v;
      if (cfg_int(l, "nitidez", &v) && v >= 0 && v < NSHARP) g_set.sharp = v;
      if (cfg_int(l, "fila_max", &v)) g_set.fila = v >= 3 ? 3 : v > 0 ? 2 : 0;
      if (cfg_int(l, "fps_na_tela", &v)) g_set.fps = v != 0;
      if (cfg_int(l, "atalho_menu", &v) && v >= 0 && v < NCOMBOS) g_set.c_menu = v;
      if (cfg_int(l, "atalho_fg", &v) && v >= 0 && v < NCOMBOS) g_set.c_fg = v;
      if (cfg_int(l, "guard_fx", &v) && v >= 0 && v < 64) g_set.fx = v;
      if (cfg_int(l, "mblur_xrs", &v)) g_set.blur = v != 0;   /* the old "motion_blur" key (unused Lossless blur, saved as 0 by everyone) is ignored */
      if (cfg_int(l, "preset_v3", &v) && v >= 0 && v < NPRESET) { g_set.preset = v; have_preset = 1; }   /* the old "preset" key used different numbering and is ignored */
      if (cfg_int(l, "saida", &v)) g_saida = v == 1440 || v == 1080 || v == -1 ? v : 0;   /* -1 = Auto; no key = 4K */
      if (cfg_int(l, "res_1080", &v)) g_res1080 = v;
#ifdef LPZ_XRS1080
      if (cfg_int(l, "xrs_1080", &v)) g_xrs1080 = v == 1;
#endif
      if (cfg_int(l, "nativo", &v)) g_nativo = v != 0;
      if (cfg_int(l, "res_1440", &v)) g_res1440 = v;
      if (cfg_int(l, "saida_cb", &v)) g_saida_cb = v != 0;
      if (cfg_int(l, "ui_1440", &v)) g_ui1440 = v != 0;
      if (!strncmp(l, "lang=", 5)) {
        const char *lang = l + 5;
        menu_en = !strncmp(lang, "en", 2) && lang[2 + strspn(lang + 2, " \t\r\n")] == 0;
      }
      big_cfg_line(l);
    }
    fclose(c);
  }
  if (!g_cfg18) { g_set.blur = 0; g_set.res = 1; g_res_dyn = 0; g_set.sharp = 4; cfg13_migrate(); }   /* (RC18) every "at 60" option On once: mapa60, icones and lixo_marca in cfg13_migrate */   /* (RC18) once: an older saved config (cfg_rc13 or none) moves to the new Recommended; FOV, engine, overlay and menu keys stay */
  int lod0 = g_lod_seen ? g_lod : 100, rf0 = g_refl_seen && g_refl, rs0 = g_rtsh_seen && g_rtsh, had = g_cfg21; g_mig21 = 0; if (have_file && !g_cfg21) cfg21_migrate();
  if (g_set.modo == 0) g_set.modo = 7;   /* "MihawkGen without Guard" is no longer offered: fall back to the default */
  if (!g_has_lsfg && g_set.modo != 0 && g_set.modo != 7 && g_set.modo != 8 && g_set.modo != 9 && g_set.modo < 10) g_set.modo = 7;   /* no Lossless: MihawkGen + Guard */
#ifdef NO_LSFG
  if (g_set.modo != 0 && g_set.modo != 7 && g_set.modo != 8 && g_set.modo != 9 && g_set.modo < 10 && !(g_set.modo == 6 && g_has_lsfg)) g_set.modo = 7;
#endif
  if (!have_preset) g_set.preset = preset_guess();
  if (g_set.preset != PRESET_CUSTOM) preset_apply(g_set.preset);
  g_bvh_boot = g_bvh; g_lod_boot = g_lod; g_weather_boot = g_weather; g_vig_boot = g_no_vig; g_hdr_boot = g_hdr_opt; g_res_boot = g_set.res; g_gfx_boot = g_set.gfx; g_modo_saved = g_set.modo; g_fluxo_saved = g_set.fluxo; g_saida_boot = g_saida;
  g_refl_boot = g_refl; g_rtsh_boot = g_rtsh; if (have_file && !had) { g_lod_boot = lod0; g_refl_boot = rf0; g_rtsh_boot = rs0; }   /* the game started with the old value */
  if (g_set.c_fg == g_set.c_menu) g_set.c_fg = (g_set.c_menu + 1) % NCOMBOS;
  if (g_mig21) settings_save();   /* boot3 reads the file at the next game start */
}
static void settings_save(void) {
  /* Write to a .tmp, force it to disk and then rename (atomic), so a crash cannot leave a half-written config. */
  FILE *c = fopen(CFG_PATH ".tmp", "w");
  if (c) {
    fprintf(c, "frame_gen=%d\npreset_v3=%d\nguard_fx=%d\nmblur_xrs=%d\nmodo=%s\nres_pct=%d\ngfx_leve=%d\nnitidez=%d\nfila_max=%d\nfps_na_tela=%d\natalho_menu=%d\natalho_fg=%d\nfluxo=%d\nlista_ib=%d\nvg_etapa=%d\nhdr_mode=%d\nhdr_guard=%d\nno_vignette=%d\nweather_fix=%d\nnetwork=%d\n",
            g_set.fg, g_set.preset, g_set.fx, g_set.blur, MODO_CFG[g_modo_saved], RES_VAL[g_set.res], !g_set.gfx, g_set.sharp, g_set.fila, g_set.fps, g_set.c_menu, g_set.c_fg, g_fluxo_saved, g_ib, g_vg_stage, g_hdr_opt, g_hdr_guard, g_no_vig, g_weather, g_network);
    /* the file is rewritten in full, so the 1440p keys are written back as they were */
    fprintf(c, "res_dyn=%d\n", g_res_dyn);   /* (RC9) */
    fprintf(c, "saida=%d\n", g_saida);   /* -1 Auto, 0 4K, 1440, 1080 */
    if (g_nativo >= 0) fprintf(c, "nativo=%d\n", g_nativo);
    if (g_res1440 >= 0) fprintf(c, "res_1440=%d\n", g_res1440);
    if (g_res1080 >= 0) fprintf(c, "res_1080=%d\n", g_res1080);
#ifdef LPZ_XRS1080
    if (g_xrs1080 >= 0) fprintf(c, "xrs_1080=%d\n", g_xrs1080);
#endif
    if (g_saida_cb >= 0) fprintf(c, "saida_cb=%d\n", g_saida_cb);
    if (g_ui1440 >= 0) fprintf(c, "ui_1440=%d\n", g_ui1440);
    fprintf(c, "lang=%s\n", menu_en ? "en" : "zh");
    big_cfg_save(c);
    fflush(c); fsync(fileno(c)); fclose(c);
    rename(CFG_PATH ".tmp", CFG_PATH);
  }
}

/* menu text (UTF-8 in the source, Latin-1 on screen) */
static uint8_t g_ui[MH_UI_BYTES];
static void ui_line(int row, int style, const char *utf8) {
  uint8_t *t = g_ui + 64 + row * MH_UI_COLS; int c = 0;
  memset(t, ' ', MH_UI_COLS);
  for (const uint8_t *s = (const uint8_t *)utf8; *s && c < MH_UI_COLS; s++) {
    uint32_t ch = *s;
    if ((ch & 0xe0) == 0xc0 && s[1]) { ch = ((ch & 0x1f) << 6) | (s[1] & 0x3f); s++; }
    else if (ch >= 0x80) continue;
    t[c++] = ch < 256 ? (uint8_t)ch : '?';
  }
  g_ui[64 + MH_UI_ROWS * MH_UI_COLS + row] = (uint8_t)style;
}
/* item: label on the left, value on the right; the selected one gets < value > arrows */
static void ui_item(int row, int sel, const char *label, const char *value) {
  char l[128]; int n = snprintf(l, sizeof l, "   %s", label);
  int vis = 0; for (const char *p = l; *p; p++) if ((*p & 0xc0) != 0x80) vis++;
  int vv = 0; for (const char *p = value; *p; p++) if ((*p & 0xc0) != 0x80) vv++;
  int col = MH_UI_COLS - 3 - vv - (sel ? 4 : 2);
  while (vis < col && n < (int)sizeof l - 1) { l[n++] = ' '; vis++; }
  snprintf(l + n, sizeof l - n, sel ? "< %s >" : "  %s", value);
  ui_line(row, sel ? 2 : 0, l);
}
static void ui_action(int row, int sel, const char *label) {
  char l[96]; snprintf(l, sizeof l, "   %s", label); ui_line(row, sel ? 2 : 0, l);
}

/* Two pages: 0 = main, 1 = more settings. Each item has 2 lines of help in the footer (rows 12 and 13). */
enum { IT_FG, IT_GEN, IT_PRESET, IT_ADV, IT_CLOSE, IT_BIG, IT_OVL, NMAIN };
/* More settings: what Custom uses first, then the rest */
enum { AV_FIX, AV_BLUR, AV_SHARP, AV_RES, AV_NAT, AV_FILA, AV_FPS, AV_GFX, AV_VIG, AV_WEATHER, AV_HDR, AV_CMENU, AV_REPORT, AV_BACK, AV_BIG, NADV }; /* AV_NAT: Native 1440p; AV_BIG: "Full menu" */
static const char *gen_name(void) { return g_set.modo == 8 ? "XRS" : g_set.modo == 7 ? "MihawkGen" : g_set.modo == 6 ? "Lossless" : MODO_NAME[g_set.modo]; }   /* engines: XRS, MihawkGen, Lossless */
/* in the menu: 50% and 60% only */
#define FX_PERF 49u   /* subtitles + zone + everything unchecked */
#define FX_FULL 23u   /* Image fixes "Full" = those of Balanced */
#ifdef LPZ_HAS_LSG
static uint32_t lsg_bit(void);   /* (RC10, mihawk main.c) bit 4096: Lossless + Guard HUD zones from the real frame (lsg_hud) */
#else
static inline uint32_t lsg_bit(void) { return 0; }   /* other users of this header (auto/) */
#endif
/* (RC13) combo_guard 2: inside the combo the Guard runs only on the character blocks (bit 16384, LEVE 32), nothing else of the Guard */
static int g_cbg2_on;   /* set by main.c every tick: the combo is on screen with combo_guard 2 */
#define CB_FXW(x) (g_cbg2_on ? (((x) & 0xC0000000u) | (g_cbg2_on == 3 ? 0xC000u : 0x4000u) | 32u) : (x))
#define FXWORD() CB_FXW(((g_hdr_now && (g_hdr_novec || !g_hdr_guard) ? (g_hdr_guard ? (0x40000000u | FX_PERF) : 0x80000000u) : ((uint32_t)g_set.fx)) | lsg_bit())) /* HDR fallback: Recommended only, no vectors, no blur; hdr_guard=0: plain generator. Bits 8-9 (motion blur) always 0 */
static int g_menu_open, g_sel, g_page;
static int g_big_ok, g_big, g_big_ui, g_big_req;
static uint64_t g_big_press_ms;
static int g_sync_live;   /* Sync running: menu/counter drawn on N+1 before the mid frame (word 7 bit 2) */
static int g_ovmode, g_ovmode_seen;
static uint32_t g_big_lb, g_ovl_on, g_ovl_x, g_ovl_lb; /* g_ovmode: counter 0 Off 1 FPS 2 Summary 3 Debug. UI word 6: big-menu list base; 7: counter on; 4: corner x; 8: counter list base */
static char g_player_id[12] = "------";   /* fixed ID of this console (shown in the menu and sent with the report) */
static int g_report_req;   /* "Report a problem" requested in the menu (the main loop sends it) */
static int g_ovmenu, g_ov_ready, g_ov_dirty;   /* panel menu (modes with Guard): active / image uploaded / redraw */
static char g_h1[64], g_h2[64]; static int g_hwarn;   /* help for the selected item (2 lines) */
static int item_hidden(int page, int i) { return (!page && i == IT_OVL) || (page && i == AV_BIG) || (!page && i == IT_BIG) || (page && i == AV_BLUR) || (g_ovmenu && (page ? i == AV_BACK : i == IT_CLOSE)) || (page && (i == AV_BLUR || i == AV_FIX) && HDR_LIM) || (page && i == AV_HDR) || (page && i == AV_NAT && !g_ovmenu); } /* hidden items: HDR has no menu option; Native 1440p only exists in the panel; the panel footer already says Close/Back */
static char g_msg[64];
/* Compact menu: each row points at an existing (page, item), so the web page and the config stay the same. Focus 1..n. */
/* With XRS the preset row is hidden (Guard fixes do not apply to it). */
static const uint8_t TAB0[] = {IT_FG, IT_GEN, IT_BIG, IT_ADV};   /* Settings row only without the big menu */
static const uint8_t TAB1[] = {AV_SHARP, AV_FIX, AV_RES, AV_NAT, AV_FILA, AV_FPS, AV_GFX, AV_VIG, AV_WEATHER, AV_CMENU, AV_REPORT};
static int tab0_n(uint8_t *out) { int n = 0; for (int i = 0; i < (int)sizeof TAB0; i++) { if (TAB0[i] == IT_ADV && g_big_ok) continue; if (TAB0[i] == IT_BIG && !g_big_ok) continue; if (out) out[n] = TAB0[i]; n++; } return n; }
static int g_tab, g_focus;
static int tab1_n(uint8_t *out) { int n = 0; for (int i = 0; i < (int)sizeof TAB1; i++) { if ((g_hdr_now || g_set.modo == 8) && TAB1[i] == AV_FIX) continue; if (TAB1[i] == AV_BIG && !g_big_ok) continue; if (out) out[n] = TAB1[i]; n++; } return n; }
#ifdef LPZ_XRS_ONLY   /* single screen of the XRS-only build: on/off and FPS counter */
static const uint8_t XO_PG[2] = {0, 1}, XO_IT[2] = {IT_FG, AV_FPS};
static int tab_count(void) { return 2; }
#else
static int tab_count(void) { return g_tab ? tab1_n(0) : tab0_n(0); }
#endif
static void tab_sync(void) {   /* the help text (g_h1/g_h2) comes from the real item */
#ifdef LPZ_XRS_ONLY
  g_tab = 0; g_page = XO_PG[g_focus - 1]; g_sel = XO_IT[g_focus - 1]; return;
#endif
  uint8_t l[16], l0[8]; tab1_n(l); int n0 = tab0_n(l0);
  if (!g_tab && g_focus > n0) g_focus = n0;   /* the preset is hidden with XRS */
  if (g_tab) { g_page = 1; g_sel = l[g_focus - 1]; } else { g_page = 0; g_sel = l0[g_focus - 1]; }
}

static uint32_t g_card_b0, g_card_b1; static uint32_t g_leve = 0; static int g_map60 = 1; /* HUD card box (x0 | y0 << 16, x1 | y1 << 16), 0 = no card; g_map60: map and menus at 60 (config mapa60) */
static void ui_build(void) {
  memset(g_ui, 0, sizeof g_ui);
  *(uint32_t *)g_ui = g_menu_open ? 1u : 0u;
  ((uint32_t *)g_ui)[3] = (uint32_t)g_hdr_now;   /* HDR: the menu panel is drawn dimmer */
  ((uint32_t *)g_ui)[5] = (uint32_t)g_big_ui;
  ((uint32_t *)g_ui)[6] = g_big_lb; ((uint32_t *)g_ui)[7] = g_ovl_on | 0u | (g_sync_live ? 4u : 0u); ((uint32_t *)g_ui)[4] = g_ovl_x; ((uint32_t *)g_ui)[8] = g_ovl_lb;   /* word 5: big menu 1 open (list ready), 2 closing */
  ((uint32_t *)g_ui)[2] = (g_ov_ready && g_menu_open && !g_big && !g_big_ui) ? 1u : 0u;   /* panel menu: the panel image is already on the GPU */
  ((uint32_t *)g_ui)[1] = g_card_b0; ((uint32_t *)g_ui)[9] = g_card_b1; ((uint32_t *)g_ui)[11] = g_leve | (g_map60 && !g_native ? 0u : 2u);   /* (RC5) native 1080p/1440p: map at 60 forced off (the big map flickered) */ /* word 11: bit 0 = light mode (tune.txt key "leve"), bit 1 = 60 fps map off; words 9/10: card box read by the mid pass */
  ((uint32_t *)g_ui)[12] = FXWORD();   /* Guard switches + motion blur (shaders read word 12) */
  g_ov_dirty = 1;
  char v[64]; const char *h1 = "", *h2 = "";
  ui_line(0, 5, g_page ? "  LPZ FRAMEGEN  >  More settings" : "  LPZ FRAMEGEN");
  ui_line(1, 3, "  60 FPS keeps running behind this menu");
  if (!g_page) {
    const struct preset *pr = &PRESETS[g_set.preset];
    ui_item(3, g_sel == IT_FG, "Frame generation", g_set.fg ? "On" : "Off");
    ui_item(4, g_sel == IT_GEN, "Generator", gen_name());
    ui_item(5, g_sel == IT_PRESET, "Preset", HDR_LIM ? "Recommended (HDR)" : pr->name);
    char d[64];
    snprintf(d, sizeof d, "     %s", pr->d1); ui_line(6, 6, d);
    snprintf(d, sizeof d, "     %s", pr->d2); ui_line(7, 6, d);
    ui_action(9, g_sel == IT_ADV, "More settings  >");
    ui_action(10, g_sel == IT_CLOSE, "Save and close");
    switch (g_sel) {
#ifdef LPZ_XRS_ONLY
    case IT_FG: h1 = "Turns 30 FPS into 60 FPS. 4K output, SDR only.";
#else
    case IT_FG: h1 = "Turns 30 FPS into 60 FPS.";
#endif
    snprintf(v, sizeof v, "Quick on/off: hold %s", COMBOS[g_set.c_fg].name); h2 = v; break;
    case IT_GEN:
      if (g_set.modo == 8) { h1 = "XRS: 60 FPS with no extra input lag."; h2 = "4K output, SDR only. In HDR, MihawkGen runs."; break; }
      h1 = "MihawkGen: built in, works for everyone.";
      h2 = lossless_ready() ? "Lossless: lighter on the console." : "Lossless: needs your Lossless Scaling files."; break;
    case IT_PRESET: if (g_set.modo == 8) { h1 = "Recommended: the tested setup."; h2 = "Changing an option = Custom."; break; }
      h1 = "Recommended: lighter.  Balanced: best image."; h2 = "Custom: your own mix in More settings."; break;
    case IT_ADV: h1 = "Sharpness, resolution, input lag, FPS counter,"; h2 = "game tweaks and shortcuts."; break;
    case IT_CLOSE: h1 = "Saves your settings and closes this menu."; break;
    case IT_BIG: h1 = "Every setting: frame gen, advanced,"; h2 = "image, overlay and codes."; break;
    case IT_OVL: h1 = "Off \xC2\xB7 FPS \xC2\xB7 Summary \xC2\xB7 Debug."; h2 = "Position: Full menu > Interface."; break;
    }
  } else {
    snprintf(v, sizeof v, "%d%%%s", RES_VAL[g_set.res], g_set.res != g_res_boot ? " (restart)" : "");
    ui_item(1, g_sel == AV_FIX, "Image fixes", HDR_LIM ? "Light (HDR)" : g_set.fx == (int)FX_FULL ? "Full" : g_set.fx == (int)FX_PERF ? "Light" : "Custom");
    ui_item(3, g_sel == AV_SHARP, "Sharpness", SHARP_NAME[g_set.sharp]);
    ui_item(4, g_sel == AV_RES, "Render resolution", v);
    ui_item(5, g_sel == AV_FILA, "Input lag", g_set.fila == 3 ? "Smoother" : g_set.fila ? "Lower lag" : "Unlimited");
    ui_item(6, g_sel == AV_FPS, "FPS counter", g_set.fps ? "On" : "Off");
    if (0) ui_item(7, g_sel == AV_HDR, "HDR mode", g_hdr_opt ? (g_hdr_opt != g_hdr_boot ? "Experimental (restart)" : "Experimental") : (g_hdr_opt != g_hdr_boot ? "Off (restart)" : "Off"));
    ui_item(9, g_sel == AV_WEATHER, "Built-in weather fix", g_weather ? (g_weather != g_weather_boot ? "On (restart)" : "On") : (g_weather != g_weather_boot ? "Off (restart)" : "Off"));
    ui_item(8, g_sel == AV_VIG, "Vignette", g_no_vig ? (g_no_vig != g_vig_boot ? "Off (restart)" : "Off") : (g_no_vig != g_vig_boot ? "On (restart)" : "On"));
    ui_item(7, g_sel == AV_GFX, "Lighter graphics", g_set.gfx ? (g_set.gfx != g_gfx_boot ? "Off (restart)" : "Off") : (g_set.gfx != g_gfx_boot ? "On (restart)" : "On"));
    ui_item(10, g_sel == AV_CMENU, "Menu shortcut", COMBOS[g_set.c_menu].name);
    ui_action(11, g_sel == AV_REPORT, "Report a problem");   /* Back: circle button */
    switch (g_sel) {
    case AV_RES: h1 = "Lower = lighter. Needs a game restart.";
      h2 = RES_VAL[g_set.res] >= 67 ? "Heavy: may cause stutter or issues." : "55% is the recommended value."; break;
    case AV_FIX: h1 = "Full: all image fixes (heavier).  Light: character"; h2 = "+ subtitle only.  Changing it switches to Custom."; break;
    case AV_BLUR: h1 = "Blurs things that move fast."; h2 = "XRS only. Your character stays sharp."; break;
    case AV_SHARP: h1 = "Sharpens the image.  4 is the default."; break;
    case AV_FILA: h1 = "Lower lag: faster controls (default)."; h2 = "Smoother: steadier pacing, a bit more lag."; break;
    case AV_FPS: h1 = "Shows the frame rate in the corner."; break;
    case AV_BIG: h1 = "Opens the full LPZ menu with every setting."; h2 = "Pauses the game when it can."; break;
    case AV_WEATHER: h1 = "Rain, storms, fog and seasons (Classic fix)."; h2 = "Off: use VI-Patch's Weather fix. Needs a game restart."; break;
    case AV_VIG: h1 = "The dark screen edges when driving/aiming."; h2 = "Off removes them. Needs a game restart."; break;
    case AV_HDR: h1 = "With PS5 HDR on: 60 FPS, fewer fixes."; h2 = "Turn PS5 HDR off for the best image."; break;
    case AV_CMENU: h1 = "Hold these buttons to open this menu."; h2 = "L3+R3 options avoid L1+R1 (cheat codes)."; break;
    case AV_GFX: h1 = "Lighter shadows and fog: smoother 60 FPS."; h2 = "Turn off if another patch sets graphics."; break;
    case AV_NAT: h1 = "4K is best. 1440p/1080p: beta (map, phone)."; h2 = "Auto: what your PS5 sends. Needs a game restart."; break;
    case AV_REPORT: h1 = "Only if something went wrong: sends the LPZ log."; { static char idl[48]; snprintf(idl, sizeof idl, "Your ID: %s  (tell it to the dev)", g_player_id); h2 = idl; } break;
    case AV_BACK: h1 = "Back to the main page."; break;
    }
  }
  { char d[64]; snprintf(d, sizeof d, "  %s", h1); ui_line(12, 6, d); snprintf(d, sizeof d, "  %s", h2); ui_line(13, 6, d); }
  snprintf(g_h1, sizeof g_h1, "%s", h1); snprintf(g_h2, sizeof g_h2, "%s", h2);
  g_hwarn = g_page && g_sel == AV_HDR;
  ui_line(14, 3, "  D-pad: select and change  ·  O: close");
  ui_line(15, 4, g_msg[0] ? g_msg : "");
}

/* panel menu: the view (panel rows) built from the menu state */
#ifndef LPZ_VERSION
#define LPZ_VERSION "v1.2.1"
#endif
#include "menu_draw.h"
static const char *combo_pretty(int i) {   /* "L1+R1+Right" -> "L1 + R1 + Right" */
  static char b[2][40]; static int k; char *o = b[k ^= 1]; const char *p = COMBOS[i].name; int n = 0;
  for (; *p && n < 36; p++) { if (*p == '+') { o[n++] = ' '; o[n++] = '+'; o[n++] = ' '; } else o[n++] = *p; }
  o[n] = 0; return o;
}
#include "menu_tabs.h"
static int preset_next(void); static void big_preset_set(int pr); static const char *big_preset_name(void);   /* menu_big.h */
// The original help/messages are also consumed by the web page. Build
// translated copies of formatted strings here, never in those shared buffers.
static const char *menu_message(const char *msg) {
  static char text[128];
  if (menu_en) return msg;
  int res;
  if (!strncmp(msg, "Sent! Your ID: ", 15))
    snprintf(text, sizeof text, menu_tr("Sent! Your ID: %s"), g_player_id);
  else if (!strncmp(msg, "Ready: ", 7))
    snprintf(text, sizeof text, menu_tr("Ready: %s"), msg + 7);
  else if (sscanf(msg, "Not at %dp:", &res) == 1 && strchr(msg, ':'))
    snprintf(text, sizeof text, menu_tr("Not at %dp: %s"), res, strchr(msg, ':') + 1);
  else if (sscanf(msg, "Lossless at %dp:", &res) == 1)
    snprintf(text, sizeof text, menu_tr("Lossless at %dp: make a new lossless.pack"), res);
  else return menu_tr(msg);
  return text;
}
static void menu_view_tabs(struct mt_view *v) {
  static char val[4][48]; const char *msg = g_msg; while (*msg == ' ') msg++;
  memset(v, 0, sizeof *v);
  v->tab = g_tab; v->focus = g_focus; v->version =
#ifdef LPZ_TEST_CODE
    "TEST " LPZ_TEST_CODE;
#else
    LPZ_VERSION;
#endif
  v->fg = g_set.fg; v->engine = gen_name(); v->card = 1; v->no_preset = 1; v->big = g_big_ok;
#ifdef LPZ_XRS_ONLY
  v->eng_lock = 1;
#endif
  { int ord[3], n = 0; ord[n++] = 8; ord[n++] = 7; if (lossless_ready()) ord[n++] = 6;
    v->eng_n = n; v->eng_k = 0; for (int i = 0; i < n; i++) if (ord[i] == g_set.modo) v->eng_k = i; }
  if (g_hdr_now) { v->preset = "Recommended (HDR)"; v->pre_n = 0; v->preset_off = 1; }
  else { v->preset = PRESETS[g_set.preset].name; v->pre_n = NPRESET; v->pre_k = g_set.preset; }
  #define TR(...) v->r[v->n++] = (struct mt_row){__VA_ARGS__}
#ifdef LPZ_XRS_ONLY
  v->compact = 1; v->tab = 0;
  { static char idv[24]; snprintf(idv, sizeof idv, "ID %s", g_player_id);
    v->r[v->n++] = (struct mt_row){MT_TOGGLE, (uint8_t)g_set.fg, 0, 0, 0, 0, 0, "Frame generation", 0};
    v->r[v->n++] = (struct mt_row){MT_TOGGLE, (uint8_t)g_set.fps, 0, 0, 0, 0, 0, "FPS counter", 0};
    (void)idv; }
  uint8_t l[16]; int n = 0; (void)l;
#else
  uint8_t l[16]; int n = tab1_n(l);
  if (!g_tab) n = 0;
#endif
  for (int i = 0; i < n; i++) switch (l[i]) {
    case AV_SHARP: snprintf(val[0], sizeof val[0], "%s", g_set.sharp ? (char[2]){(char)('0' + g_set.sharp), 0} : "Off");
      TR(MT_VALUE, 0, 0, 0, 0, NSHARP - 1, (int8_t)(g_set.sharp - 1), "Sharpness", val[0]); break;
    case AV_FIX: TR(MT_VALUE, 0, 0, 0, 0, 0, 0, "Image fixes", g_set.fx == (int)FX_FULL ? "Full" : g_set.fx == (int)FX_PERF ? "Light" : "Custom"); break;
    case AV_NAT: { const char *tv = g_tv_res == 1440 ? "Auto (1440p)" : g_tv_res == 1080 || g_tv_res == 720 ? "Auto (1080p)" : g_tv_res == 2160 ? "Auto (4K)" : "Auto";
      if (g_set.modo == 8) { TR(MT_VALUE, 0, 1, 0, 1, 0, 0, "Output resolution", "4K (XRS)"); break; }   /* XRS only runs at 4K */
      snprintf(val[3], sizeof val[3], "%s%s", g_saida == -1 ? menu_tr(tv) : g_saida == 1080 ? "1080p" : g_saida == 1440 ? "1440p" : "4K", g_saida != g_saida_boot ? menu_tr(" (restart)") : "");
      TR(MT_VALUE, 0, 0, (uint8_t)(g_saida != g_saida_boot), 0, 0, 0, "Output resolution", val[3]); } break;
    case AV_RES: snprintf(val[1], sizeof val[1], "%d%%", RES_VAL[g_set.res]);
      TR(MT_VALUE, 0, 0, (uint8_t)(g_set.res != g_res_boot || RES_VAL[g_set.res] <= 50), 0, 0, 0, "Render resolution", val[1]); break;
    case AV_FILA: TR(MT_VALUE, 0, 0, 0, 0, 0, 0, "Input lag", g_set.fila == 3 ? "Smoother" : g_set.fila ? "Lower lag" : "Unlimited"); break;
    case AV_FPS: TR(MT_TOGGLE, (uint8_t)g_set.fps, 0, 0, 0, 0, 0, "FPS counter", 0); break;
    case AV_GFX: TR(MT_TOGGLE, (uint8_t)!g_set.gfx, 0, 0, 0, 0, 0, "Lighter graphics", 0); break;
    case AV_VIG: TR(MT_TOGGLE, (uint8_t)!g_no_vig, 0, 0, 0, 0, 0, "Vignette", 0); break;
    case AV_WEATHER: TR(MT_TOGGLE, (uint8_t)g_weather, 0, 0, 0, 0, 0, "Weather fix", 0); break;
    case AV_CMENU: TR(MT_VALUE, 0, 1, 0, 0, 0, 0, "Menu shortcut", combo_pretty(g_set.c_menu)); break;
    case AV_REPORT: snprintf(val[2], sizeof val[2], "ID %s", g_player_id); TR(MT_ACTION, 0, 1, 0, 1, 0, 0, "Report a problem", val[2]); break;
    case AV_BIG: TR(MT_ACTION, 0, 1, 0, 1, 0, 0, "Full menu", "All settings"); break;
  }
  #undef TR
  v->help1 = *msg ? menu_message(msg) : menu_tr(g_h1);
  v->help2 = *msg ? "" : menu_tr(g_h2);
  v->help_warn = *msg ? 0 : g_hwarn;
  v->close_label = menu_tr(g_tab ? "Back" : "Close"); v->shortcut = menu_tr(combo_pretty(g_set.c_menu));
  if (!menu_en) {
    static char help[128];
    for (int i = 0; i < v->n; ++i) {
      v->r[i].label = menu_tr(v->r[i].label);
      v->r[i].value = menu_tr(v->r[i].value);
    }
    if (!*msg && !g_page && g_sel == IT_FG) {
      snprintf(help, sizeof help, menu_tr("Quick on/off: hold %s"), menu_tr(combo_pretty(g_set.c_fg)));
      v->help2 = help;
    } else if (!*msg && g_page && g_sel == AV_REPORT) {
      snprintf(help, sizeof help, menu_tr("Your ID: %s  (tell it to the dev)"), g_player_id);
      v->help2 = help;
    }
  }
}
static void menu_view(struct md_view *v) {
  int n = 0; static char val[4][48];
  #define ROW(...) v->r[n++] = (struct md_row){__VA_ARGS__}
  const char *msg = g_msg; while (*msg == ' ') msg++;
  if (0) {
  } else if (!g_page) {
    const struct preset *pr = &PRESETS[g_set.preset];
    int nvis = 0, kvis = -1;   /* dots: the presets shown (Lossless ones only with it) */
    for (int i = 0; i < NPRESET; i++) { if (i == g_set.preset) kvis = nvis; nvis++; }   /* Custom counts as a dot */
    ROW(MD_HEADER, 0, 0, 0, 0, 0, 0, "60 FPS keeps running behind this menu", LPZ_VERSION);
    ROW(MD_TOGGLE, g_sel == IT_FG, (uint8_t)g_set.fg, 0, 0, 0, 0, "Frame generation", 0);
    ROW(MD_VALUE, g_sel == IT_GEN, 0, 0, 0, (uint8_t)!lossless_ready(), 0, "Generator", gen_name());   /* grey: Lossless unavailable */
    if (HDR_LIM) {   /* HDR fallback: only Performance exists */
      ROW(MD_PRESET, g_sel == IT_PRESET, 0, 1, 0, 0, 0, "Recommended", 0);
      ROW(MD_DESC, 0, 0, 0, 0, 0, 0, "HDR mode: character + subtitle fix.", 0);
      ROW(MD_DESC, 0, 0, 0, 0, 0, 0, "Balanced needs SDR.", 0);
      ROW(MD_GAP, 0, 0, 40, 0, 0, 0, 0, 0);
    } else {
      ROW(MD_PRESET, g_sel == IT_PRESET, 0, (int8_t)nvis, (int8_t)kvis, 0, 0, pr->name, 0);
      ROW(MD_DESC, 0, 0, 0, 0, 0, 0, pr->d1, 0);
      ROW(MD_DESC, 0, 0, 0, 0, 0, 0, pr->d2, 0);
      ROW(MD_GAP, 0, 0, 24, 0, 0, 0, 0, 0);
    }
    ROW(MD_LINK, g_sel == IT_ADV, 0, 0, 0, 0, 0, "More settings", 0);
    if (*msg) { ROW(MD_HELP, 0, 0, 0, 0, 0, 1, msg, 0); ROW(MD_HELP, 0, 0, 0, 0, 0, 0, "", 0); }
    else { ROW(MD_HELP, 0, 0, 0, 0, 0, 0, g_h1, 0); ROW(MD_HELP, 0, 0, 0, 0, 0, 0, g_h2, 0); }
    ROW(MD_FOOTER, 0, 0, 0, 0, 0, 0, "Close", combo_pretty(g_set.c_menu));
  } else {
    ROW(MD_HEADER, 0, 1, 0, 0, 0, 0, "More settings", LPZ_VERSION);   /* short header (on = 1) */
    if (!HDR_LIM) {
      ROW(MD_VALUE, g_sel == AV_FIX, 0, 0, 0, 0, 0, "Image fixes", g_set.fx == (int)FX_FULL ? "Full" : g_set.fx == (int)FX_PERF ? "Light" : "Custom");
    }
    snprintf(val[1], sizeof val[1], "%s", g_set.sharp ? (char[2]){(char)('0' + g_set.sharp), 0} : "Off");
    ROW(MD_VALUE, g_sel == AV_SHARP, 0, NSHARP - 1, (int8_t)(g_set.sharp - 1), 0, 0, "Sharpness", val[1]);
    snprintf(val[0], sizeof val[0], "%d%%", RES_VAL[g_set.res]);
    if (g_native && g_out_res == 1080) { int nr = RES_VAL[g_set.res] * 2; if (nr > 100) nr = 100; if (g_res1080 >= 50 && g_res1080 <= 100) nr = g_res1080;
      snprintf(val[0], sizeof val[0], "%dx%d", 1920 * nr / 100, 1080 * nr / 100); }
    else if (g_native) { int nr = g_res1440 >= 50 && g_res1440 <= 100 ? g_res1440 : res_native_of(RES_VAL[g_set.res]);   /* native: the render size */
      snprintf(val[0], sizeof val[0], "%dx%d", 2560 * nr / 100, 1440 * nr / 100); }
    ROW(MD_VALUE, g_sel == AV_RES, 0, 2, (int8_t)(RES_VAL[g_set.res] > 50 ? 1 : 0), 0, (uint8_t)(g_set.res != g_res_boot || RES_VAL[g_set.res] <= 50), "Render resolution", val[0]);
    /* Output resolution: 4K (default), 1440p, 1080p; takes effect after restarting the game (orange until then) */
    { const char *tv = g_tv_res == 1440 ? "Auto (1440p)" : g_tv_res == 1080 || g_tv_res == 720 ? "Auto (1080p)" : g_tv_res == 2160 ? "Auto (4K)" : "Auto";
      snprintf(val[2], sizeof val[2], "%s%s", g_saida == -1 ? tv : g_saida == 1080 ? "1080p" : g_saida == 1440 ? "1440p" : "4K", g_saida != g_saida_boot ? " (restart)" : ""); }
    ROW(MD_VALUE, g_sel == AV_NAT, 0, 0, 0, 0, (uint8_t)(g_saida != g_saida_boot), "Output resolution", val[2]);
    ROW(MD_GAP, 0, 0, 24, 0, 0, 0, 0, 0);
    ROW(MD_VALUE, g_sel == AV_FILA, 0, 0, 0, 0, 0, "Input lag", g_set.fila == 3 ? "Smoother" : g_set.fila ? "Lower lag" : "Unlimited");
    ROW(MD_TOGGLE, g_sel == AV_FPS, (uint8_t)g_set.fps, 0, 0, 0, 0, "FPS counter", 0);
    ROW(MD_TOGGLE, g_sel == AV_GFX, (uint8_t)!g_set.gfx, 0, 0, 0, 0, "Lighter graphics", 0);
    ROW(MD_TOGGLE, g_sel == AV_VIG, (uint8_t)!g_no_vig, 0, 0, 0, 0, "Vignette", 0);
    ROW(MD_TOGGLE, g_sel == AV_WEATHER, (uint8_t)g_weather, 0, 0, 0, 0, "Built-in weather fix", 0);
    ROW(MD_VALUE, g_sel == AV_CMENU, 0, 0, 0, 1, 0, "Menu shortcut", combo_pretty(g_set.c_menu));
    ROW(MD_ACTION, g_sel == AV_REPORT, 0, 0, 0, 0, 0, "Report a problem", 0);
    if (*msg) { ROW(MD_HELP, 0, 0, 0, 0, 0, 1, msg, 0); ROW(MD_HELP, 0, 0, 0, 0, 0, 0, "", 0); }
    else { ROW(MD_HELP, 0, 0, 0, 0, 0, 0, g_h1, 0); ROW(MD_HELP, 0, 0, 0, 0, 0, (uint8_t)g_hwarn, g_h2, 0); }
    ROW(MD_FOOTER, 0, 0, 0, 0, 0, 0, "Back", 0);
  }
  #undef ROW
  v->n = n;
}

/* Applies to the game what takes effect immediately. */
static void apply_live(pid_t pid) {
  /* menu open: frame generation paused (the previous frame is untouched, so the menu does not flicker); resumes on close */
  int32_t fg = g_set.fg && !g_vg_hold && !g_rb_hold; uint32_t c1 = COMBOS[g_set.c_menu].mask, c2 = COMBOS[g_set.c_fg].mask;
  kernel_proc_copyin(pid, &fg, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, fg_on), 4);
  kernel_proc_copyin(pid, &c1, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, mask_c1), 4);
  kernel_proc_copyin(pid, &c2, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, mask_c2), 4);
  int32_t fila = g_set.fila;
  kernel_proc_copyin(pid, &fila, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, fila_max), 4);
  float sc = SHARP_VAL[g_set.sharp] < 0 ? 0.0f : exp2f(-SHARP_VAL[g_set.sharp]);
  kernel_proc_copyin(pid, &sc, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, rc_scale), 4);
  uint32_t fxw = FXWORD();   /* Guard switches apply from the start, even without opening the menu */
  kernel_proc_copyin(pid, &fxw, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, ui) + 48, 4);
  uint32_t mo = (uint32_t)g_menu_open;
  kernel_proc_copyin(pid, &mo, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, menu_open), 4);
}
static void ui_push(pid_t pid) {
  ui_build();
  kernel_proc_copyin(pid, g_ui, MH_STATE_ADDR + __builtin_offsetof(struct mh_state, ui), sizeof g_ui);
}

/* Changes item 'sel' of page 'page' (button: BT_RIGHT, BT_LEFT or BT_CROSS). Used by the pad and by the web page. */
static void menu_change(int page, int sel, uint32_t pressed) {
  int d = (pressed & BT_RIGHT) ? 1 : (pressed & BT_LEFT) ? -1 : (pressed & BT_CROSS) ? 1 : 0;
  if (!d) return;
  g_msg[0] = 0;
  if (!page) switch (sel) {
  case IT_FG: g_set.fg = !g_set.fg; break;
  case IT_GEN:
    {   /* XRS -> MihawkGen -> Lossless: Lossless only with the player's pack (RC2: XRS at every output) */
      int ord[3], n = 0, at = 0;
      ord[n++] = 8;
      ord[n++] = 7;
      if (lossless_ready()) ord[n++] = 6;
      for (int i = 0; i < n; i++) if (ord[i] == g_set.modo) at = i;
      g_set.modo = ord[(at + n + d) % n];
      if (!lossless_ready() && g_out_res && access("/data/lpz/lossless.pack", R_OK) == 0) snprintf(g_msg, sizeof g_msg, "  Lossless at %dp: make a new lossless.pack", g_out_res);
      else snprintf(g_msg, sizeof g_msg, "  Generator changes when the menu closes");
    }
    break;
  case IT_OVL: g_ovmode = (g_ovmode + 4 + d) % 4; g_set.fps = g_ovmode == 1; break;
  case IT_PRESET: if (g_set.modo == 8) { int pn = preset_next(); big_preset_set(pn < 0 ? 1 : pn); break; }   /* XRS: presets of the big menu (Custom only from the big menu) */
    if (HDR_LIM) snprintf(g_msg, sizeof g_msg, "  HDR: Recommended only");
    else preset_apply((g_set.preset + NPRESET + d) % NPRESET); break;   /* Custom in the cycle: keeps what is in More settings */
  case IT_ADV: if (pressed & (BT_CROSS | BT_RIGHT)) { g_page = 1; g_sel = HDR_LIM ? AV_SHARP : 0; } break;   /* HDR fallback: the first 2 are hidden */
  case IT_CLOSE: if (pressed & BT_CROSS) { g_menu_open = 0; settings_save(); } break;
  case IT_BIG: if (pressed & (BT_CROSS | BT_RIGHT)) g_big_req = 1; break;   /* opens the big menu (main.c, big_present) */
  } else switch (sel) {
  case AV_FIX: if (HDR_LIM) snprintf(g_msg, sizeof g_msg, "  HDR: Light only"); else g_set.fx = g_set.fx == (int)FX_FULL ? (int)FX_PERF : (int)FX_FULL; break;
  case AV_BLUR: if (blur_off_why()) snprintf(g_msg, sizeof g_msg, "  XRS Smoothing: XRS only");
    else { g_set.blur = !g_set.blur; blur_apply(); } break;   /* live: blur2 0 / 4 (EXT 96/97 only) */
  case AV_RES: { static const int RI[4] = {0, 1, 2, 4}; int k = g_set.res >= 4 ? 3 : g_set.res > 2 ? 2 : g_set.res; g_set.res = RI[(k + 4 + d) % 4]; }   /* (RC9) 50 / 55 / 60 / 67% (67: "Heavy" warning) */
    if (g_set.res != g_res_boot) snprintf(g_msg, sizeof g_msg, "  Resolution applies after game restart");
    break;
  case AV_SHARP: g_set.sharp = (g_set.sharp + NSHARP + d) % NSHARP; break;
  case AV_FILA: g_set.fila = g_set.fila == 2 ? 3 : 2; break;
  case AV_FPS: g_set.fps = !g_set.fps; g_ovmode = g_set.fps; break;   /* the FPS counter of the small menu = FPS mode */
  case AV_WEATHER: g_weather = !g_weather; if (g_weather != g_weather_boot) snprintf(g_msg, sizeof g_msg, "  Weather fix applies after game restart"); break;
  case AV_VIG: g_no_vig = !g_no_vig; if (g_no_vig != g_vig_boot) snprintf(g_msg, sizeof g_msg, "  Vignette applies after game restart"); break;
  case AV_NAT:
    if (g_set.modo == 8) break;   /* (RC9) XRS: output fixed at 4K */
    { static const int OUTS[4] = {0, 1440, 1080, -1}; int k = g_saida == -1 ? 3 : g_saida == 1080 ? 2 : g_saida == 1440 ? 1 : 0;   /* 4K -> 1440p -> 1080p -> Auto */
    g_saida = OUTS[(k + 4 + d) % 4]; if (g_saida == 1440) g_nativo = 1; }   /* 1440p turns on the mode table (native); 1080p is always native */
    if (g_saida != g_saida_boot) snprintf(g_msg, sizeof g_msg, "  Output resolution applies after game restart"); break;
  case AV_HDR: g_hdr_opt = !g_hdr_opt; snprintf(g_msg, sizeof g_msg, "  HDR option applies after game restart"); break;
  case AV_CMENU: g_set.c_menu = (g_set.c_menu + NCOMBOS + d) % NCOMBOS;
    /* the on/off shortcut follows the family of the menu shortcut: with L3+R3 for the menu, neither uses L1+R1 */
    if (COMBOS[g_set.c_menu].mask & BT_L3) g_set.c_fg = (COMBOS[g_set.c_menu].mask & BT_RIGHT) ? 8 : 7;
    else if (COMBOS[g_set.c_fg].mask & BT_L3 || g_set.c_fg == g_set.c_menu) g_set.c_fg = g_set.c_menu == 1 ? 0 : 1;
    break;
  case AV_GFX: g_set.gfx = !g_set.gfx; if (g_set.gfx != g_gfx_boot) snprintf(g_msg, sizeof g_msg, "  Graphics apply after game restart"); break;
  case AV_REPORT: if ((pressed & BT_CROSS) && !g_report_req) { g_report_req = 1; snprintf(g_msg, sizeof g_msg, "  Sending the log..."); } break;
  case AV_BACK: if (pressed & (BT_CROSS | BT_LEFT)) { g_page = 0; g_sel = IT_ADV; } break;
  case AV_BIG: if (pressed & (BT_CROSS | BT_RIGHT)) g_big_req = 1; break;   /* opens the big menu (main.c, big_present) */
  }
  if (g_set.preset != PRESET_CUSTOM && g_set.fx != PRESETS[g_set.preset].fx) g_set.preset = PRESET_CUSTOM;
}

#include "menu_big.h"
/* Pad state machine: called every ~10 ms with the raw buttons (before the mask). */
static uint32_t g_prev_b;
static uint64_t g_hold_menu_ms, g_hold_fg_ms, g_repeat_ms;
static int g_combo_fired;
static void notify(const char *);
static uint32_t g_taps;   /* buttons seen by the pad hook since the last read (quick taps) */
static void menu_tick(pid_t pid, uint32_t b, uint64_t now_ms, FILE *log) {
  uint32_t cm = COMBOS[g_set.c_menu].mask, cf = COMBOS[g_set.c_fg].mask;
  uint32_t cm2 = (cm & BT_L1) ? (BT_L3 | BT_R3 | BT_RIGHT) : 0;   /* second menu shortcut, without L1+R1 */
  static int seen; if (!seen && b && log) { seen = 1; fprintf(log, "controle: botoes chegando (%#x)\n", b); }   /* diagnostic: menu that does not open */
  uint32_t pressed = (b | g_taps) & ~g_prev_b;
  { static uint32_t lb; uint32_t sb = b & (BT_L1 | BT_R1 | BT_L3 | BT_R3 | BT_RIGHT | BT_LEFT | BT_UP | BT_DOWN);
    if (log && (sb & (BT_L1 | BT_R1 | BT_L3 | BT_R3)) && sb != lb) fprintf(log, "controle: atalho? botoes %#x (menu precisa %#x)\n", b, cm); lb = sb; }
  int changed = 0, live = 0;
  /* combos: hold for 400 ms */
  if ((b & cm) == cm || (cm2 && (b & cm2) == cm2)) { if (!g_hold_menu_ms) g_hold_menu_ms = now_ms; }
  else g_hold_menu_ms = 0;
  if ((b & cf) == cf) { if (!g_hold_fg_ms) g_hold_fg_ms = now_ms; }
  else g_hold_fg_ms = 0;
  if (!(b & (cm | cf | cm2))) g_combo_fired = 0;
  if (!g_combo_fired && g_hold_menu_ms && now_ms - g_hold_menu_ms >= 400) {
    g_combo_fired = 1; g_menu_open = !g_menu_open; g_msg[0] = 0; g_page = 0; g_sel = 0; g_tab = 0; g_focus = 1; tab_sync();
    if (!g_menu_open) settings_save();
    else if (!g_short_menu) g_big_req = 1;   /* (RC17) the shortcut opens the full menu; the short one only with "Short menu" On */
    changed = live = 1;
    if (log) fprintf(log, "menu %s\n", g_menu_open ? "aberto" : "fechado");
  } else if (!g_combo_fired && g_hold_fg_ms && now_ms - g_hold_fg_ms >= 400) {
    g_combo_fired = 1; g_set.fg = !g_set.fg; settings_save();
    changed = live = 1;
    notify(g_set.fg ? "LPZ: 60 FPS ON" : "LPZ: 60 FPS OFF (30 FPS)");
    if (log) fprintf(log, "atalho: frame gen %d\n", g_set.fg);
  } else if (g_menu_open && g_big) {   /* big menu: L1/R1 switch tabs (so this comes before the shortcut-button test) */
    uint32_t nav = pressed, RP = BT_UP | BT_DOWN | BT_LEFT | BT_RIGHT;   /* the 4 directions repeat while held */
    if (b & RP) {
      if (pressed & RP) g_repeat_ms = now_ms + 350;
      else if (now_ms >= g_repeat_ms) { nav |= b & RP; g_repeat_ms = now_ms + 140; }
    }
    int r = big_tick(b, pressed, nav);
    if (r & 1) { g_bdirty = 1; if (!g_big_press_ms) g_big_press_ms = now_ms; }   /* time from the button to the list on the GPU */
    if (!g_big && !g_short_menu) g_menu_open = 0;   /* (RC17) no short menu behind it: closing the full menu closes everything */
    if (!g_big && log) fprintf(log, "menu grande fechado\n");
    g_prev_b = b; if ((r & 2) || !g_big) apply_live(pid); if (r) ui_push(pid); if (!g_big) settings_save();   /* (RC18) closing must also clear the game's menu_open (pad stayed blocked) */   /* save only on close: an fsync on every step stalls the pad */
    return;
  } else if (g_menu_open && !(b & (BT_L1 | BT_R1 | BT_L3 | BT_R3))) {   /* no navigation while shortcut buttons are held */
    /* navigation (repeats while up/down is held) */
    uint32_t nav = pressed;
    if (b & (BT_UP | BT_DOWN)) {
      if (pressed & (BT_UP | BT_DOWN)) g_repeat_ms = now_ms + 350;
      else if (now_ms >= g_repeat_ms) { nav |= b & (BT_UP | BT_DOWN); g_repeat_ms = now_ms + 120; }
    }
    if (g_ovmenu) {   /* up/down moves; left/right changes; cross on Settings opens; circle goes back/closes */
      int nf = tab_count();   /* focus 1..nf */
      if (nav & BT_UP) { g_focus = g_focus > 1 ? g_focus - 1 : nf; changed = 1; }
      if (nav & BT_DOWN) { g_focus = g_focus < nf ? g_focus + 1 : 1; changed = 1; }
      int d = (pressed & BT_RIGHT) ? 1 : (pressed & BT_LEFT) ? -1 : (pressed & BT_CROSS) ? 1 : 0;
      tab_sync();
      if (!g_tab && g_page == 0 && g_sel == IT_ADV) {   /* Settings: cross or right opens the page */
        if (pressed & (BT_CROSS | BT_RIGHT)) { g_tab = 1; g_focus = 1; g_msg[0] = 0; changed = 1; }
      } else {
        tab_sync();
        if (d && g_page == 0 && g_sel == IT_GEN && !(pressed & BT_CROSS)) { snprintf(g_msg, sizeof g_msg, "  Press X to change the generator"); changed = 1; }   /* (RC12) engine only with X */
        else if (d && !(g_page == 1 && g_sel == AV_REPORT && !(pressed & BT_CROSS))) { changed = live = 1; menu_change(g_page, g_sel, pressed); }
      }
      if (pressed & BT_CIRCLE) {
        if (g_tab) { g_tab = 0; g_focus = tab0_n(0); g_msg[0] = 0; changed = 1; }   /* back with the cursor on Settings */
        else { g_menu_open = 0; settings_save(); changed = live = 1; }
      }
      tab_sync();
      if (!g_menu_open && log) fprintf(log, "menu fechado (salvo)\n");
      g_prev_b = b; if (live) apply_live(pid); if (changed) ui_push(pid);
      return;
    }
    int nit = g_page ? NADV : NMAIN;
    if (nav & BT_UP) { do g_sel = (g_sel + nit - 1) % nit; while (item_hidden(g_page, g_sel)); changed = 1; }
    if (nav & BT_DOWN) { do g_sel = (g_sel + 1) % nit; while (item_hidden(g_page, g_sel)); changed = 1; }
    int d = (pressed & BT_RIGHT) ? 1 : (pressed & BT_LEFT) ? -1 : (pressed & BT_CROSS) ? 1 : 0;
    if (d && g_page == 0 && g_sel == IT_GEN && !(pressed & BT_CROSS)) { snprintf(g_msg, sizeof g_msg, "  Press X to change the generator"); changed = 1; }   /* (RC12) engine only with X */
    else if (d) { changed = live = 1; menu_change(g_page, g_sel, pressed); }
    if (pressed & BT_CIRCLE) {                         /* circle: on the advanced page go back; on the main page save and close */
      if (g_page) { g_page = 0; g_sel = IT_ADV; changed = 1; }
      else { g_menu_open = 0; settings_save(); changed = live = 1; }
    }
    if (!g_menu_open && log) fprintf(log, "menu fechado (salvo)\n");
  }
  g_prev_b = b;
  if (live) apply_live(pid);
  if (changed) ui_push(pid);
}
