// SPDX-License-Identifier: GPL-3.0-or-later
#include "pageview.h"

#include <algorithm>
#include <cmath>

struct _ErPageView {
  GtkWidget parent;
  GdkTexture *cur, *other;
  int dir;
  ErTurnStyle style;
  double progress, from, to;
  gboolean begun, animating, commit, fade;
  guint tick;
  gint64 t0, last;
  int slowFrames;
  ErPageViewResize resizeCb;
  gpointer resizeData;
  ErPageViewWidth widthCb;
  gpointer widthData;
  int maxColumn;           // 0: the column fills the widget
  gboolean spread;         // the textures are two facing pages: a flip turns the right-hand page about the spine
  int reportedW, reportedH;
  GdkRGBA bg;
};

G_DEFINE_FINAL_TYPE(ErPageView, er_page_view, GTK_TYPE_WIDGET)

namespace {

constexpr double kSlideMs = 260, kFlipMs = 360;
constexpr gint64 kSlowFrameUs = 40 * 1000;  // two frames this slow in a row: fall back to a fade

graphene_point_t* pt(float x, float y) {
  static thread_local graphene_point_t p;
  p = GRAPHENE_POINT_INIT(x, y);
  return &p;
}

void stopTick(ErPageView* v) {
  if (v->tick) gtk_widget_remove_tick_callback(GTK_WIDGET(v), v->tick);
  v->tick = 0;
  v->animating = FALSE;
}

void endTransition(ErPageView* v, gboolean commit) {
  stopTick(v);
  if (commit && v->other) {
    g_clear_object(&v->cur);
    v->cur = v->other;
    v->other = nullptr;
  }
  g_clear_object(&v->other);
  v->begun = FALSE;
  v->fade = FALSE;
  v->progress = 0;
  gtk_widget_queue_draw(GTK_WIDGET(v));
}

void shade(GtkSnapshot* s, const graphene_rect_t* r, float alpha) {
  if (alpha <= 0.001f) return;
  GdkRGBA c = {0, 0, 0, alpha};
  gtk_snapshot_append_color(s, &c, r);
}

gboolean onTick(GtkWidget* w, GdkFrameClock* clock, gpointer) {
  ErPageView* v = ER_PAGE_VIEW(w);
  gint64 now = gdk_frame_clock_get_frame_time(clock);
  if (!v->t0) v->t0 = now;
  if (v->last && now - v->last > kSlowFrameUs) ++v->slowFrames; else v->slowFrames = 0;
  v->last = now;
  if (v->slowFrames >= 2) v->fade = TRUE;  // older GPU: a cheap crossfade instead of the slide or flip
  double ms = (v->style == ER_TURN_FLIP ? kFlipMs : kSlideMs) * std::max(0.3, std::fabs(v->to - v->from));
  double t = std::min(1.0, double(now - v->t0) / 1000.0 / ms);
  double eased = 1 - std::pow(1 - t, 3);
  v->progress = v->from + (v->to - v->from) * eased;
  if (t >= 1) {
    endTransition(v, v->commit);
    return G_SOURCE_REMOVE;
  }
  gtk_widget_queue_draw(w);
  return G_SOURCE_CONTINUE;
}

int columnWidth(ErPageView* v, int widgetW) {
  return v->maxColumn > 0 ? std::min(widgetW, v->maxColumn) : widgetW;
}

// The layout size is the column's, so it only changes when the column does: docking a sidebar in a
// wide window moves the column without any re-layout.
void reportSize(ErPageView* v, int width, int height) {
  int cw = columnWidth(v, width);
  if (cw == v->reportedW && height == v->reportedH) return;
  v->reportedW = cw;
  v->reportedH = height;
  if (v->resizeCb) v->resizeCb(cw, height, v->resizeData);
}

// How far to move a point of the widget (logical px) so it sits on a whole device pixel of the window.
// Without this a fractional scale can put the page between pixels, which blurs the text.
graphene_point_t snapDelta(GtkWidget* w, float x, float y, double scale) {
  graphene_point_t none = GRAPHENE_POINT_INIT(0, 0);
  GtkNative* native = gtk_widget_get_native(w);
  if (!native || scale == std::floor(scale)) return none;
  graphene_point_t in = GRAPHENE_POINT_INIT(x, y), out;
  if (!gtk_widget_compute_point(w, GTK_WIDGET(native), &in, &out)) return none;
  double sx = 0, sy = 0;
  gtk_native_get_surface_transform(native, &sx, &sy);
  double dx = (out.x + sx) * scale, dy = (out.y + sy) * scale;
  return GRAPHENE_POINT_INIT(float((std::round(dx) - dx) / scale), float((std::round(dy) - dy) / scale));
}

// The length a texture side covers: its own pixels one to one, unless it was made for another size
// (while the window is being resized), when it is stretched to fit.
float textureSpan(int texels, float span, double scale) {
  float exact = float(texels / scale);
  return std::fabs(exact - span) < 1 ? exact : span;
}

void snapshot(GtkWidget* w, GtkSnapshot* s) {
  ErPageView* v = ER_PAGE_VIEW(w);
  float fullW = gtk_widget_get_width(w), H = gtk_widget_get_height(w);
  if (fullW <= 0 || H <= 0) return;
  // The page is a column, centred and no wider than maxColumn; the rest of the widget is background.
  float W = float(columnWidth(v, int(fullW)));
  float x0 = float(int((fullW - W) / 2));
  double scale = er_page_view_scale(v);
  graphene_point_t snap = snapDelta(w, x0, 0, scale);
  if (GdkTexture* t = v->cur ? v->cur : v->other) {
    W = textureSpan(gdk_texture_get_width(t), W, scale);
    H = textureSpan(gdk_texture_get_height(t), H, scale);
  }
  if (W < fullW || scale != std::floor(scale)) {  // at a fractional scale the page can stop a part-pixel short
    graphene_rect_t all = GRAPHENE_RECT_INIT(0, 0, fullW, float(gtk_widget_get_height(w)));
    gtk_snapshot_append_color(s, &v->bg, &all);
  }
  gtk_snapshot_save(s);
  gtk_snapshot_translate(s, pt(x0 + snap.x, snap.y));
  graphene_rect_t r = GRAPHENE_RECT_INIT(0, 0, W, H);
  if (!v->other) {
    if (v->cur) gtk_snapshot_append_texture(s, v->cur, &r);
    gtk_snapshot_restore(s);
    return;
  }
  float p = float(std::clamp(v->progress, 0.0, 1.0));
  gtk_snapshot_push_clip(s, &r);
  if (v->fade || v->style == ER_TURN_NONE) {
    if (v->cur) gtk_snapshot_append_texture(s, v->cur, &r);
    gtk_snapshot_push_opacity(s, p);
    gtk_snapshot_append_texture(s, v->other, &r);
    gtk_snapshot_pop(s);
  } else if (v->style == ER_TURN_SLIDE) {
    float offCur = -v->dir * W * p, offOther = v->dir * W * (1 - p);
    if (v->cur) {
      gtk_snapshot_save(s);
      gtk_snapshot_translate(s, pt(offCur, 0));
      gtk_snapshot_append_texture(s, v->cur, &r);
      gtk_snapshot_restore(s);
    }
    gtk_snapshot_save(s);
    gtk_snapshot_translate(s, pt(offOther, 0));
    gtk_snapshot_append_texture(s, v->other, &r);
    gtk_snapshot_restore(s);
  } else if (v->spread) {
    // Book flip: the right-hand page turns about the spine in the middle. Going forward, the leaf shows the
    // right half of the current spread, then (past edge-on) the left half of the next one, mirrored. Going
    // back is the same turn played in reverse. Underneath sit the left half of the earlier spread and the
    // right half of the later one.
    bool fwd = v->dir > 0;
    GdkTexture* early = fwd ? v->cur : v->other;
    GdkTexture* late = fwd ? v->other : v->cur;
    float theta = 180.0f * (fwd ? p : 1 - p);  // 0: leaf lies on the right, 180: on the left
    float half = W / 2;
    graphene_rect_t left = GRAPHENE_RECT_INIT(0, 0, half, H), right = GRAPHENE_RECT_INIT(half, 0, half, H);
    if (early) {
      gtk_snapshot_push_clip(s, &left);
      gtk_snapshot_append_texture(s, early, &r);
      gtk_snapshot_pop(s);
    }
    if (late) {
      gtk_snapshot_push_clip(s, &right);
      gtk_snapshot_append_texture(s, late, &r);
      gtk_snapshot_pop(s);
    }
    float lift = std::sin(theta * float(G_PI) / 180.0f);
    shade(s, theta < 90 ? &right : &left, 0.3f * lift);  // shadow cast on the page the leaf is over
    gtk_snapshot_save(s);
    gtk_snapshot_translate(s, pt(half, H / 2));
    gtk_snapshot_perspective(s, 2 * W);
    gtk_snapshot_rotate_3d(s, -theta, graphene_vec3_y_axis());
    gtk_snapshot_translate(s, pt(-half, -H / 2));
    gtk_snapshot_push_clip(s, &right);
    if (theta < 90) {
      if (early) gtk_snapshot_append_texture(s, early, &r);
    } else if (late) {
      gtk_snapshot_translate(s, pt(half, 0));
      gtk_snapshot_scale(s, -1, 1);
      gtk_snapshot_translate(s, pt(-half, 0));
      gtk_snapshot_append_texture(s, late, &r);
    }
    gtk_snapshot_pop(s);
    shade(s, &right, 0.28f * lift);
    gtk_snapshot_restore(s);
  } else {
    // 3D flip about the left (spine) edge. Forward: the current page turns away over a static next
    // page. Back: the previous page turns in over the static current page.
    bool fwd = v->dir > 0;
    GdkTexture* under = fwd ? v->other : v->cur;
    GdkTexture* top = fwd ? v->cur : v->other;
    float open = fwd ? p : 1 - p;  // 0 flat, 1 edge-on
    if (under) gtk_snapshot_append_texture(s, under, &r);
    shade(s, &r, 0.35f * (1 - open));  // shadow cast on the page underneath
    if (top) {
      gtk_snapshot_save(s);
      gtk_snapshot_translate(s, pt(W / 2, H / 2));
      gtk_snapshot_perspective(s, 2 * W);
      gtk_snapshot_translate(s, pt(-W / 2, 0));
      gtk_snapshot_rotate_3d(s, -90.0f * open, graphene_vec3_y_axis());
      gtk_snapshot_translate(s, pt(0, -H / 2));
      gtk_snapshot_append_texture(s, top, &r);
      shade(s, &r, 0.28f * open);  // the turning page darkens as it tilts away from the light
      gtk_snapshot_restore(s);
    }
  }
  gtk_snapshot_pop(s);
  gtk_snapshot_restore(s);
}

void sizeChanged(GtkWidget* w, int width, int height, int) {
  ErPageView* v = ER_PAGE_VIEW(w);
  if (v->widthCb) v->widthCb(width, v->widthData);
  reportSize(v, width, height);
}

void dispose(GObject* o) {
  ErPageView* v = ER_PAGE_VIEW(o);
  stopTick(v);
  g_clear_object(&v->cur);
  g_clear_object(&v->other);
  G_OBJECT_CLASS(er_page_view_parent_class)->dispose(o);
}

}  // namespace

