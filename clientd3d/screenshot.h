// Meridian 59, Copyright 1994-2026 Andrew Kirmse and Chris Kirmse.
// All rights reserved.
//
// This software is distributed under a license that is described in
// the LICENSE file that accompanies it.
//
// Meridian is a registered trademark.
//
// Screenshots of the 3D view, saved as PNG files in a "screenshots" folder under the current
// directory.
//
#ifndef _SCREENSHOT_H
#define _SCREENSHOT_H

// Asks for a screenshot of the 3D view. It is saved the next time the view is drawn, which is
// on the next frame.
void ScreenshotRequest();

// If a screenshot was requested, saves the view and tells the player the result; otherwise does
// nothing.
//   ScreenshotSaveIfRequestedFromDC: hdc holds the view, with its top left at (0, 0) and width by height
//   pixels.
//   ScreenshotSaveIfRequestedFromD3D: the view is in the Direct3D back buffer. width and height are the
//   size the view is shown at in the window.
void ScreenshotSaveIfRequestedFromDC(HDC hdc, int width, int height);
void ScreenshotSaveIfRequestedFromD3D(int width, int height);

#endif   /* #ifndef _SCREENSHOT_H */
