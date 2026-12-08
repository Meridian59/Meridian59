// Meridian 59, Copyright 1994-2026 Andrew Kirmse and Chris Kirmse.
// All rights reserved.
//
// This software is distributed under a license that is described in
// the LICENSE file that accompanies it.
//
// Meridian is a registered trademark.
#include "client.h"
#include <filesystem>
#include <memory>
#include <utility>

// Folder screenshots are saved in, relative to the current directory.
static constexpr char SCREENSHOT_DIR[] = "screenshots";

// Set when the player asks for a screenshot, and cleared when the view is next drawn.
static bool gScreenshotRequested = false;

void ScreenshotRequest()
{
   gScreenshotRequested = true;
   // The view is only redrawn when something changes, so without this a request could wait until
   // something moved.
   RedrawAll();
}

// Writes the pixels to a PNG file. Returns false if the file couldn't be written.
//   pPixels: 4 bytes per pixel, in the order blue, green, red, unused, starting with the top row.
//   pitch: the number of bytes from the start of one row to the start of the next.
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

// Saves the pixels, in the format WritePng takes, to a new file in the screenshots folder and tells
// the player the file's full path, or that it couldn't be written.
static void SavePixels(const BYTE *pPixels, int width, int height, int pitch)
{
   // An error here is ignored: if the folder can't be made, writing the file fails and the player
   // is told.
   std::error_code error;
   std::filesystem::create_directory(SCREENSHOT_DIR, error);

   // The file is named after the date and time, down to the millisecond, so screenshots never
   // overwrite each other. The renderer's name is added so screenshots of the same spot from each
   // renderer can be paired.
   const char *pRenderer = D3DRenderIsEnabled() ? "hardware" : "software";
   SYSTEMTIME time;
   GetLocalTime(&time);
   char filename[MAX_PATH];
   snprintf(filename, sizeof(filename), "%s\\%04d%02d%02d-%02d%02d%02d-%03d-%s.png", SCREENSHOT_DIR,
            time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond,
            time.wMilliseconds, pRenderer);

   // The folder is relative to the current directory, which depends on how the client was started,
   // so the player is shown the full path. If it can't be worked out, the relative one still works.
   const std::filesystem::path fullPath = std::filesystem::absolute(filename, error);
   const std::string fullName = error ? filename : fullPath.string();

   if (WritePng(fullName.c_str(), pPixels, width, height, pitch))
      GameMessagePrintf(GetString(hInst, IDS_SCREENSHOTSAVED), fullName.c_str());
   else
      GameMessagePrintf(GetString(hInst, IDS_CANTWRITEFILE), fullName.c_str());
}

static void ReportFailure()
{
   GameMessage(GetString(hInst, IDS_SCREENSHOTFAILED));
}

void ScreenshotSaveFromDC(HDC hdc, int width, int height)
{
   if (!std::exchange(gScreenshotRequested, false))
      return;

   // Describe a 32-bit color bitmap the size of the view.
   const BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
                                          .biWidth = width,
                                          .biHeight = -height,
                                          .biPlanes = 1,
                                          .biBitCount = 32,
                                          .biCompression = BI_RGB}};

   void *pBits = nullptr;
   HBITMAP hBitmap = CreateDIBSection(hdc, &info, DIB_RGB_COLORS, &pBits, nullptr, 0);
   if (hBitmap == nullptr)
   {
      ReportFailure();
      return;
   }

   // Copy the view into the bitmap. The software renderer's view is stored as palette numbers, and
   // Windows turns each one into a color as it copies.
   HDC hCopyDC = CreateCompatibleDC(hdc);
   HGDIOBJ hOldBitmap = SelectObject(hCopyDC, hBitmap);
   BitBlt(hCopyDC, 0, 0, width, height, hdc, 0, 0, SRCCOPY);

   // Windows may still be copying in the background; wait for it before reading the pixels.
   GdiFlush();

   SavePixels(static_cast<const BYTE *>(pBits), width, height, width * sizeof(RGBQUAD));

   SelectObject(hCopyDC, hOldBitmap);
   DeleteDC(hCopyDC);
   DeleteObject(hBitmap);
}

// Releases a Direct3D surface when it goes out of scope. Every surface Direct3D hands out must be
// given back with Release(), or its graphics memory leaks. Holding surfaces in a SurfacePtr means
// a function can return at any point and each surface it created so far is released for it.
struct SurfaceReleaser
{
   void operator()(IDirect3DSurface9 *pSurface) const
   {
      pSurface->Release();
   }
};
using SurfacePtr = std::unique_ptr<IDirect3DSurface9, SurfaceReleaser>;

// Returns a copy of the hardware renderer's view, stretched to width by height pixels, that can be
// locked to read its pixels, or nullptr if any step fails. The view is drawn into an off-screen
// image (the back buffer) whose size is set by the renderer, not the window, and that image is
// stretched to fit the window when it is shown. The copy is stretched the same way, so it matches
// what the player sees.
static SurfacePtr CopyD3DView(int width, int height)
{
   IDirect3DSurface9 *pSurface = nullptr;

   if (FAILED(gpD3DDevice->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &pSurface)))
      return nullptr;

   const SurfacePtr pBackBuffer(pSurface);

   D3DSURFACE_DESC desc;

   if (FAILED(pBackBuffer->GetDesc(&desc)))
      return nullptr;

   // With anti-aliasing on, the back buffer keeps several color samples for each pixel, and can't
   // be read directly. Blend them into an ordinary image of the same size.
   if (FAILED(gpD3DDevice->CreateRenderTarget(desc.Width, desc.Height, desc.Format,
         D3DMULTISAMPLE_NONE, 0, FALSE, &pSurface, nullptr)))
      return nullptr;

   const SurfacePtr pResolved(pSurface);

   if (FAILED(gpD3DDevice->StretchRect(pBackBuffer.get(), nullptr, pResolved.get(), nullptr, D3DTEXF_NONE)))
      return nullptr;

   // Stretch that image to the size of the view in the window. The result is made lockable so its
   // pixels can be read; that can be slower on some graphics cards, which doesn't matter for a
   // single image.
   if (FAILED(gpD3DDevice->CreateRenderTarget(width, height, desc.Format,
         D3DMULTISAMPLE_NONE, 0, TRUE, &pSurface, nullptr)))
      return nullptr;

   SurfacePtr pScaled(pSurface);

   if (FAILED(gpD3DDevice->StretchRect(pResolved.get(), nullptr, pScaled.get(), nullptr, D3DTEXF_LINEAR)))
      return nullptr;

   return pScaled;
}

void ScreenshotSaveFromD3D(int width, int height)
{
   if (!std::exchange(gScreenshotRequested, false))
      return;

   const SurfacePtr pView = CopyD3DView(width, height);
   D3DLOCKED_RECT locked;

   if (pView == nullptr || FAILED(pView->LockRect(&locked, nullptr, D3DLOCK_READONLY)))
   {
      ReportFailure();
      return;
   }

   SavePixels(static_cast<const BYTE *>(locked.pBits), width, height, locked.Pitch);
   pView->UnlockRect();
}
