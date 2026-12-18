/* Copyright (C) 2026 LPZ — SPDX-License-Identifier: GPL-3.0-or-later */
/* Full-screen menu drawn by the GPU (menu_gpu.h). Measurements are pixels of a 1080p screen; the
 * list is emitted in 4K (x2). Navigation: up/down = option, left/right = value, L1/R1 = tab,
 * cross = select, circle = back/close, triangle = restore defaults. No animation; Inter font. */
#pragma once
#include <stdio.h>
#include "menu_gpu.h"

enum { V13_SEC = 's', V13_ENGINE = 'e', V13_ROW = 'r', V13_SUB = 'u', V13_ADV = 'a', V13_CRUMB = 'c' };
struct v13_row { char kind; const char *label, *value, *extra; int dim, chg, vdim, multi, pri; const char *desc; };   /* pri: primary row of its block (C4) */   /* vdim: value text grey (preview of a coming option), row still active */   /* value: "i" = information only, ">" = opens another screen; chg: differs from the default (cyan dot) */
struct v13_view {
  int tab;                       /* 0 Graphics, 1 Interface, 2 Support */
  const struct v13_row *rows; int n, focus;   /* focus = index of the row under the cursor */
  const char *ptit; const char *ptxt[6]; int nptxt; int fps_panel;
  const char *engine;            /* "XRS Sync" (drawn with the brand X) or another name */
  const char *eng_tag, *eng_sub; /* tag and subtitle shown next to the engine name */
  int impact; float impact_ms;   /* impact label of the focused option: 0 none, 1 Low, 2 Medium, 3 High; its measured cost */
  float load_ms;                 /* load bar: measured frame generation cost right now (<0 = no bar) */
  float proj_ms;                 /* grey projection: cost if the focused option changes (<0 = none) */
  int confirm;                   /* box on top: 1 "Restore all settings?", 2 "Switch frame generation?" (RC13) */
  int style;                     /* (RC17) 2 = the approved C2 look (OFF|ON switch, plain headers); the menu always sets 2 */
  const char *cf_l1;             /* (RC13) engine box: "Engine changes from <cur> to <new>." */
};
#define V2(v) ((v) * 2.0f)
#define V_AC mg_rgba(34, 199, 224, 255)
#define V_TX mg_rgba(236, 240, 243, 255)
#define V_MU mg_rgba(150, 160, 170, 255)
#define V_DIM mg_rgba(96, 104, 112, 255)
#define V_W mg_rgba(220, 225, 230, 255)
#define V_ARW mg_rgba(110, 118, 126, 255)
static const float V_X0 = 110, V_X1 = 1130;
/* PIL -> 4K: rectangle with inclusive corners; line/polygon points at pixel centres */
static void v_box(float a0, float a1, float b0, float b1, uint32_t c) { mg_rect(V2(a0), V2(a1), V2(b0 + 1), V2(b1 + 1), c); }
static float VP(float v) { return V2(v) + 1.0f; }
static void v_hline(float x0, float x1, float y, float w, uint32_t c) { mg_rect(V2(x0), V2(y + .5f - w / 2), V2(x1 + 1), V2(y + .5f + w / 2), c); }
static void v_vline(float x, float y0, float y1, float w, uint32_t c) { mg_rect(V2(x + .5f - w / 2), V2(y0), V2(x + .5f + w / 2), V2(y1 + 1), c); }
static void v_chev(float xa, float xb, float cy, uint32_t c) {   /* < or > 3 px wide (1080p), tip at xb */
  mg_line(VP(xa), VP(cy - 9), VP(xb), VP(cy), 6, c); mg_line(VP(xb), VP(cy), VP(xa), VP(cy + 9), 6, c);
}
static float v_text(int f, float x, float y, const char *s, const char *anc, uint32_t c) { return mg_text(f, V2(x), V2(y), s, anc, c) / 2; }
static float v_tw(int f, const char *s) { return mg_text_w(f, s) / 2; }
// Digit advances are tabular. Copy a whole UTF-8 scalar for non-digits.
static float v_tabw(int f, const char *s) {
  float w = 0;
  while (*s) {
    uint32_t cp = mg_utf8(&s);
    const struct mg_glyph *g = mg_find(f, cp >= '0' && cp <= '9' ? '0' : cp);
    if (g) w += g->adv / 2;
  }
  return w;
}
static float v_tab(int f, float x, float y, const char *s, const char *anc, uint32_t c) {
  float w = v_tabw(f, s), dw = v_tw(f, "0");
  float x0 = anc[0] == 'm' ? x - w / 2 : anc[0] == 'r' ? x - w : x;
  const char *a = anc[0] == 'm' ? "lm" : anc[0] == 'r' ? "la" : anc;
  while (*s) {
    const char *start = s;
    uint32_t cp = mg_utf8(&s);
    char b[5] = {0};
    memcpy(b, start, (size_t)(s - start));
    int dg = cp >= '0' && cp <= '9';
    float cw = v_tw(f, b);
    v_text(f, dg ? x0 + (dw - cw) / 2 : x0, y, b, a, c);
    x0 += dg ? dw : cw;
  }
  return w;
}
static float v_xrs(float x, float base, float cap, int fbold, uint32_t txt) {   /* brand X + "RS"; returns the width (1080p) */
  float s = cap / .72f, xw = .86f;
  mg_mask(cap > 17 ? 0xE002 : 0xE001, V2(x - s * .14f * xw), V2(base - cap - s * .14f), mg_rgba(32, 214, 232, 255));
  float xx = x + cap * xw + cap * .07f; v_text(fbold, xx, base, "RS", "ls", txt);
  return cap * xw + cap * .07f + v_tw(fbold, "RS");
}
static float v13_rh(const struct v13_view *v, const struct v13_row *r, float RH) {
  if (r->kind == V13_ENGINE) return v->style >= 4 ? 104 : v->style >= 3 ? 78 : 84;
  if (v->style >= 4) { if (r->pri) return 56; if (r->kind == V13_SUB || v->tab == 1) return RH - 7; return RH; }
  return r->kind == V13_SUB ? RH - 4 : RH; }
