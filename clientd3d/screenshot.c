// Meridian 59, Copyright 1994-2026 Andrew Kirmse and Chris Kirmse.
// All rights reserved.
//
// This software is distributed under a license that is described in
// the LICENSE file that accompanies it.
//
// Meridian is a registered trademark.
#include "client.h"
#include <filesystem>
#include <format>
#include <memory>
#include <vector>

// Folder screenshots are saved in, relative to the current directory.
static constexpr char SCREENSHOT_DIR[] = "screenshots";

// Set when the player asks for a screenshot, and cleared when the view is next drawn.
static bool gScreenshotRequested = false;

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

static bool WritePng(const char *pFilename, const BYTE *pPixels, int width, int height, int pitch);
static void SavePixels(const BYTE *pPixels, int width, int height, int pitch);
static void ReportFailure();
static SurfacePtr CopyD3DView(int width, int height);

void ScreenshotRequest()
{
   gScreenshotRequested = true;
   // The view is only redrawn when something changes, so without this a request could wait until
   // something moved.
   RedrawAll();
}

void ScreenshotSaveIfRequestedFromDC(HDC hdc, int width, int height)
{
   if (!gScreenshotRequested)
      return;

   gScreenshotRequested = false;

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

void ScreenshotSaveIfRequestedFromD3D(int width, int height)
{
   if (!gScreenshotRequested)
      return;

   gScreenshotRequested = false;

   const SurfacePtr pView = CopyD3DView(width, height);
   D3DLOCKED_RECT lockedRect;

   if (pView == nullptr || FAILED(pView->LockRect(&lockedRect, nullptr, D3DLOCK_READONLY)))
   {
      ReportFailure();
      return;
   }

   SavePixels(static_cast<const BYTE *>(lockedRect.pBits), width, height, lockedRect.Pitch);
   pView->UnlockRect();
}

// Writes the pixels to a PNG file. Returns false if the file couldn't be written.
//   pPixels: 4 bytes per pixel, in the order blue, green, red, unused, starting with the top row.
//   pitch: the number of bytes from the start of one row to the start of the next.
static bool WritePng(const char *pFilename, const BYTE *pPixels, int width, int height, int pitch)
{
   // The fourth byte isn't a real transparency value in either renderer, so it's dropped rather
   // than saved, which would make the image see-through.
   std::vector<BYTE> bgr(width * height * 3);
   for (int y = 0; y < height; y++)
      for (int x = 0; x < width; x++)
         memcpy(&bgr[(y * width + x) * 3], pPixels + y * pitch + x * 4, 3);

   png_image image = {.version = PNG_IMAGE_VERSION, .width = static_cast<png_uint_32>(width),
                      .height = static_cast<png_uint_32>(height), .format = PNG_FORMAT_BGR};
   return png_image_write_to_file(&image, pFilename, 0, bgr.data(), 0, nullptr) != 0;
}

// Saves the pixels to a new PNG file in the screenshots folder and tells the player the file's 
// full path, or that it couldn't be written.
static void SavePixels(const BYTE *pPixels, int width, int height, int pitch)
{
   std::error_code error;

   const std::filesystem::path screenshotsFolder = std::filesystem::absolute(SCREENSHOT_DIR, error);

   std::filesystem::create_directory(screenshotsFolder, error);
   if (error)
   {
      GameMessagePrintf(GetString(hInst, IDS_CANTWRITEFILE), screenshotsFolder.string().c_str());
      return;
   }

   const char *pRenderer = D3DRenderIsEnabled() ? "hardware" : "software";
   SYSTEMTIME time;
   GetLocalTime(&time);

   const std::string filename = std::format("{:04}{:02}{:02}-{:02}{:02}{:02}-{:03}-{}.png",
      time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond,
      time.wMilliseconds, pRenderer);
   const std::string fullName = (screenshotsFolder / filename).string();

   if (WritePng(fullName.c_str(), pPixels, width, height, pitch))
      GameMessagePrintf(GetString(hInst, IDS_SCREENSHOTSAVED), fullName.c_str());
   else
      GameMessagePrintf(GetString(hInst, IDS_CANTWRITEFILE), fullName.c_str());
}

static void ReportFailure()
{
   GameMessage(GetString(hInst, IDS_SCREENSHOTFAILED));
}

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
