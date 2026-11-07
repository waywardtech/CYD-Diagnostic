#pragma once
#include <Arduino.h>

#include "state.h"

// All drawing. Nothing here parses or mutates instrument state; the one
// exception is the scroll offset, which the paging helpers own.

void uiBegin();

// Repaints the current view from scratch. Call on any view or selection change.
void uiRender();

// Repaints only the values that move, without clearing the screen. This is
// what keeps a 1 Hz update from strobing the whole panel.
void uiRefreshValues();

void uiBoot(const char* phase, int percent);

// Hit testing -------------------------------------------------------------
// Which of the four bottom buttons was pressed, or -1.
int uiNavHit(int x, int y);
// Which list row was pressed, or -1. `rows` is the number drawn.
int uiRowHit(int y, int top, int rowHeight, int rows);
// Which dashboard tile was pressed, or -1.
int uiTileHit(int x, int y);
// The metric a dashboard tile shows.
Metric uiTileMetric(int index);

// Paging ------------------------------------------------------------------
int uiRowsPerPage(int rowHeight);
// Top of the scrolling list in the current view. The diagnostics screen gives
// its first 16 px to the verdict bar, so this is not always CONTENT_Y -- both
// the renderer and the touch router in main.cpp read it.
int uiListTop();
// Index of the first list item currently drawn (the scroll position).
int uiFirstVisibleRow();
void uiScroll(int delta, int itemCount, int rowHeight);
void uiResetScroll();

// Port probe ---------------------------------------------------------------
// True once the panel has waited long enough with no host for the probe to be
// worth offering; the dashboard subtitle becomes that offer and a touch
// target. uiProbeBusy() paints a one-line overlay during the blocking
// actions, so a second of autobaud sampling does not look like a hang.
bool uiProbeOffered();
void uiProbeBusy(const char* message);

// Diagnostics list filter: show only warn/fail rows.
void uiToggleProblemFilter();
bool uiProblemFilter();

// Labels for the four nav buttons in the current view. Returns the count.
int uiNavLabels(const char* labels[4], uint16_t colours[4]);
