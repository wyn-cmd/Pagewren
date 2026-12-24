// SPDX-License-Identifier: GPL-3.0-or-later
// The page widget: shows one page texture and animates turns on the GPU. Rendering a page happens
// elsewhere; this widget only moves two textures around. The frame-clock tick callback exists only
// while a transition runs, so an idle page costs nothing.
#pragma once
#include <gtk/gtk.h>

G_BEGIN_DECLS

#define ER_TYPE_PAGE_VIEW (er_page_view_get_type())
G_DECLARE_FINAL_TYPE(ErPageView, er_page_view, ER, PAGE_VIEW, GtkWidget)

typedef enum { ER_TURN_SLIDE = 0, ER_TURN_FLIP = 1, ER_TURN_NONE = 2 } ErTurnStyle;

GtkWidget* er_page_view_new(void);

// Shows this page now, ending any transition (the texture is referenced, not copied).
void er_page_view_set_page(ErPageView* v, GdkTexture* page);
gboolean er_page_view_has_page(ErPageView* v);

// Starts a transition to `next` at progress 0 without animating (for a finger-following drag).
// dir > 0: forward (the next page comes from the right); dir < 0: back.
void er_page_view_begin(ErPageView* v, GdkTexture* next, int dir, ErTurnStyle style);
void er_page_view_set_progress(ErPageView* v, double progress);  // 0..1, only after begin
// Animates from the current progress to the end (commit) or back to the start (cancel).
void er_page_view_finish(ErPageView* v, gboolean commit);
// Snaps a begun transition to its end state at once (a running animation keeps its own direction).
void er_page_view_complete(ErPageView* v, gboolean commit);

// Whether the textures are two facing pages. A flip then turns the right-hand page about the spine.
void er_page_view_set_spread(ErPageView* v, gboolean spread);

// The page is a column centred in the widget and at most this wide (logical px); 0 means full width.
// The resize callback reports the column size, so widening or narrowing the widget around a column
// that keeps its size reports nothing. Changing the cap may report a new size.
void er_page_view_set_max_column(ErPageView* v, int width);
// Left edge of the column in widget coordinates (logical px): subtract it from a pointer x to get a
// position in the page image.
int er_page_view_column_x(ErPageView* v);
// Device pixels per logical pixel, fractional where the desktop scales by a fraction (1.25, not 2).
// Page textures are rendered at this scale so each texel lands on one screen pixel.
double er_page_view_scale(ErPageView* v);
// Colour of the space beside the column.
void er_page_view_set_background(ErPageView* v, unsigned rgb);

// Called with the full widget width (logical px) whenever the widget is resized, before the column
// size is reported. The reader uses it to choose between one page and a two-page spread.
typedef void (*ErPageViewWidth)(int width, gpointer data);
void er_page_view_set_width_callback(ErPageView* v, ErPageViewWidth cb, gpointer data);

// Called with the column size (logical px) whenever it changes.
typedef void (*ErPageViewResize)(int width, int height, gpointer data);
void er_page_view_set_resize_callback(ErPageView* v, ErPageViewResize cb, gpointer data);

G_END_DECLS
