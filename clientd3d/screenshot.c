// Meridian 59, Copyright 1994-2026 Andrew Kirmse and Chris Kirmse.
// All rights reserved.
//
// This software is distributed under a license that is described in
// the LICENSE file that accompanies it.
//
// Meridian is a registered trademark.
#include "client.h"
#include <filesystem>
#include <utility>

// Folder the screenshots are saved in, inside the game's folder.
static constexpr char SCREENSHOT_DIR[] = "screenshots";

// Set when the player asks for a screenshot, and cleared when a renderer takes the request.
static bool gScreenshotRequested = false;

void ScreenshotRequest()
{
   gScreenshotRequested = true;
   // The view is only redrawn when something changes, so without this a request could wait until
   // something moved.
   RedrawAll();
}

bool ScreenshotTakeRequest()
{
   return std::exchange(gScreenshotRequested, false);
}

// Writes the pixels, in the format ScreenshotSave describes, to a PNG file. Returns false if the
// file couldn't be written.
static bool WritePng(const char *pFilename, const BYTE *pPixels, int width, int height, int pitch)
{
   FILE *pFile = fopen(pFilename, "wb");
   if (pFile == nullptr)
      return false;

   png_structp pPng = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
   png_infop pInfo = (pPng != nullptr) ? png_create_info_struct(pPng) : nullptr;

   // libpng reports an error by jumping back to this setjmp, so this branch also handles any error
   // in the calls below.
   if (pInfo == nullptr || setjmp(png_jmpbuf(pPng)))
   {
      png_destroy_write_struct(&pPng, &pInfo);
      fclose(pFile);
      return false;
   }

   png_init_io(pPng, pFile);
   png_set_IHDR(pPng, pInfo, width, height, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
   png_write_info(pPng, pInfo);

   // The pixels are stored blue, green, red, the reverse of a PNG's order.
   png_set_bgr(pPng);
   // Each pixel's fourth byte is dropped. Neither renderer leaves a real transparency value there
   // (the software renderer's is always zero), so saving it would make the image see-through.
   png_set_filler(pPng, 0, PNG_FILLER_AFTER);

   // Rows can have padding at the end, so each one starts pitch bytes after the one before.
   for (int y = 0; y < height; y++)
      png_write_row(pPng, pPixels + y * pitch);

   png_write_end(pPng, nullptr);
   png_destroy_write_struct(&pPng, &pInfo);
   return fclose(pFile) == 0;
}

void ScreenshotSave(const BYTE *pPixels, int width, int height, int pitch)
{
   // An error here is ignored: if the folder can't be made, writing the file fails and the player
   // is told.
   std::error_code error;
   std::filesystem::create_directory(SCREENSHOT_DIR, error);

   // The file is named after the date and time, down to the millisecond, so screenshots never
   // overwrite each other. The renderer's name is added so captures of the same spot from each
   // renderer can be paired.
   const char *pRenderer = D3DRenderIsEnabled() ? "hardware" : "software";
   SYSTEMTIME time;
   GetLocalTime(&time);
   char filename[MAX_PATH];
   snprintf(filename, sizeof(filename), "%s\\%04d%02d%02d-%02d%02d%02d-%03d-%s.png", SCREENSHOT_DIR,
            time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond,
            time.wMilliseconds, pRenderer);

   if (WritePng(filename, pPixels, width, height, pitch))
      GameMessagePrintf(GetString(hInst, IDS_SCREENSHOTSAVED), filename);
   else
      GameMessagePrintf(GetString(hInst, IDS_CANTWRITEFILE), filename);
}

void ScreenshotFailed()
{
   GameMessage(GetString(hInst, IDS_SCREENSHOTFAILED));
}