static void v13_draw(const struct v13_view *v) {
#ifdef LPZ_TEST_CODE
#define V13_NTABS 7
#else
#define V13_NTABS 6
#endif
  static const char *TABS[7] = {"Frame gen", "Advanced", "Patches", "Game load", "Interface", "Share", "TEST"};   /* (RC21c) Game load */   /* (RC9) TEST: test builds only */
  mg_begin();
  mg_background(7, 10, 14, 250, 240, V2(1180), V2(1180 + 740));   /* almost opaque: the game's own menu does not show through */
  /* brand */
  { float cap = 30, h = cap * 1.38f, base = 78;
    mg_mask(0xE000, V2(110 - h * .125f), V2(base - cap - h * .125f + cap * .04f), mg_rgba(32, 214, 232, 255));
    float x = 110 + h * 1.12f; v_text(MGF_S42, x, base, "LPZ Framegen", "ls", mg_rgba(242, 245, 248, 255));
  }
  /* tabs */
  { float x = V_X0, ty = 150;
    v_text(MGF_S17, x, ty + 4, "L1", "la", V_DIM); x += 44;
    for (int t = 0; t < V13_NTABS; t++) { int on = t == v->tab; float w = v_tw(MGF_S28, menu_tr(TABS[t]));
      v_text(MGF_S28, x, ty, menu_tr(TABS[t]), "la", on ? V_TX : V_MU);
      if (on) v_box(x, ty + 44, x + w, ty + 47, V_AC);
      x += w + 46; }
    v_text(MGF_S17, x - 10, ty + 4, "R1", "la", V_DIM);
    v_hline(V_X0, V_X1, ty + 47, 1, mg_rgba(255, 255, 255, 34)); }
  /* rows */
  float y = v->style >= 3 ? 214 : 232, RH = v->n > 15 ? 40 : 48, SH = v->n > 15 ? 46 : 52; int firstsec = 1, secn = 0;   /* long tab (Advanced): rows 40, headers 46 */
  for (int i = 0; i < v->n; i++) {
    const struct v13_row *r = &v->rows[i]; int on = i == v->focus;
    if (r->kind == V13_CRUMB) {
      v_text(MGF_R20, V_X0, y + 10, "Graphics", "la", V_MU); float w = v_tw(MGF_R20, "Graphics");
      v_text(MGF_R20, V_X0 + w + 12, y + 10, "\xE2\x80\xBA", "la", V_DIM); v_text(MGF_S20, V_X0 + w + 34, y + 10, r->label ? r->label : "Advanced", "la", V_TX);
      y += 34; continue;
    }
    if (r->kind == V13_SEC && v->style >= 3) {   /* C3: category block (subtle panel) with the numbered header inside */
      float bh = 36 + 8; for (int j = i + 1; j < v->n && v->rows[j].kind != V13_SEC; j++) bh += v13_rh(v, &v->rows[j], RH);
      if (secn) y += 8 + 16;
      v_box(V_X0 - 22, y, V_X1 + 8, y + bh - 1, mg_rgba(255, 255, 255, 9)); v_box(V_X0 - 22, y, V_X1 + 8, y, mg_rgba(255, 255, 255, 18));
      char nb[8]; snprintf(nb, sizeof nb, "%02d", ++secn); float hy = y + 10, nw = v->style >= 4 ? 0 : v_tab(MGF_S16, V_X0, hy, nb, "la", V_DIM); float hw = (v->style >= 4 ? 0 : nw + 12) + v_text(MGF_S16, V_X0 + (v->style >= 4 ? 0 : nw + 12), hy, r->label, "la", V_AC);
      v_hline(V_X0 + hw + 14, V_X1 - 8, hy + 9, 1, mg_rgba(255, 255, 255, 30)); y += 36; continue; }
    if (r->kind == V13_SEC) { y += firstsec ? 8 : SH - 30; firstsec = 0; float hw; if (0) { char nb[8]; snprintf(nb, sizeof nb, "%02d", ++secn); float nw = v_tab(MGF_S16, V_X0, y, nb, "la", V_DIM); hw = nw + 12 + v_text(MGF_S16, V_X0 + nw + 12, y, r->label, "la", V_AC); }
      else hw = v_text(MGF_S16, V_X0, y, r->label, "la", V_AC);
      v_hline(V_X0 + hw + 14, V_X1, y + 9, 1, mg_rgba(255, 255, 255, 30)); y += 30; continue; }
    if (r->kind == V13_ENGINE && v->style >= 4) {   /* C4: hero engine tiles */
      static const char *NM[3] = {"XRS", "Lossless", "MihawkGen"}, *SB[3] = {"Game vectors \xC2\xB7 sharpest", "Optical flow", "Optical flow \xC2\xB7 free"};
      float tw = (V_X1 - V_X0 + 8 - 2 * 12) / 3, th = 92; int sel = !strncmp(v->engine, "XRS", 3) ? 0 : !strcmp(v->engine, "Lossless") ? 1 : 2;
      for (int k = 0; k < 3; k++) { float tx = V_X0 - 10 + k * (tw + 12), ty = y; int s2 = k == sel; uint32_t bc = s2 ? V_AC : mg_rgba(255, 255, 255, 30); float bw2 = s2 ? 2 : 1;
        v_box(tx, ty, tx + tw - 1, ty + th - 1, s2 ? mg_rgba(255, 255, 255, 20) : mg_rgba(255, 255, 255, 6));
        v_box(tx, ty, tx + tw - 1, ty + bw2 - 1, bc); v_box(tx, ty + th - bw2, tx + tw - 1, ty + th - 1, bc); v_box(tx, ty, tx + bw2 - 1, ty + th - 1, bc); v_box(tx + tw - bw2, ty, tx + tw - 1, ty + th - 1, bc);
        uint32_t nc = s2 ? V_TX : V_MU;
        if (k == 0) v_xrs(tx + 20, ty + 44, 20, MGF_B28, nc); else v_text(MGF_S28, tx + 20, ty + 44, NM[k], "ls", nc);
        v_text(MGF_R18, tx + 20, ty + 66, SB[k], "lm", s2 ? V_MU : V_DIM); }
      y += 104; continue; }
    if (r->kind == V13_ENGINE) {
      if (on) { v_box(V_X0 - 14, y - 4, V_X1, y + 70, mg_rgba(255, 255, 255, 22));
        v_box(V_X0 - 14, y - 4, V_X0 - 10, y + 70, V_AC); }
      v_text(MGF_S26, V_X0 + 6, y + 2, r->label ? r->label : "Engine", "la", V_TX);
      if (v->eng_tag) v_text(MGF_R17, V_X0 + 14 + v_tw(MGF_S26, r->label ? r->label : "Engine"), y + 9, v->eng_tag, "la", V_MU);
      if (v->eng_sub) v_text(MGF_R17, V_X0 + 6, y + 38, v->eng_sub, "la", V_MU);
      float xr = V_X1 - 24, cw = 220, cx = xr - 18 - cw / 2, cy = y + 33, xl = xr - 18 - cw; uint32_t ca = on ? V_AC : V_ARW;
      if (!strncmp(v->engine, "XRS", 3)) {
        const char *rest = v->engine + 3;   /* " Sync" */
        float ww = 20 * .86f + 20 * .07f + v_tw(MGF_B28, "RS") + v_tw(MGF_R28, rest);
        float wx = v_xrs(cx - ww / 2 + 4, cy + 10, 20, MGF_B28, V_TX); v_text(MGF_R28, cx - ww / 2 + 4 + wx, cy + 10, rest, "ls", V_TX);
      } else v_text(MGF_S24, cx, cy, v->engine, "mm", V_TX);
      v_chev(xl + 8, xl, cy, ca); v_chev(xr - 8, xr, cy, ca);
      y += v->style >= 3 ? 78 : 84; continue;
    }
    if (r->kind == V13_ADV) {
      if (on) { v_box(V_X0 - 14, y - 4, V_X1, y + 42, mg_rgba(255, 255, 255, 22)); v_box(V_X0 - 14, y - 4, V_X0 - 10, y + 42, V_AC); }
      float cy = y + 20; mg_tri(VP(V_X0 + 3), VP(cy - 8), VP(V_X0 + 13), VP(cy), VP(V_X0 + 3), VP(cy + 8), on ? V_AC : V_MU);
      v_text(MGF_S24, V_X0 + 30, cy, r->label, "lm", V_TX);
      if (r->extra) v_text(MGF_R18, V_X1 - 24 - v_tw(MGF_R18, r->extra), cy, r->extra, "lm", V_DIM);
      y += RH; continue;
    }
    /* normal row / sub-option */
    int sub = r->kind == V13_SUB; float xa = sub ? V_X0 + 16 : V_X0 - 14;
    int pri4 = v->style >= 4 && r->pri, sec4 = v->style >= 4 && (sub || (v->tab == 1 && !r->pri)); int vf = sec4 ? MGF_S22 : MGF_S24;
    float rr = v->style >= 3 ? v13_rh(v, r, RH) : RH, cyo = pri4 ? 17 : v->style >= 3 ? rr / 2 - 2 : 20, hT = v->style >= 3 ? -2 : -4, hB = v->style >= 3 ? rr - 3 : 42;
    if (v->style >= 3 && !sub) xa = V_X0 - 14;
    if (on) { v_box(xa, y + hT, V_X1, y + hB, mg_rgba(255, 255, 255, 22)); v_box(xa, y + hT, xa + 4, y + hB, V_AC); }
    if (sub) v_vline(V_X0 + 8, v->style >= 3 ? y - 2 : y - 4, v->style >= 3 ? y + rr - 3 : y + 42, 2, mg_rgba(255, 255, 255, 40));
    { float lw;
      if (!strcmp(r->label, "XRS Sync") && !sub) { lw = v_xrs(V_X0 + 4, y + cyo + 9, 18, MGF_S24, r->dim ? V_DIM : V_TX); lw += v_text(MGF_S24, V_X0 + 4 + lw, y + cyo + 9, " Sync", "ls", r->dim ? V_DIM : V_TX); }   /* XRS logo label */
      else if (!strcmp(r->label, "XRS Sync")) { lw = v_xrs(V_X0 + 34, y + cyo + 8, 16, MGF_S22, mg_rgba(196, 204, 211, 255)); lw += v_text(MGF_S22, V_X0 + 34 + lw, y + cyo + 8, " Sync", "ls", mg_rgba(196, 204, 211, 255)); }
      else lw = v_text(sub || sec4 ? MGF_S22 : pri4 ? MGF_S26 : MGF_S24, V_X0 + (sub ? 34 : 0), y + cyo, r->label, "lm", r->dim ? V_DIM : sub || sec4 ? mg_rgba(196, 204, 211, 255) : V_TX);
      if (pri4 && r->desc) v_text(MGF_R18, V_X0, y + 41, r->desc, "lm", V_MU);
      (void)lw; }   /* (RC17) the changed-from-default dot sits at the value */
    float cy = y + cyo, xr = V_X1 - 24;
    if (r->value && !strcmp(r->value, "i")) v_text(MGF_S22, xr - v_tw(MGF_S22, r->extra), cy, r->extra, "lm", V_MU);
    else if (r->value && !strcmp(r->value, ">")) {
      v_chev(xr - 8, xr, cy, on ? V_AC : V_ARW);
      if (r->extra) v_text(MGF_S22, xr - 22 - v_tw(MGF_S22, r->extra), cy, r->extra, "lm", V_TX);
    } else if (r->value) {
      float cw = 220, cx = xr - 18 - cw / 2, xl = xr - 18 - cw; uint32_t ca = on ? V_AC : V_ARW;
      int isbool = !r->multi && (!strcmp(r->value, "On") || !strcmp(r->value, "Off")), isOn = !strcmp(r->value, "On");
      int differs = r->chg; float left;
      if (isbool && v->style >= 2) {   /* C: panel switch OFF | ON */
        float bw = sec4 ? 84 : 100, bh = sec4 ? 24 : 30, xb = cx - bw / 2, xe = xb + bw; uint32_t ln = mg_rgba(255, 255, 255, 60), dk = mg_rgba(8, 12, 16, 255); left = xb;
        float ax0 = isOn ? xb + bw / 2 : xb, ax1 = isOn ? xe : xb + bw / 2;
        if (!r->dim) v_box(ax0, cy - bh / 2, ax1 - 1, cy + bh / 2 - 1, V_AC); else v_box(ax0, cy - bh / 2, ax1 - 1, cy + bh / 2 - 1, mg_rgba(255, 255, 255, 30));
        v_box(xb, cy - bh / 2, xe - 1, cy - bh / 2, ln); v_box(xb, cy + bh / 2 - 1, xe - 1, cy + bh / 2 - 1, ln); v_box(xb, cy - bh / 2, xb, cy + bh / 2 - 1, ln); v_box(xe - 1, cy - bh / 2, xe - 1, cy + bh / 2 - 1, ln);
        v_text(sec4 ? MGF_S16 : MGF_S17, xb + bw / 4, cy, menu_tr("OFF"), "mm", !isOn ? (r->dim ? V_MU : dk) : V_DIM); v_text(sec4 ? MGF_S16 : MGF_S17, xb + bw * 3 / 4, cy, menu_tr("ON"), "mm", isOn ? (r->dim ? V_MU : dk) : V_DIM);
      } else if (isbool && v->style == 0) {   /* A: square checkbox + word */
        float ww = v_tw(MGF_S24, r->value), bs = 22, xe = xr - 10, xb = xe - ww - 12 - bs; uint32_t cc = r->dim ? V_DIM : isOn ? V_AC : V_MU; left = xb;
        if (isOn) { v_box(xb, cy - bs / 2, xb + bs - 1, cy + bs / 2 - 1, r->dim ? V_DIM : V_AC);
          mg_line(VP(xb + 5), VP(cy), VP(xb + 9.5f), VP(cy + 4.5f), 5, mg_rgba(8, 12, 16, 255)); mg_line(VP(xb + 9.5f), VP(cy + 4.5f), VP(xb + 17), VP(cy - 5.5f), 5, mg_rgba(8, 12, 16, 255)); }
        else { v_box(xb, cy - bs / 2, xb + bs - 1, cy - bs / 2 + 1, cc); v_box(xb, cy + bs / 2 - 2, xb + bs - 1, cy + bs / 2 - 1, cc); v_box(xb, cy - bs / 2, xb + 1, cy + bs / 2 - 1, cc); v_box(xb + bs - 2, cy - bs / 2, xb + bs - 1, cy + bs / 2 - 1, cc); }
        v_text(MGF_S24, xe - ww, cy, r->value, "lm", r->dim ? V_DIM : V_TX);
      } else if (isbool) {   /* B: "Off  On" pair, active word white with a cyan underline */
        float wf = v_tw(isOn ? MGF_R22 : MGF_S24, "Off"), wn = v_tw(isOn ? MGF_S24 : MGF_R22, "On"), xe = xr - 10, xn = xe - wn, xf = xn - 26 - wf; left = xf;
        v_text(isOn ? MGF_R22 : MGF_S24, xf, cy, "Off", "lm", isOn || r->dim ? V_DIM : V_TX); v_text(isOn ? MGF_S24 : MGF_R22, xn, cy, "On", "lm", isOn && !r->dim ? V_TX : V_DIM);
        if (!r->dim) { float ux = isOn ? xn : xf, uw = isOn ? wn : wf; v_box(ux, cy + 15, ux + uw, cy + 16, V_AC); }
      } else {
        const char *value = menu_tr(r->value);
        // A bracketed share code or a long shortcut may need a smaller face.
        if (!menu_en && v_tabw(vf, value) > 196) vf = MGF_S16;
        float tw = v_tw(vf, value); left = cx - tw / 2;
        if (v->style >= 2) { tw = v_tabw(vf, value); left = cx - tw / 2; v_tab(vf, cx, cy, value, "mm", r->dim || r->vdim ? V_DIM : V_TX); }
        else v_text(MGF_S24, cx, cy, r->value, "mm", r->dim || r->vdim ? V_DIM : V_TX);
        if (!r->dim) { v_chev(xl + 8, xl, cy, ca); v_chev(xr - 8, xr, cy, ca); } }
      if (differs) mg_ring(V2(left - 16) + 1, V2(cy) + 1, 3.5f, 7, V_AC);
      if (r->extra) v_text(MGF_R19, xl - 16 - v_tw(MGF_R19, r->extra), cy, r->extra, "lm", V_DIM);
    }
    y += rr;
  }
  /* right panel */
  { float px = 1290, pw = 500, yy = 286;
    // Align Latin acronyms with the 46 px CJK title face.
    if (!menu_en)
      v_text(MGF_S24, px, 241, v->ptit, "la", V_TX);
    else v_text(MGF_B32, px, 236, v->ptit, "la", V_TX);
    for (int i = 0; i < v->nptxt; i++) { const char *t = v->ptxt[i]; uint32_t c = mg_rgba(205, 212, 218, 255);
      if (t[0] == '!') { t++; c = V_AC; } else if (t[0] == '~') { t++; c = mg_rgba(236, 172, 64, 255); }
      v_text(t != v->ptxt[i] ? MGF_S21 : MGF_R21, px, yy, t, "la", c); yy += 31; }
    if (v->fps_panel) {
      yy = fmaxf(yy + 30, 470); v_hline(px, px + pw, yy, 1, mg_rgba(255, 255, 255, 40)); yy += 26;
      v_text(MGF_B76, px, yy, "30", "la", V_MU); float w1 = v_tw(MGF_B76, "30");
      float ax = px + w1 + 24, ay = yy + 52;
      mg_rect(V2(ax), V2(ay - 1.5f) + 1, V2(ax + 52) + 2, V2(ay + 2.5f) - 1, V_AC);
      mg_tri(VP(ax + 52), VP(ay - 9), VP(ax + 65), VP(ay), VP(ax + 52), VP(ay + 9), V_AC);
      v_text(MGF_B76, ax + 86, yy, "60", "la", V_TX); v_text(MGF_S24, ax + 86 + v_tw(MGF_B76, "60") + 12, yy + 45, "FPS", "la", V_TX);
      yy += 108; v_text(MGF_R18, px, yy, menu_tr("game"), "la", V_DIM); v_text(MGF_R18, ax + 86, yy, menu_tr("on your screen"), "la", V_DIM);
      yy += 46; v_text(MGF_R21, px, yy, menu_tr("Added input lag"), "la", V_MU); v_text(MGF_S21, px + pw - v_tw(MGF_S21, menu_tr("None")), yy, menu_tr("None"), "la", V_TX);
    } }
  /* impact label + load bar, in the right panel */
  { float px = 1290, pw = 500; static const char *LV[4] = {"", "Low", "Medium", "High"};
    uint32_t AM = mg_rgba(236, 172, 64, 255);
    if (v->impact > 0) {
      float yy = 286 + 31 * v->nptxt + 22;
      v_text(MGF_R21, px, yy, menu_tr("Performance impact"), "la", V_MU);
      char b[32]; int pc = (int)(v->impact_ms / 8.0f * 100.0f + .5f); if (pc < 1) snprintf(b, sizeof b, "<1%%"); else snprintf(b, sizeof b, "+%d%%", pc);   /* 100%% of the budget = 8 ms */
      float xr = px + pw; v_text(MGF_S21, xr - v_tw(MGF_S21, b), yy, b, "la", V_TX);
      float xl = xr - v_tw(MGF_S21, b) - 22 - v_tw(MGF_S21, menu_tr(LV[v->impact]));
      v_text(MGF_S21, xl, yy, menu_tr(LV[v->impact]), "la", v->impact == 3 ? AM : V_TX);
      for (int k = 0; k < 3; k++) { float bx = xl - 20 - (2 - k) * 9, bh = 6 + k * 5;   /* three small bars, like a signal icon */
        v_box(bx, yy + 21 - bh, bx + 5, yy + 21, k < v->impact ? (v->impact == 3 ? AM : V_AC) : mg_rgba(255, 255, 255, 40)); }
    }
    if (v->load_ms >= 0) {
      /* 100% = one 60 Hz frame (16.7 ms): the generated frame has to be ready before the flip. Grey = how
       * much the focused option adds (or removes) if changed; the projected number is shown next to it. */
      float yy = 846, L = v->load_ms, P = v->proj_ms, MX = 16.7f;
      uint32_t c = L <= 9.0f ? V_AC : L <= 12.0f ? V_TX : AM, GR = mg_rgba(200, 206, 212, 120);
      v_text(MGF_R21, px, yy, menu_tr("Frame generation budget"), "la", V_MU);
      char b[32]; snprintf(b, sizeof b, "%d%%", (int)(L / MX * 100.0f + .5f));
      int hp = P >= 0 && fabsf(P - L) >= 0.05f; float xr = px + pw;
      if (hp) { char q[24]; snprintf(q, sizeof q, "%d%%", (int)(P / MX * 100.0f + .5f));   /* "38% -> 22%": now, arrow, after the change (grey) */
        float wq = v_tw(MGF_S21, q); v_text(MGF_S21, xr - wq, yy, q, "la", mg_rgba(200, 206, 212, 210));
        float ax = xr - wq - 16, ay = yy + 13; mg_line(VP(ax - 18), VP(ay), VP(ax), VP(ay), 3, GR); mg_line(VP(ax - 6), VP(ay - 6), VP(ax), VP(ay), 3, GR); mg_line(VP(ax - 6), VP(ay + 6), VP(ax), VP(ay), 3, GR);
        xr = ax - 18 - 14; }
      v_text(MGF_S21, xr - v_tw(MGF_S21, b), yy, b, "la", c);
      float by = yy + 40, xl = px + pw * fminf(L / MX, 1.0f);
      v_box(px, by, px + pw, by + 7, mg_rgba(255, 255, 255, 30));
      if (hp) { float xp = px + pw * fminf(fmaxf(P / MX, 0.0f), 1.0f), lo = fminf(xl, xp), hi = fmaxf(xl, xp);   /* grey = what the focused option costs */
        v_box(px, by, lo, by + 7, c); v_box(lo + 2, by, hi, by + 7, P > L ? GR : (c & 0x00ffffffu) | 0x55000000u); }   /* adds: grey; removes: same colour, dimmed */
      else v_box(px, by, xl, by + 7, c);
      for (int k = 0; k < 2; k++) { float tx = px + pw * (k ? 12.0f : 9.0f) / MX; v_box(tx, by - 4, tx + 1, by + 10, mg_rgba(255, 255, 255, 90)); }
      v_text(MGF_R18, px, by + 22, L <= 12.0f ? menu_tr("Gray adds, faded frees: the selected option.") : menu_tr("May stutter in heavy scenes."), "la", L <= 12.0f ? V_DIM : AM);
    } }
  /* footer: pad buttons */
  { v_hline(110, 1810, 990, 1, mg_rgba(255, 255, 255, 30)); float xx = 110;
    static const char *T[3] = {"Select", "Back", "Reset to Recommended"};
    for (int k = 0; k < 3; k++) {
      float cx = xx + 17, cy = 1027;
      mg_ring(V2(cx) + 1, V2(cy) + 1, 34, 4, V_W);
      if (k == 0) { mg_line(VP(cx - 7), VP(cy - 7), VP(cx + 7), VP(cy + 7), 4, V_W); mg_line(VP(cx - 7), VP(cy + 7), VP(cx + 7), VP(cy - 7), 4, V_W); }
      else if (k == 1) mg_ring(V2(cx) + 1, V2(cy) + 1, 15, 4, V_W);
      else { mg_line(VP(cx), VP(cy - 9), VP(cx + 9), VP(cy + 7), 4, V_W); mg_line(VP(cx + 9), VP(cy + 7), VP(cx - 9), VP(cy + 7), 4, V_W); mg_line(VP(cx - 9), VP(cy + 7), VP(cx), VP(cy - 9), 4, V_W); }
      v_text(MGF_R22, xx + 46, 1011, menu_tr(T[k]), "la", V_W); xx += 70 + v_tw(MGF_R22, menu_tr(T[k])) + 30;
    } }
  /* confirmation box for triangle */
  if (v->confirm) {
    mg_rect(0, 0, MG_W, MG_H, mg_rgba(0, 0, 0, 150));
    float bx0 = 660, by0 = 400, bx1 = 1260, by1 = 650;
    v_box(bx0, by0, bx1, by1, mg_rgba(16, 20, 26, 255)); v_box(bx0, by0, bx1, by0 + 3, V_AC);
    int eb = v->confirm == 2;
    v_text(MGF_B32, bx0 + 44, by0 + 44, eb ? menu_tr("Switch frame generation?") : menu_tr("Restore all settings?"), "la", V_TX);
    v_text(MGF_R21, bx0 + 44, by0 + 100, eb ? (v->cf_l1 ? v->cf_l1 : "") : menu_tr("Every option goes back to the recommended"), "la", mg_rgba(205, 212, 218, 255));
    v_text(MGF_R21, bx0 + 44, by0 + 131, eb ? menu_tr("The game shows 30 FPS for 1-2 seconds.") : menu_tr("value. Your preset becomes Recommended."), "la", mg_rgba(205, 212, 218, 255));
    float xx = bx0 + 44; static const char *T2[2] = {"Restore", "Cancel"}, *T3[2] = {"Switch", "Cancel"}; const char *const *TB = eb ? T3 : T2;
    for (int k = 0; k < 2; k++) { float cx = xx + 17, cy = by1 - 52;
      mg_ring(V2(cx) + 1, V2(cy) + 1, 34, 4, V_W);
      if (!k) { mg_line(VP(cx - 7), VP(cy - 7), VP(cx + 7), VP(cy + 7), 4, V_W); mg_line(VP(cx - 7), VP(cy + 7), VP(cx + 7), VP(cy - 7), 4, V_W); }
      else mg_ring(V2(cx) + 1, V2(cy) + 1, 15, 4, V_W);
      v_text(MGF_R22, xx + 46, cy - 16, menu_tr(TB[k]), "la", V_W); xx += 70 + v_tw(MGF_R22, menu_tr(TB[k])) + 40; }
  }
}
