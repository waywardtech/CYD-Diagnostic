#pragma once
#include <Arduino.h>

#include "state.h"

// All drawing. Nothing here parses or mutates instrument state; the one
// exception is the scroll offset, which the paging helpers own.

void uiBegin();

// Repaints the current view from scratch. Call on any view or selection change.
// Allocates the off-screen tile surface. Call once, after lcd.init().
void uiBeginGraphics();

void uiRender();

// The schematic tile: which slot it occupies, and the slow rotation that
// makes it worth looking at.
bool uiWireframeTile(int index);
int uiSchematicSlotIndex();
bool uiSchematicVisible();
bool uiPagerHit(int x, int y);
void uiNextDashboardPage();
void uiDashboardPage(int& page, int& count);
void uiAdvanceWireframe();
void uiRefreshSchematic();

// Repaints only the values that move, without clearing the screen. This is
// what keeps a 1 Hz update from strobing the whole panel.
void uiRefreshValues();

// Redraw the current view without wiping the whole panel: only the data
// field is cleared, so the header and nav do not flash.
void uiRepaint();

// Advance and redraw the schematic tile alone.
void uiRefreshWireframe();

// Whether a command row is live, asked by both the renderer and the router.
bool uiMenuRowEnabled(int row);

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
bool uiSetupOffered();
void uiProbeBusy(const char* message);

// Network survey. uiRefreshNetworkView() redraws only what changed while a
// survey is running; the rest of the screen is left alone.
void uiRefreshNetworkView();

// Setup screen. Redraws only what changed while a computer joins the setup
// network and fetches the installer; returns true when the whole screen has
// to be drawn again (the network came up or went down).
bool uiInstallNeedsRender();
void uiRefreshInstallView();

// Diagnostics list filter: show only warn/fail rows.
void uiToggleProblemFilter();
bool uiProblemFilter();

// Labels for the four nav buttons in the current view. Returns the count.
int uiNavLabels(const char* labels[4], uint16_t colours[4]);
