// Meridian 59, Copyright 1994-2026 Andrew Kirmse and Chris Kirmse.
// All rights reserved.
//
// This software is distributed under a license that is described in
// the LICENSE file that accompanies it.
//
// Meridian is a registered trademark.
//
// Saves the room view to a PNG. A request is only recorded; whichever renderer is active captures
// the view the next time it draws it. The image matches the screen, except that the decorative
// corners are left out.
//
#ifndef _SCREENSHOT_H
#define _SCREENSHOT_H

// Asks for the room view to be saved the next time it is drawn, and makes sure it is drawn.
void ScreenshotRequest();

// Returns true if a screenshot was requested, and clears the request. After a true result the
// caller must capture the view.
bool ScreenshotTakeRequest();

// Writes an image to a new PNG in the screenshots folder, then tells the player the file's name,
// or that it couldn't be written.
//   pPixels: 4 bytes per pixel, in the order blue, green, red, unused, starting with the top row.
//   width, height: the image size, in pixels.
//   pitch: the number of bytes from the start of one row to the start of the next.
void ScreenshotSave(const BYTE *pPixels, int width, int height, int pitch);

// Tells the player that the view couldn't be captured.
void ScreenshotFailed();

#endif   /* #ifndef _SCREENSHOT_H */