static void er_page_view_class_init(ErPageViewClass* k) {
  GTK_WIDGET_CLASS(k)->snapshot = snapshot;
  GTK_WIDGET_CLASS(k)->size_allocate = sizeChanged;
  G_OBJECT_CLASS(k)->dispose = dispose;
}

static void er_page_view_init(ErPageView* v) {
  v->bg = {1, 1, 1, 1};
  gtk_widget_set_hexpand(GTK_WIDGET(v), TRUE);
  gtk_widget_set_vexpand(GTK_WIDGET(v), TRUE);
  gtk_widget_set_focusable(GTK_WIDGET(v), TRUE);
}

GtkWidget* er_page_view_new(void) { return GTK_WIDGET(g_object_new(ER_TYPE_PAGE_VIEW, nullptr)); }

void er_page_view_set_page(ErPageView* v, GdkTexture* page) {
  endTransition(v, FALSE);
  g_set_object(&v->cur, page);
  gtk_widget_queue_draw(GTK_WIDGET(v));
}

gboolean er_page_view_has_page(ErPageView* v) { return v->cur != nullptr; }

void er_page_view_begin(ErPageView* v, GdkTexture* next, int dir, ErTurnStyle style) {
  endTransition(v, FALSE);
  g_set_object(&v->other, next);
  v->dir = dir >= 0 ? 1 : -1;
  v->style = style;
  v->progress = 0;
  v->begun = TRUE;
  gtk_widget_queue_draw(GTK_WIDGET(v));
}

void er_page_view_set_progress(ErPageView* v, double progress) {
  if (!v->begun || v->animating) return;
  v->progress = std::clamp(progress, 0.0, 1.0);
  gtk_widget_queue_draw(GTK_WIDGET(v));
}

void er_page_view_finish(ErPageView* v, gboolean commit) {
  if (!v->begun) return;
  v->commit = commit;
  v->from = v->progress;
  v->to = commit ? 1 : 0;
  v->t0 = v->last = 0;
  v->slowFrames = 0;
  v->animating = TRUE;
  if (!v->tick) v->tick = gtk_widget_add_tick_callback(GTK_WIDGET(v), onTick, nullptr, nullptr);
}

void er_page_view_complete(ErPageView* v, gboolean commit) {
  if (v->begun) endTransition(v, v->animating ? v->commit : commit);
}

void er_page_view_set_resize_callback(ErPageView* v, ErPageViewResize cb, gpointer data) {
  v->resizeCb = cb;
  v->resizeData = data;
}

void er_page_view_set_width_callback(ErPageView* v, ErPageViewWidth cb, gpointer data) {
  v->widthCb = cb;
  v->widthData = data;
}

void er_page_view_set_spread(ErPageView* v, gboolean spread) { v->spread = spread; }

void er_page_view_set_max_column(ErPageView* v, int width) {
  if (v->maxColumn == width) return;
  v->maxColumn = width;
  int w = gtk_widget_get_width(GTK_WIDGET(v)), h = gtk_widget_get_height(GTK_WIDGET(v));
  if (w > 0 && h > 0) reportSize(v, w, h);
  gtk_widget_queue_draw(GTK_WIDGET(v));
}

int er_page_view_column_x(ErPageView* v) {
  int fullW = gtk_widget_get_width(GTK_WIDGET(v));
  return int((fullW - columnWidth(v, fullW)) / 2);
}

double er_page_view_scale(ErPageView* v) {
#if GTK_CHECK_VERSION(4, 12, 0)
  GtkNative* native = gtk_widget_get_native(GTK_WIDGET(v));
  GdkSurface* surface = native ? gtk_native_get_surface(native) : nullptr;
  if (surface) return gdk_surface_get_scale(surface);
#endif
  return gtk_widget_get_scale_factor(GTK_WIDGET(v));
}

void er_page_view_set_background(ErPageView* v, unsigned rgb) {
  v->bg = {float((rgb >> 16) & 255) / 255, float((rgb >> 8) & 255) / 255, float(rgb & 255) / 255, 1};
  gtk_widget_queue_draw(GTK_WIDGET(v));
}
