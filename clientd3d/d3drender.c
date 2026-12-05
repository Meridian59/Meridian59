// Meridian 59, Copyright 1994-2026 Andrew Kirmse and Chris Kirmse.
// All rights reserved.
//
// This software is distributed under a license that is described in
// the LICENSE file that accompanies it.
//
// Meridian is a registered trademark.
#include "client.h"
#include <memory>

static constexpr int TEX_CACHE_MAX_WALLMASK = 2000000;
static constexpr int TEX_CACHE_MAX_EFFECT = 1000000;
static constexpr int TEX_CACHE_MAX_PARTICLE = 1000000;

// Pool of textures used for off-screen rendering (drawing to memory instead of on screen).
// These are used for intermediate passes for things like dynamic lighting.
static constexpr int MAX_RENDER_TARGET_POOL = 16;

// Geometry constants for rendering a quad as a triangular strip.
static constexpr int TRI_STRIP_INDICES  = 4;
static constexpr int TRI_STRIP_VERTICES = 4;
static constexpr int TRI_STRIP_PRIMITIVES = TRI_STRIP_VERTICES - 2;
static constexpr int TRI_STRIP_INDICES_PATTERN[] = {1, 2, 0, 3};

///////////////
// Variables //
///////////////
d3d_render_packet_new	*gpPacket;

IDirect3DTexture9*		gpNoLookThrough;
IDirect3DTexture9*		gpBackBufferTex[MAX_RENDER_TARGET_POOL];
IDirect3DTexture9*		gpBackBufferTexFull;
IDirect3DTexture9*		gpViewElements[NUM_VIEW_ELEMENTS];

D3DVIEWPORT9			gViewport;

d3d_render_cache_system	gObjectCacheSystem;
d3d_render_cache_system	gWorldCacheSystem;
d3d_render_cache_system	gLMapCacheSystem;
d3d_render_cache_system	gLMapCacheSystemMoving;
d3d_render_cache_system	gWorldCacheSystemStatic;
d3d_render_cache_system	gLMapCacheSystemStatic;
d3d_render_cache_system	gWallMaskCacheSystem;
d3d_render_cache_system	gEffectCacheSystem;
d3d_render_cache_system	gParticleCacheSystem;

d_light_cache			gDLightCache;
d_light_cache			gDLightCacheDynamic;
d_light_cache			gDLightCacheFlicker;

d3d_render_pool_new		gObjectPool;
d3d_render_pool_new		gWorldPool;
d3d_render_pool_new		gLMapPool;
d3d_render_pool_new		gWorldPoolStatic;
d3d_render_pool_new		gLMapPoolStatic;
d3d_render_pool_new		gWallMaskPool;
d3d_render_pool_new		gEffectPool;
d3d_render_pool_new		gParticlePool;

custom_xyz				playerOldPos;
custom_xyz				playerDeltaPos;

font_3d					gFont;

RECT					gD3DRect;
int						gNumObjects;

// Tracks total DrawPrimitive calls per frame.
int						gNumDPCalls;

static PALETTEENTRY		gPalette[NUM_COLORS];

static unsigned int		gFrame;

// The size of the main full size render buffer and also a smaller buffer for effects.
// The smaller buffer is used for effects that don't need full resolution.
// As per the original specification, the smaller buffer is 1/4 the size of the full buffer.
int						gFullTextureSize;
int						gSmallTextureSize;

int 					d3dRenderTextureThreshold;

// Basic layout: Position and diffuse color.  Used for simple geometry and UI.
IDirect3DVertexDeclaration9* g_pVertexDecl_PosColor;
// Standard layout: Position, color, and one UV. Used for most world textures, sprites, and particles.
IDirect3DVertexDeclaration9* g_pVertexDecl_PosColorTex1;
// Multi-textured layout: Position, color, and two UVs. Used for lightmapped surfaces.
IDirect3DVertexDeclaration9* g_pVertexDecl_PosColorTex2;

int						gD3DRedrawAll;
bool 					gWireframe;

// Transformation matrices for the current frame's pipeline.
static D3DMATRIX view, mat, rot, trans, proj;

///////////////////////////
// External Dependencies //
///////////////////////////

// Defined in graphics.c
// Main client windows current viewport area
extern int main_viewport_width;
extern int main_viewport_height;

// Defined in d3ddriver.c
extern d3d_driver_profile gD3DDriverProfile;

// Defined in palette.c
extern Color base_palette[NUM_COLORS];

extern long				viewer_height;
extern ObjectRange		visible_objects[];    /* Where objects are on screen */
extern int				num_visible_objects;
extern DrawItem			drawdata[];
extern long				nitems;
extern int				sector_depths[];
extern BYTE				*gBits;
extern BYTE				*gBufferBits;
extern ViewElement		ViewElements[];
extern HDC				gBitsDC;

extern void UpdateRoom3D(room_type *room, Draw3DParams *params);

/////////////////////////
// Internal Prototypes //
/////////////////////////
void D3DRenderPacketInit(d3d_render_packet_new *pPacket);
void D3DRenderChunkInit(d3d_render_chunk_new *pChunk);
void D3DRenderViewElementsDraw(d3d_render_pool_new *pPool);

/////////////////////////////
// Internal Implementation //
/////////////////////////////
static RECT GetScreenRect()
{
	// RECT struct is set in this order: Left -> Top -> Right -> Bottom
	return {0, 0, gScreenWidth, gScreenHeight};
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

// Returns a copy of the hardware renderer's view that can be locked to read its pixels, or nullptr
// if any step fails. The view is drawn into an off-screen image (the back buffer) whose size is
// set by the renderer, not the window, and that image is stretched to fit the window when it is
// shown. The copy is stretched the same way, so it matches what the player sees. viewWidth and
// viewHeight are the size of the view in the window, in pixels.
static SurfacePtr CopyView(int viewWidth, int viewHeight)
{
	IDirect3DSurface9 *pSurface = nullptr;

	if (FAILED(gpD3DDevice->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &pSurface)))
		return nullptr;

	const SurfacePtr pBackBuffer(pSurface);

	D3DSURFACE_DESC desc;

	if (FAILED(pBackBuffer->GetDesc(&desc)))
		return nullptr;

	// With anti-aliasing on, the back buffer keeps several color samples for each pixel, and can't be
	// read directly. Blend them into an ordinary image of the same size.
	if (FAILED(gpD3DDevice->CreateRenderTarget(desc.Width, desc.Height, desc.Format,
			D3DMULTISAMPLE_NONE, 0, FALSE, &pSurface, nullptr)))
		return nullptr;

	const SurfacePtr pResolved(pSurface);

	if (FAILED(gpD3DDevice->StretchRect(pBackBuffer.get(), nullptr, pResolved.get(), nullptr, D3DTEXF_NONE)))
		return nullptr;

	// Stretch that image to the size of the view in the window. The result is made lockable so its
	// pixels can be read; that can be slower on some graphics cards, which doesn't matter for a
	// single image.
	if (FAILED(gpD3DDevice->CreateRenderTarget(viewWidth, viewHeight, desc.Format,
			D3DMULTISAMPLE_NONE, 0, TRUE, &pSurface, nullptr)))
		return nullptr;

	SurfacePtr pScaled(pSurface);

	if (FAILED(gpD3DDevice->StretchRect(pResolved.get(), nullptr, pScaled.get(), nullptr, D3DTEXF_LINEAR)))
		return nullptr;

	return pScaled;
}

// Saves the view to a PNG if a screenshot was requested.
static void CaptureRequestedView()
{
	if (!ScreenshotTakeRequest())
		return;

	const int viewWidth = gD3DRect.right - gD3DRect.left;
	const int viewHeight = gD3DRect.bottom - gD3DRect.top;
	const SurfacePtr pView = CopyView(viewWidth, viewHeight);
	D3DLOCKED_RECT locked;

	if (pView == nullptr || FAILED(pView->LockRect(&locked, nullptr, D3DLOCK_READONLY)))
	{
		ScreenshotFailed();
		return;
	}

	ScreenshotSave(static_cast<const BYTE *>(locked.pBits), viewWidth, viewHeight, locked.Pitch);
	pView->UnlockRect();
}

static void D3DRenderPoolInit(d3d_render_pool_new *pPool, int size, int packetSize)
{
	pPool->size = size;
	pPool->curPacket = 0;

	auto pPacket = reinterpret_cast<d3d_render_packet_new*>(malloc(sizeof(d3d_render_packet_new) * size));
	assert(pPacket);
	pPool->renderPacketList = list_create(pPacket);
	pPool->packetSize = packetSize;

	D3DRenderPoolReset(pPool, nullptr);

	for (auto i = 0u; i < pPool->size; i++)
	{
		pPacket->size = packetSize;
	}
}

static void D3DRenderPoolShutdown(d3d_render_pool_new *pPool)
{
	list_destroy(pPool->renderPacketList);
	memset(pPool, 0, sizeof(d3d_render_pool_new));
}

static void D3DRenderPacketInit(d3d_render_packet_new *pPacket)
{
	pPacket->curChunk = 0;
	pPacket->effect = 0;
	pPacket->flags = 0;
	pPacket->pDib = nullptr;
	pPacket->pMaterialFctn = nullptr;
	pPacket->pTexture = nullptr;
	pPacket->xLat0 = 0;
	pPacket->xLat1 = 0;
}

static void D3DRenderChunkInit(d3d_render_chunk_new *pChunk)
{
	pChunk->curIndex = 0;
	pChunk->drawn = 0;
	pChunk->flags = 0;
	pChunk->zBias = 0;
	pChunk->isTargeted = FALSE;
	pChunk->isGlowing = false;
	pChunk->numIndices = 0;
	pChunk->xLat0 = 0;
	pChunk->xLat1 = 0;
	pChunk->pSector = nullptr;
	pChunk->pSectorNeg = nullptr;
	pChunk->pSectorPos = nullptr;
	pChunk->pSideDef = nullptr;
	pChunk->pMaterialFctn = nullptr;
	pChunk->pRenderCache = nullptr;
}

static void D3DRenderViewElementsDraw(d3d_render_pool_new *pPool)
{
	auto screenW = static_cast<float>(gD3DRect.right - gD3DRect.left) / static_cast<float>(gScreenWidth);
	auto screenH = static_cast<float>(gD3DRect.bottom - gD3DRect.top) / static_cast<float>(gScreenHeight);

	// Render view elements (such as the main viewport yellow ui corners).
	int offset = (GetFocus() == hMain) ? 4 : 0;

	// 0 = top-left
	// 1 = top-right
	// 2 = bottom-left
	// 3 = bottom-right
	static constexpr int NUM_CORNERS = 4;
	for (int i = 0; i < NUM_CORNERS; ++i)
	{
		float width = static_cast<float>(ViewElements[i + offset].width) / screenW;
		float height = static_cast<float>(ViewElements[i + offset].height) / screenH;
		
		float left, right, top, bottom;
	  
		if (i % 2 == 0)  // left side
		{
			left = D3DRENDER_SCREEN_TO_CLIP_X(0, gScreenWidth);
			right = D3DRENDER_SCREEN_TO_CLIP_X(width, gScreenWidth);
		}
		else  // right side
		{
			left = D3DRENDER_SCREEN_TO_CLIP_X(gScreenWidth - width, gScreenWidth);
			right = D3DRENDER_SCREEN_TO_CLIP_X(gScreenWidth, gScreenWidth);
		}

		if (i < 2)  // top side
		{
			top = D3DRENDER_SCREEN_TO_CLIP_Y(0, gScreenHeight);
			bottom = D3DRENDER_SCREEN_TO_CLIP_Y(height, gScreenHeight);
		}
		else  // bottom side
		{
			top = D3DRENDER_SCREEN_TO_CLIP_Y(gScreenHeight - height, gScreenHeight);
			bottom = D3DRENDER_SCREEN_TO_CLIP_Y(gScreenHeight, gScreenHeight);
		}

		auto *pPacket = D3DRenderPacketNew(pPool);
		pPacket->pDib = nullptr;
		pPacket->pTexture = gpViewElements[i + offset];
		pPacket->xLat0 = 0;
		pPacket->xLat1 = 0;
		pPacket->effect = 0;
		pPacket->size = pPool->packetSize;

		auto *pChunk = D3DRenderChunkNew(pPacket);
		pChunk->flags = 0;
		pChunk->numIndices = TRI_STRIP_INDICES;
		pChunk->numVertices = TRI_STRIP_VERTICES;
		pChunk->numPrimitives = TRI_STRIP_PRIMITIVES;
		pChunk->xLat0 = 0;
		pChunk->xLat1 = 0;

		pPacket->pMaterialFctn = D3DMaterialObjectPacket;
		pChunk->pMaterialFctn = D3DMaterialNone;

		pChunk->xyz[0] = {left, VIEW_ELEMENT_Z, top};
		pChunk->xyz[1] = {left, VIEW_ELEMENT_Z, bottom};	  
		pChunk->xyz[2] = {right, VIEW_ELEMENT_Z, bottom};
		pChunk->xyz[3] = {right, VIEW_ELEMENT_Z, top};	  

		for (auto& color : pChunk->bgra)
		{
			color = {255, 255, 255, 255}; // Solid white (no tinting)
		}

		// Half-pixel offset to prevent texture bleeding.
		static constexpr float foffset = 1.0f / 64.0f;
		pChunk->st0[0] = {foffset, foffset};
		pChunk->st0[1] = {foffset, (1.0f - foffset)};
		pChunk->st0[2] = {(1.0f - foffset), (1.0f - foffset)};
		pChunk->st0[3] = {(1.0f - foffset), foffset};
		
		for (int i = 0; i < TRI_STRIP_INDICES; i++)
		{
			pChunk->indices[i] = TRI_STRIP_INDICES_PATTERN[i];
		}
	}
}

//////////////////////
// Public Functions //
//////////////////////
int D3DRenderIsEnabled(void)
{
	return gD3DEnabled;
}

void SetZBias(int z_bias)
{
   float bias = z_bias * -0.00001f;
   gpD3DDevice->SetRenderState(D3DRS_DEPTHBIAS, std::bit_cast<DWORD>(bias));
}

int DistanceGet(int x, int y)
{
	return static_cast<int>(sqrtf(static_cast<float>(x * x + y * y)));
}

// Helper function to determine if an object should be rendered in the current pass based on transparency.
bool ShouldRenderInCurrentPass(bool transparent_pass, bool isTransparent)
{
	return transparent_pass == isTransparent;
}

// Defines field of views
float FovHorizontal(long width)
{
	static constexpr float HORIZONTAL_TUNING_FACTOR  = (-PI / 3.78f);
	return (width / static_cast<float>(main_viewport_width)) * HORIZONTAL_TUNING_FACTOR ;
}

float FovVertical(long height)
{
	static constexpr float VERTICAL_TUNING_FACTOR = (PI / 5.88f);
	return (height / static_cast<float>(main_viewport_height)) * VERTICAL_TUNING_FACTOR;
}

// Retrieve the threshold value for determining whether to round up the dimensions of a texture.
int getD3dRenderThreshold()
{
	return d3dRenderTextureThreshold;
}

bool isManagedTexturesEnabled()
{
    return gD3DDriverProfile.bManagedTextures;
}

bool isFogEnabled()
{
	return gD3DDriverProfile.bFogEnable;
}

void setWireframeMode(bool isEnabled)
{
	gWireframe = isEnabled;
}

bool isWireframeMode()
{
	return gWireframe;
}

const font_3d& getFont3d()
{
	return gFont;
}

const IDirect3DTexture9* getBackBufferTextureZero()
{
	return gpBackBufferTex[0];
}

PALETTEENTRY* getPalette()
{
    return gPalette;
}

const Color(&getBasePalette())[NUM_COLORS]
{
	return base_palette;
}

/************************************************************************************
*
*  Initializes Direct3d
*  - Creates D3D object, D3DDevice object, sets up buffers
*
************************************************************************************/
HRESULT D3DRenderInit(HWND hWnd)
{
	if ((gpD3D = Direct3DCreate9(D3D_SDK_VERSION)) == nullptr)
		return E_FAIL;

	gD3DEnabled = D3DDriverProfileInit();
	if (!gD3DEnabled)
		return E_FAIL;

	gFrame = 0;

	// Initializes D3D viewport to match current screen dimensions.
	// Defines screen dimensions (X, Y, Width, Height) and depth range (MinZ, MaxZ).
	gViewport = {0, 0, static_cast<DWORD>(gScreenWidth), static_cast<DWORD>(gScreenHeight), 0.0f, 1.0f};

	gpD3DDevice->SetViewport(&gViewport);

	gpD3DDevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);

	gpD3DDevice->SetRenderState(D3DRS_LIGHTING, FALSE);
	gpD3DDevice->SetRenderState(D3DRS_CLIPPING, FALSE);
	gpD3DDevice->SetRenderState(D3DRS_ZENABLE, TRUE);
	gpD3DDevice->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
	gpD3DDevice->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
	gpD3DDevice->SetRenderState(D3DRS_DITHERENABLE, FALSE);
	gpD3DDevice->SetRenderState(D3DRS_STENCILENABLE, FALSE);
	gpD3DDevice->SetRenderState(D3DRS_ALPHAREF, TEMP_ALPHA_REF);
	gpD3DDevice->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
	gpD3DDevice->SetRenderState(D3DRS_LASTPIXEL, TRUE);
	gpD3DDevice->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
	gpD3DDevice->SetRenderState(D3DRS_COLORWRITEENABLE,
		D3DCOLORWRITEENABLE_ALPHA | D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
		D3DCOLORWRITEENABLE_BLUE);

    D3DCacheSystemInit(&gLMapCacheSystem, gD3DDriverProfile.texMemLMapDynamic);
    D3DCacheSystemInit(&gLMapCacheSystemMoving, gD3DDriverProfile.texMemLMapDynamic);
    D3DCacheSystemInit(&gLMapCacheSystemStatic, gD3DDriverProfile.texMemLMapStatic);
    D3DRenderPoolInit(&gLMapPool, POOL_SIZE, PACKET_SIZE);
    D3DRenderPoolInit(&gLMapPoolStatic, POOL_SIZE, PACKET_SIZE);

	D3DCacheSystemInit(&gObjectCacheSystem, gD3DDriverProfile.texMemObjects);
	D3DCacheSystemInit(&gWorldCacheSystem, gD3DDriverProfile.texMemWorldDynamic);
	D3DCacheSystemInit(&gWorldCacheSystemStatic, gD3DDriverProfile.texMemWorldStatic);
	D3DCacheSystemInit(&gWallMaskCacheSystem, TEX_CACHE_MAX_WALLMASK);
	D3DCacheSystemInit(&gEffectCacheSystem, TEX_CACHE_MAX_EFFECT);
	D3DCacheSystemInit(&gParticleCacheSystem, TEX_CACHE_MAX_PARTICLE);

	D3DRenderPoolInit(&gObjectPool, POOL_SIZE, PACKET_SIZE);
	D3DRenderPoolInit(&gWorldPool, POOL_SIZE, PACKET_SIZE);
	D3DRenderPoolInit(&gWorldPoolStatic, POOL_SIZE, PACKET_SIZE);
	D3DRenderPoolInit(&gWallMaskPool, POOL_SIZE / 2, PACKET_SIZE);
	D3DRenderPoolInit(&gEffectPool, POOL_SIZE / 8, PACKET_SIZE);
	D3DRenderPoolInit(&gParticlePool, POOL_SIZE, PACKET_SIZE);

	gWorldPool.pMaterialFctn = &D3DMaterialWorldPool;
	gWorldPoolStatic.pMaterialFctn = &D3DMaterialWorldPool;
	gLMapPool.pMaterialFctn = &D3DMaterialLMapDynamicPool;
	gObjectPool.pMaterialFctn = &D3DMaterialObjectPool;
	gLMapPoolStatic.pMaterialFctn = &D3DMaterialLMapDynamicPool;
	gWallMaskPool.pMaterialFctn = &D3DMaterialWallMaskPool;
	gEffectPool.pMaterialFctn = &D3DMaterialEffectPool;
	gParticlePool.pMaterialFctn = &D3DMaterialParticlePool;

	gpD3DDevice->SetSamplerState(0, D3DSAMP_MAGFILTER, gD3DDriverProfile.magFilter);
	gpD3DDevice->SetSamplerState(0, D3DSAMP_MINFILTER, gD3DDriverProfile.minFilter);
	gpD3DDevice->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
	gpD3DDevice->SetSamplerState(0, D3DSAMP_MAXANISOTROPY, gD3DDriverProfile.maxAnisotropy);

	gpD3DDevice->SetSamplerState(1, D3DSAMP_MAGFILTER, gD3DDriverProfile.magFilter);
	gpD3DDevice->SetSamplerState(1, D3DSAMP_MINFILTER, gD3DDriverProfile.minFilter);
	gpD3DDevice->SetSamplerState(1, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
	gpD3DDevice->SetSamplerState(1, D3DSAMP_MAXANISOTROPY, gD3DDriverProfile.maxAnisotropy);

	/***************************************************************************/
	/*                    VERTEX DECLARATIONS                                  */
	/***************************************************************************/

	// Vertex layout for non-textured geometry.
	static constexpr D3DVERTEXELEMENT9 VERTEX_LAYOUT_POS_COLOR[] = {
		{0, 0, D3DDECLTYPE_FLOAT3,	 D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
		{1, 0, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0},
		D3DDECL_END()
		};

	// Vertex layout for standard texturing.
	static constexpr D3DVERTEXELEMENT9 VERTEX_LAYOUT_POS_COLOR_TEX1[] = {
		{0, 0, D3DDECLTYPE_FLOAT3,	 D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
		{1, 0, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0},
		{2, 0, D3DDECLTYPE_FLOAT2,	 D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
		D3DDECL_END()
		};

	// Vertex layout for multi-texturing (lightmaps).
	static constexpr D3DVERTEXELEMENT9 VERTEX_LAYOUT_POS_COLOR_TEX2[] = {
		{0, 0, D3DDECLTYPE_FLOAT3,	 D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
		{1, 0, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0},
		{2, 0, D3DDECLTYPE_FLOAT2,	 D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
		{3, 0, D3DDECLTYPE_FLOAT2,	 D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1},
		D3DDECL_END()
		};

	gpD3DDevice->CreateVertexDeclaration(VERTEX_LAYOUT_POS_COLOR, &g_pVertexDecl_PosColor);
	gpD3DDevice->CreateVertexDeclaration(VERTEX_LAYOUT_POS_COLOR_TEX1, &g_pVertexDecl_PosColorTex1);
	gpD3DDevice->CreateVertexDeclaration(VERTEX_LAYOUT_POS_COLOR_TEX2, &g_pVertexDecl_PosColorTex2);

	SetZBias(0);
	D3DRenderLMapsBuild();
	ReleaseCapture();

	if (gD3DDriverProfile.bFogEnable)
	{
		static constexpr float start = 0.0f;
		static constexpr float end = 50000.8f;
		gpD3DDevice->SetRenderState(D3DRS_FOGENABLE, TRUE);
		gpD3DDevice->SetRenderState(D3DRS_FOGCOLOR, 0);
		gpD3DDevice->SetRenderState(D3DRS_FOGTABLEMODE, D3DFOG_LINEAR);
		gpD3DDevice->SetRenderState(D3DRS_FOGSTART, std::bit_cast<DWORD>(start));
		gpD3DDevice->SetRenderState(D3DRS_FOGEND, std::bit_cast<DWORD>(end));
	}

	// create framebuffer textures
	for (int i = 0; i < MAX_RENDER_TARGET_POOL; i++)
	{
		gpD3DDevice->CreateTexture(gSmallTextureSize, gSmallTextureSize, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
			D3DPOOL_DEFAULT, &gpBackBufferTex[i], nullptr);
	}

	gpD3DDevice->CreateTexture(gFullTextureSize, gFullTextureSize, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
									D3DPOOL_DEFAULT, &gpBackBufferTexFull, nullptr);

	// A wall texture set not to tile vertically leaves a gap above it, which the no look
	// through pass fills with a quad of its own. That quad has no texture to be drawn with,
	// so it borrows this one; the pass writes depth only, so this texel is never seen.
	gpD3DDevice->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &gpNoLookThrough, nullptr);

	D3DLOCKED_RECT lockedRect;
	gpNoLookThrough->LockRect(0, &lockedRect, nullptr, 0);
	*static_cast<DWORD *>(lockedRect.pBits) = 0;
	gpNoLookThrough->UnlockRect(0);

	/***************************************************************************/
	/*                                FONT                                     */
	/***************************************************************************/

	// This will call D3DRenderFontInit to make sure the font texture is created
	GraphicsResetFont();

	playerOldPos = {0, 0, 0};

	return S_OK;
}

void D3DRenderShutDown(void)
{
	if (gD3DDriverProfile.bSoftwareRenderer)
		return;

	if (config.bDynamicLighting)
	{
		D3DCacheSystemShutdown(&gLMapCacheSystem);
		D3DCacheSystemShutdown(&gLMapCacheSystemMoving);
		D3DCacheSystemShutdown(&gLMapCacheSystemStatic);
		D3DRenderPoolShutdown(&gLMapPool);
		D3DRenderPoolShutdown(&gLMapPoolStatic);
	}

	D3DCacheSystemShutdown(&gObjectCacheSystem);
	D3DCacheSystemShutdown(&gWorldCacheSystem);
	D3DCacheSystemShutdown(&gWorldCacheSystemStatic);
	D3DCacheSystemShutdown(&gWallMaskCacheSystem);
	D3DCacheSystemShutdown(&gEffectCacheSystem);
	D3DCacheSystemShutdown(&gParticleCacheSystem);

	D3DRenderPoolShutdown(&gObjectPool);
	D3DRenderPoolShutdown(&gWorldPool);
	D3DRenderPoolShutdown(&gWorldPoolStatic);
	D3DRenderPoolShutdown(&gWallMaskPool);
	D3DRenderPoolShutdown(&gEffectPool);
	D3DRenderPoolShutdown(&gParticlePool);

	D3DRenderLightsShutdown();
	D3DFxShutdown();

	if (gpNoLookThrough)
	{
		gpNoLookThrough->Release();
		gpNoLookThrough = nullptr;
	}
	if (gpBackBufferTexFull)
	{
		gpBackBufferTexFull->Release();
		gpBackBufferTexFull = nullptr;
	}

	if (gFont.pTexture)
	{
		gFont.pTexture->Release();
		gFont.pTexture = nullptr;
	}

	if (gFont.kerningPairs)
	{
		delete[] gFont.kerningPairs;
		gFont.kerningPairs = nullptr;
	}

	for (int i = 0; i < MAX_RENDER_TARGET_POOL; i++)
	{
		gpBackBufferTex[i]->Release();
		gpBackBufferTex[i] = nullptr;
	}

	D3DRenderSkyBoxShutdown();

	for (int i = 0; i < NUM_VIEW_ELEMENTS; i++)
	{
		if (gpViewElements[i])
		{
			gpViewElements[i]->Release();
			gpViewElements[i] = nullptr;
		}
	}

	/***************************************************************************/
	/*                       VERTEX DECLARATIONS                               */
	/***************************************************************************/

	if (g_pVertexDecl_PosColor) g_pVertexDecl_PosColor->Release();
	if (g_pVertexDecl_PosColorTex1) g_pVertexDecl_PosColorTex1->Release();
	if (g_pVertexDecl_PosColorTex2) g_pVertexDecl_PosColorTex2->Release();
	g_pVertexDecl_PosColor = nullptr;
	g_pVertexDecl_PosColorTex1 = nullptr;
	g_pVertexDecl_PosColorTex2 = nullptr;

	gpD3DDevice->Release();
	gpD3DDevice = nullptr;

	gpD3D->Release();
	gpD3D = nullptr;
}

void D3DRenderBegin(room_type *room, Draw3DParams *params)
{
	long timeOverall = timeGetTime();
	long timeSetup = timeGetTime();
	
	// Static variable to track the player's previous ability to see. Initialize it only once.
	static bool can_see = !effects.blind;

	// Determine the current ability to see.
	bool can_see_now = !effects.blind;

	// Trigger a redraw only if the player was blind, but now can see.
	if (!can_see && can_see_now)
	{
		gD3DRedrawAll |= D3DRENDER_REDRAW_ALL;
	}

	// Update the can_see state for the next frame.
	can_see = can_see_now;

	// If blind (!can_see), don't draw anything
	bool draw_sky = can_see;
	bool draw_world = can_see;
	bool draw_objects = can_see;
	bool draw_particles = can_see;
	bool draw_background_overlays = can_see;

	if (D3DRenderUpdateSkyBox(room->bkgnd))
	{
		gD3DRedrawAll |= D3DRENDER_REDRAW_ALL;
	}

	// view element textures
	if (gFrame == 0)
	{
		for (int i = 0; i < NUM_VIEW_ELEMENTS; i++)
		{
			gpViewElements[i] = D3DRenderTextureCreateFromResource(ViewElements[i].bits,
				ViewElements[i].width, ViewElements[i].height);
		}
	}

	gFrame++;
	
	long timeWorld = 0;
	long timeObjects = 0;

	gNumObjects = 0;
	gNumVertices = 0;
	gNumDPCalls = 0;

	setDrawParams(params);

	gDLightCache.numLights = 0;
	gDLightCacheDynamic.numLights = 0;
	gDLightCacheFlicker.numLights = 0;
	LightCacheUpdateParams lightCacheParams{&gDLightCache, &gDLightCacheDynamic, &gDLightCacheFlicker, gD3DRedrawAll};
	D3DLMapsStaticGet(room, lightCacheParams);

	gpD3DDevice->Clear(0, nullptr, (D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL), D3DCOLOR_ARGB(0, 0, 0, 0), 1.0, 0);

	gpD3DDevice->BeginScene();

	MatrixIdentity(&mat);
	gpD3DDevice->SetTransform(D3DTS_WORLD, &mat);

	int angleHeading = params->viewer_angle + LEGACY_HEADING_OFFSET;
	if (angleHeading >= NUMDEGREES)
		angleHeading -= NUMDEGREES;

	int anglePitch = PlayerGetHeightOffset();

	MatrixRotateY(&rot, static_cast<float>(angleHeading) * GAME_ANGLE_TO_RAD);
	MatrixRotateX(&mat, static_cast<float>(anglePitch) * Y_UNIT_TO_VIEW_PITCH_RAD);
	MatrixMultiply(&rot, &rot, &mat);
	MatrixTranslate(&trans, -static_cast<float>(params->viewer_x), 
							-static_cast<float>(params->viewer_height), 
							-static_cast<float>(params->viewer_y));
	MatrixMultiply(&view, &trans, &rot);

	gpD3DDevice->SetTransform(D3DTS_VIEW, &view);

	XformMatrixPerspective(&proj, FovHorizontal(gD3DRect.right - gD3DRect.left), 
									FovVertical(gD3DRect.bottom - gD3DRect.top), 100.0f, Z_RANGE);
	gpD3DDevice->SetTransform(D3DTS_PROJECTION, &proj);

	gpD3DDevice->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | 
														D3DCOLORWRITEENABLE_GREEN | 
														D3DCOLORWRITEENABLE_BLUE);

	gpD3DDevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);

	D3DCacheSystemReset(&gObjectCacheSystem);
	D3DCacheSystemReset(&gLMapCacheSystem);
	D3DCacheSystemReset(&gLMapCacheSystemMoving);
	D3DCacheSystemReset(&gWorldCacheSystem);

	SetZBias(ZBIAS_DEFAULT);

	UpdateRoom3D(room, params);

	playerDeltaPos = { 
		static_cast<float>(params->viewer_x) - playerOldPos.x, 
		static_cast<float>(params->viewer_y) - playerOldPos.y, 
		static_cast<float>(params->viewer_height) - playerOldPos.z 
	};

	playerOldPos = { 
		static_cast<float>(params->viewer_x),
		static_cast<float>(params->viewer_y),
		static_cast<float>(params->viewer_height)
	};
	
	timeSetup = timeGetTime() - timeSetup;

	if (draw_sky) // Render the skybox first
	{
		SkyboxRenderParams skyboxRenderParams(g_pVertexDecl_PosColorTex1, gD3DDriverProfile, gWorldPool, gWorldCacheSystem);
		D3DRenderSkyBox(params, angleHeading, anglePitch, view, skyboxRenderParams);
	}

	// Prepare our rendering parameters
	WorldCacheSystemParams worldCacheSystemParams(&gWorldCacheSystem, &gWorldCacheSystemStatic,
		&gLMapCacheSystem, &gLMapCacheSystemMoving, &gLMapCacheSystemStatic, &gWallMaskCacheSystem);

	WorldPoolParams worldPoolParams(&gWorldPool, &gWorldPoolStatic, &gLMapPool, &gLMapPoolStatic, &gWallMaskPool);

	WorldRenderParams worldRenderParams(g_pVertexDecl_PosColorTex1, g_pVertexDecl_PosColorTex2,
											gD3DDriverProfile, worldCacheSystemParams, worldPoolParams, view, proj);

	LightAndTextureParams lightAndTextureParams(&gDLightCache, &gDLightCacheDynamic, &gDLightCacheFlicker,
		gSmallTextureSize, sector_depths);

	WorldPropertyParams worldPropertyParams(gpNoLookThrough);

	// Perform a requested static cache rebuild only if invert effect isn't active.
	// GetLightPaletteIndex returns PALETTE_INVERT during the flash effect, which would
	// cause incorrect lighting values to be baked into the static geometry cache.
	// Keep gD3DRedrawAll set so rebuild happens after the invert effect ends.
	if ((gD3DRedrawAll & D3DRENDER_REDRAW_ALL) && (effects.invert <= 0))
	{
		D3DCacheSystemReset(&gWorldCacheSystemStatic);
		D3DCacheSystemReset(&gWallMaskCacheSystem);

		D3DRenderPoolReset(&gWorldPoolStatic, &D3DMaterialWorldPool);
		D3DRenderPoolReset(&gWallMaskPool, &D3DMaterialWallMaskPool);

		gpD3DDevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
		gpD3DDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
		gpD3DDevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
		D3DGeometryBuildNew(worldRenderParams, worldPropertyParams, lightAndTextureParams, false);

		// Second pass: render transparent objects
		gpD3DDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
		gpD3DDevice->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
		gpD3DDevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);  // Disable depth writing

		D3DGeometryBuildNew(worldRenderParams, worldPropertyParams, lightAndTextureParams, true);

		gD3DRedrawAll = FALSE;
	}
	else if (gD3DRedrawAll & D3DRENDER_REDRAW_UPDATE)
	{
		GeometryUpdate(&gWorldPoolStatic, &gWorldCacheSystemStatic);
		gD3DRedrawAll = FALSE;
	}
	else if (gD3DDriverProfile.bFogEnable == FALSE)
	{
		GeometryUpdate(&gWorldPoolStatic, &gWorldCacheSystemStatic);
	}

	// background overlays (e.g. the Sun & Moon)
	if (draw_background_overlays)
	{
		BackgroundOverlaysRenderStateParams bgoRenderStateParams(g_pVertexDecl_PosColorTex1, gD3DDriverProfile, &gWorldPool, &gWorldCacheSystem, 
																	view, mat, gD3DRect);
		BackgroundOverlaysSceneParams bgoSceneParams(&num_visible_objects, visible_objects, 
														angleHeading, anglePitch, room, params);
		D3DRenderBackgroundOverlays(bgoRenderStateParams, bgoSceneParams);
	}

	if (draw_world)
	{
		timeWorld = D3DRenderWorld(worldRenderParams, worldPropertyParams, lightAndTextureParams);

		// DEBUG: Draw circles at static light positions
		if (D3DLightsDebugPositionsEnabled() && config.bDynamicLighting)
		{
			LightDebugRenderParams debugParams{&gDLightCache, &gObjectPool, &gObjectCacheSystem};
			D3DRenderDebugLightPositions(params, debugParams);
		}
	}

	gpD3DDevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
	SetZBias(1);

	if (draw_particles)
	{
		ParticleSystemStructure particleSystemStructure(g_pVertexDecl_PosColorTex1, playerDeltaPos, &gParticlePool, &gParticleCacheSystem);
		D3DRenderParticles(particleSystemStructure);
	}

	ObjectsRenderParams objectsRenderParams(g_pVertexDecl_PosColorTex1, g_pVertexDecl_PosColorTex2, gD3DDriverProfile,
		&gObjectPool, &gObjectCacheSystem, view, proj, room, params);

	GameObjectDataParams gameObjectDataParams(nitems, &num_visible_objects, &gNumObjects, drawdata, visible_objects,
		gpBackBufferTexFull, gpBackBufferTex);

	FontTextureParams fontTextureParams(&gFont, gSmallTextureSize);

	PlayerViewParams playerViewParams(gScreenWidth, gScreenHeight, main_viewport_width, main_viewport_height, gD3DRect);

	if (draw_objects)
	{
		timeObjects = D3DRenderObjects(objectsRenderParams, gameObjectDataParams, lightAndTextureParams, fontTextureParams, playerViewParams);
	}

	// Transparent walls draw AFTER opaque/translucent objects so the walls
	// correctly occlude objects behind them (depth-test on, depth-write off).
	if (draw_world)
	{
		D3DRenderTransparentWallsPass(worldRenderParams);
	}

	// Invisible-object pass runs LAST so its back-buffer capture contains the
	// translucent walls. Without this ordering, invisible characters and the
	// local player's first-person held overlays sample a back buffer that
	// pre-dates the wall pass; the fishbowl effect then reads colours from
	// behind the wall and visually erases the wall wherever they overlap.
	if (draw_objects)
	{
		D3DRenderInvisiblePass(objectsRenderParams, gameObjectDataParams, lightAndTextureParams, playerViewParams);
	}

	D3DRender_SetColorStage(1, D3DTOP_DISABLE, D3DTA_CURRENT, D3DTA_TEXTURE);
	D3DRender_SetAlphaStage(1, D3DTOP_DISABLE, D3DTA_CURRENT, D3DTA_TEXTURE);

	SetZBias(ZBIAS_DEFAULT);

	gpD3DDevice->SetVertexShader(nullptr);
	gpD3DDevice->SetVertexDeclaration(g_pVertexDecl_PosColor);

	// Set up orthographic projection for drawing overlays
	MatrixIdentity(&mat);
	gpD3DDevice->SetTransform(D3DTS_WORLD, &mat);
	gpD3DDevice->SetTransform(D3DTS_VIEW, &mat);
	gpD3DDevice->SetTransform(D3DTS_PROJECTION, &mat);

	FxRenderSystemStructure fxRenderSystemStructure(g_pVertexDecl_PosColorTex1, &gObjectPool, &gObjectCacheSystem, 
		&gEffectPool, &gEffectCacheSystem, gpBackBufferTex, gpBackBufferTexFull, 
		gFullTextureSize, gSmallTextureSize, mat, gFrame, gScreenWidth, gScreenHeight);

	// post overlay effects
	D3DPostOverlayEffects(fxRenderSystemStructure);

	// apply blur and wave distortion effects
	if (effects.blur || effects.waver)
	{
		MatrixIdentity(&mat);
		D3DFxBlurWaver(fxRenderSystemStructure);
	}

	long timeComplete = timeGetTime();
	
	// Capture before the corners are drawn, so they stay out of the screenshot.
	CaptureRequestedView();

	// view elements (e.g. viewport corners)
	D3DRender_SetColorStage(1, D3DTOP_DISABLE, 0, 0);
	D3DRender_SetAlphaStage(1, D3DTOP_DISABLE, 0, 0);

	D3DRender_SetAlphaTestState(TRUE, TEMP_ALPHA_REF, D3DCMP_GREATEREQUAL);
	D3DRender_SetAlphaBlendState(TRUE, D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA);

	gpD3DDevice->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
	gpD3DDevice->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);

	gpD3DDevice->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
	gpD3DDevice->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);

	gpD3DDevice->SetVertexShader(nullptr);
	gpD3DDevice->SetVertexDeclaration(g_pVertexDecl_PosColorTex1);

	D3DRenderPoolReset(&gObjectPool, &D3DMaterialObjectPool);
	D3DCacheSystemReset(&gObjectCacheSystem);
	D3DRenderViewElementsDraw(&gObjectPool);
	D3DCacheFill(&gObjectCacheSystem, &gObjectPool, 1);
	D3DCacheFlush(&gObjectCacheSystem, &gObjectPool, 1, D3DPT_TRIANGLESTRIP);

	gpD3DDevice->SetSamplerState(0, D3DSAMP_MAGFILTER, gD3DDriverProfile.magFilter);	
	gpD3DDevice->SetSamplerState(0, D3DSAMP_MINFILTER, gD3DDriverProfile.minFilter);
	gpD3DDevice->EndScene();

	RECT rect = GetScreenRect();
	HRESULT deviceStatus = gpD3DDevice->Present(&rect, &gD3DRect, nullptr, nullptr);
	if (deviceStatus == D3DERR_DEVICELOST)
	{
		while (deviceStatus == D3DERR_DEVICELOST)
		{
			deviceStatus = gpD3DDevice->TestCooperativeLevel();
		}

		if (deviceStatus == D3DERR_DEVICENOTRESET)
		{
			D3DRenderShutDown();
			D3DRenderInit(hMain);
			D3DGeometryBuildNew(worldRenderParams, worldPropertyParams, lightAndTextureParams, false);
			D3DGeometryBuildNew(worldRenderParams, worldPropertyParams, lightAndTextureParams, true);
		}
	}

	if ((gFrame & 255) == 255)
		debug(("number of vertices = %d\nnumber of dp calls = %d\n", gNumVertices, gNumDPCalls));
	
	timeComplete = timeGetTime() - timeComplete;
	timeOverall = timeGetTime() - timeOverall;

	//debug(("overall = %d world = %d objects = %d num vertices = %d setup = %d completion = %d \n"
	//	, timeOverall, timeWorld, timeObjects, gNumVertices, timeSetup, timeComplete));
}

void D3DRenderResizeDisplay(int left, int top, int right, int bottom)
{
	gD3DRect = {static_cast<LONG>(left), static_cast<LONG>(top),
				static_cast<LONG>(left + right), static_cast<LONG>(top + bottom)};
}

void D3DRenderEnableToggle(void)
{
	gD3DEnabled = 1 - gD3DEnabled;

	if (gD3DEnabled)
	{
		memset(gBits, 0, MAXX * MAXY);
		memset(gBufferBits, 0, MAXX * 2 * MAXY * 2);
	}
}

d3d_render_packet_new *D3DRenderPacketFindMatch(d3d_render_pool_new *pPool, IDirect3DTexture9* pTexture,
												PDIB pDib, BYTE xLat0, BYTE xLat1, int effect)
{
	d3d_render_packet_new *pPacket = nullptr;

	for (auto list = pPool->renderPacketList; list != pPool->curPacketList->next; list = list->next)
	{
		pPacket = static_cast<d3d_render_packet_new*>(list->data);

		// Determine if we should scan up to the last active packet, or the entire block.
		auto numPackets = (list == pPool->curPacketList) ? pPool->curPacket : pPool->size;

		// Search for a matching packet in the current block.
		for (auto count = 0u; count < numPackets; count++, pPacket++)
		{
			// If we find a match that isn't full already, return it.
			if ((pPacket->pDib == pDib) && (pPacket->pTexture == pTexture) &&
				(pPacket->xLat0 == xLat0) && (pPacket->xLat1 == xLat1) &&
				(pPacket->effect == effect))
			{
				if (pPacket->curChunk < (pPacket->size - 1))
					return pPacket;
			}
		}
	}

	// Otherwise, return a new one (or nullptr if no more remain).
	pPacket = D3DRenderPacketNew(pPool);

	if (pPacket)
	{
		pPacket->pDib = pDib;
		pPacket->pTexture = pTexture;
		pPacket->xLat0 = xLat0;
		pPacket->xLat1 = xLat1;
		pPacket->effect = effect;
		pPacket->size = pPool->packetSize;
	}

	return pPacket;
}

d3d_render_packet_new *D3DRenderPacketNew(d3d_render_pool_new *pPool)
{
	d3d_render_packet_new *pPacket = nullptr;

	if (pPool->curPacket >= pPool->size)
	{
		if (pPool->curPacketList->next == nullptr)
		{
			pPacket = reinterpret_cast<d3d_render_packet_new*>(malloc(sizeof(d3d_render_packet_new) * pPool->size));
			assert(pPacket);
			list_add_item(pPool->renderPacketList, pPacket);
		}
		else
		{
			pPacket = reinterpret_cast<d3d_render_packet_new*>(pPool->curPacketList->next->data);
		}

		pPool->curPacketList = pPool->curPacketList->next;
		pPool->curPacket = 1;
		pPool->numLists++;

		pPacket = reinterpret_cast<d3d_render_packet_new*>(pPool->curPacketList->data);
	}
	else
	{
		pPacket = reinterpret_cast<d3d_render_packet_new*>(pPool->curPacketList->data);
		pPacket += pPool->curPacket;
		pPool->curPacket++;
	}

	D3DRenderPacketInit(pPacket);
	return pPacket;
}

d3d_render_chunk_new *D3DRenderChunkNew(d3d_render_packet_new *pPacket)
{
	if (pPacket->curChunk >= (pPacket->size - 1))
		return nullptr;
	pPacket->curChunk++;
	D3DRenderChunkInit(&pPacket->renderChunks[pPacket->curChunk - 1]);
	return &pPacket->renderChunks[pPacket->curChunk - 1];
}

void D3DRenderPoolReset(d3d_render_pool_new *pPool, void *pMaterialFunc)
{
	pPool->curPacket = 0;
	pPool->numLists = 0;
	pPool->curPacketList = pPool->renderPacketList;
	pPool->pMaterialFctn = reinterpret_cast<MaterialFctn>(pMaterialFunc);
}

void D3DRenderFontInit(font_3d *pFont, HFONT hFont)
{
	// Ask for a bigger font to reduce aliasing, then scale the texture
	// down by the same amount.
	static constexpr float FONT_SCALE = 3.0;
	HFONT hScaledFont = FontsGetScaledFont(hFont, FONT_SCALE);
	assert(hScaledFont);

	pFont->fontHeight = GetFontHeight(hScaledFont);
	pFont->texScale = FONT_SCALE;

	static constexpr int LARGE_FONT_THRESHOLD = 40;
	static constexpr int MEDIUM_FONT_THRESHOLD = 20;

	static constexpr int FONT_TEXTURE_SIZE_LARGE = 1024;
	static constexpr int FONT_TEXTURE_SIZE_MEDIUM = 512;
	static constexpr int FONT_TEXTURE_SIZE_SMALL = 256;

	if (pFont->fontHeight > LARGE_FONT_THRESHOLD)
		pFont->texWidth = pFont->texHeight = FONT_TEXTURE_SIZE_LARGE;
	else if (pFont->fontHeight > MEDIUM_FONT_THRESHOLD)
		pFont->texWidth = pFont->texHeight = FONT_TEXTURE_SIZE_MEDIUM;
	else
		pFont->texWidth = pFont->texHeight = FONT_TEXTURE_SIZE_SMALL;

	D3DCAPS9 d3dCaps = {};
	gpD3DDevice->GetDeviceCaps(&d3dCaps);

	if (pFont->texWidth > static_cast<long>(d3dCaps.MaxTextureWidth))
	{
		pFont->texScale *= static_cast<float>(pFont->texWidth) / static_cast<float>(d3dCaps.MaxTextureWidth);
		pFont->texHeight = pFont->texWidth = d3dCaps.MaxTextureWidth;
	}

	if (pFont->pTexture)
		pFont->pTexture->Release();

	gpD3DDevice->CreateTexture(pFont->texWidth, pFont->texHeight, 1, 0, D3DFMT_A4R4G4B4,
									D3DPOOL_MANAGED, &pFont->pTexture, nullptr);

	static constexpr int BITMAP_PLANES = 1;
	static constexpr int BITMAP_BIT_DEPTH = 32;

	// Initialize bitmap info. Top-down DIBs (negative height) match D3D's coordinate system.
	BITMAPINFO bitmapInfo = {};
	bitmapInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bitmapInfo.bmiHeader.biWidth = static_cast<int>(pFont->texWidth);
	bitmapInfo.bmiHeader.biHeight = -static_cast<int>(pFont->texHeight);
	bitmapInfo.bmiHeader.biPlanes = BITMAP_PLANES;
	bitmapInfo.bmiHeader.biCompression = BI_RGB;
	bitmapInfo.bmiHeader.biBitCount = BITMAP_BIT_DEPTH;

	// Handle to Device Context for fonts.
	HDC fontDC = CreateCompatibleDC(gBitsDC);
	DWORD *pBitmapBits = nullptr;
	HBITMAP fontBitmap = CreateDIBSection(fontDC, &bitmapInfo, DIB_RGB_COLORS, reinterpret_cast<void**>(&pBitmapBits), nullptr, 0);
	SetMapMode(fontDC, MM_TEXT);

	SelectObject(fontDC, fontBitmap);
	SelectObject(fontDC, hScaledFont);

	// Set text properties
	SetTextColor(fontDC, RGB(255,255,255));
	SetBkColor(fontDC, 0);
	SetBkMode(fontDC, TRANSPARENT);
	SetTextAlign(fontDC, TA_TOP);

	// Temporary string that holds both a character and a null terminator.
	TCHAR charBuffer[2] = _T("x");

	// Tracks next available pixel position in the texture atlas.
	long atlasX = 0;
	long atlasY = 0;

	// Iterate through printable ASCII characters.
	for (int i = 0; i < NUM_CHARS; i++)
	{
		// Skip the first 32 non-printable characters.
		auto currentChar = static_cast<TCHAR>(i + 32);

		charBuffer[0] = currentChar;

		SIZE size = {};
		GetTextExtentPoint32(fontDC, charBuffer, 1, &size);

		if (!GetCharABCWidths(fontDC, currentChar, currentChar, &pFont->abc[i]))
		{
			// If font isn't TrueType, fallback to basic width (abcB).
			pFont->abc[i] = {0, static_cast<UINT>(size.cx), 0};
		}

		// Use the 'B' width (actual character body) for layout.
		size.cx = pFont->abc[i].abcB;

		// Is this row of the texture filled up?
		if (atlasX + size.cx >= pFont->texWidth)
		{
			atlasX = 0;
			atlasY += (size.cy + 1);
		}

		int left_offset = pFont->abc[i].abcA;
		ExtTextOut(fontDC, (atlasX - left_offset), atlasY, 0, nullptr, charBuffer, 1, nullptr);

		pFont->texST[i][0] = {(static_cast<float>(atlasX) / pFont->texWidth), 
									(static_cast<float>(atlasY) / pFont->texHeight)};

		pFont->texST[i][1] = {(static_cast<float>(atlasX + size.cx) / pFont->texWidth),
									(static_cast<float>(atlasY + size.cy) / pFont->texHeight)};

		// Leave +1 space so bilinear filtering doesn't pick up neighboring character
		atlasX += (size.cx + 1);  
	}

	D3DLOCKED_RECT lockedFontRect = {};
	pFont->pTexture->LockRect(0, &lockedFontRect, 0, 0);

	auto pDstRow = reinterpret_cast<BYTE*>(lockedFontRect.pBits);

	// Convert a texture bitmask into a 16-bit pixel format.
	for (auto y = 0l; y < pFont->texHeight; y++)
	{
		auto pDst16 = reinterpret_cast<WORD*>(pDstRow);
		for (auto x = 0l; x < pFont->texWidth; x++)
		{
			// Extract 4-bit alpha from 8-bit source.
			auto bAlpha = static_cast<BYTE>((pBitmapBits[pFont->texWidth * y + x] & 0xff) >> 4);

			// If there's any alpha, set color to white with alpha. Otherwise it's transparent.
			*pDst16++ = (bAlpha > 0) ? (static_cast<WORD>(bAlpha << 12) | 0x0FFF) : 0x0000;
		}
		pDstRow += lockedFontRect.Pitch;
	}

	pFont->pTexture->UnlockRect(0);

	// Get kerning pairs for font
	pFont->numKerningPairs = GetKerningPairs(fontDC, 0, nullptr);
	pFont->kerningPairs = new KERNINGPAIR[pFont->numKerningPairs];
	GetKerningPairs(fontDC, pFont->numKerningPairs, pFont->kerningPairs);

	DeleteObject(fontBitmap);
	DeleteObject(hScaledFont);
	DeleteDC(fontDC);
}

// Captures current rendered frame as a texture for post-processing effects.
IDirect3DTexture9* D3DRender_CaptureEffect(IDirect3DTexture9* pTex0, IDirect3DTexture9* pTex1)
{
	D3DCacheSystemReset(&gEffectCacheSystem);
	D3DRenderPoolReset(&gEffectPool, &D3DMaterialEffectPool);

	// get pointer to backbuffer surface and z/stencil surface
	IDirect3DSurface9* pSrc = nullptr;
	IDirect3DSurface9* pZBuf = nullptr;
	gpD3DDevice->GetRenderTarget(0, &pSrc);
	gpD3DDevice->GetDepthStencilSurface(&pZBuf);

	// get pointer to texture surface for rendering
	IDirect3DSurface9* pDest[2]{};
	pTex0->GetSurfaceLevel(0, &pDest[0]);
	pTex1->GetSurfaceLevel(0, &pDest[1]);

	// copy framebuffer to texture
	RECT rect = GetScreenRect();
	gpD3DDevice->StretchRect(pSrc, &rect, pDest[0], &rect, D3DTEXF_NONE);

	// clear local->screen transforms
	D3DMATRIX tempMat;
	MatrixIdentity(&tempMat);
	gpD3DDevice->SetTransform(D3DTS_WORLD, &tempMat);
	gpD3DDevice->SetTransform(D3DTS_VIEW, &tempMat);
	gpD3DDevice->SetTransform(D3DTS_PROJECTION, &tempMat);

	gpD3DDevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
	gpD3DDevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);

	gpD3DDevice->SetRenderTarget(0, pDest[1]);

	auto *pPacket = D3DRenderPacketNew(&gEffectPool);
	if (pPacket == nullptr)
		return nullptr;

	auto *pChunk = D3DRenderChunkNew(pPacket);
	pPacket->pMaterialFctn = D3DMaterialEffectPacket;
	pChunk->pMaterialFctn = D3DMaterialEffectChunk;
	pPacket->pTexture = pTex0;

	pChunk->numIndices = TRI_STRIP_INDICES;
	pChunk->numVertices = TRI_STRIP_VERTICES;
	pChunk->numPrimitives = TRI_STRIP_PRIMITIVES;

	MatrixIdentity(&pChunk->xForm);

	pChunk->xyz[0] = {D3DRENDER_SCREEN_TO_CLIP_X(0, gSmallTextureSize),
							0, D3DRENDER_SCREEN_TO_CLIP_Y(0, gSmallTextureSize)};
						
	pChunk->xyz[1] = {D3DRENDER_SCREEN_TO_CLIP_X(0, gSmallTextureSize),
							0, D3DRENDER_SCREEN_TO_CLIP_Y(gSmallTextureSize, gSmallTextureSize)};
					
	pChunk->xyz[2] = {D3DRENDER_SCREEN_TO_CLIP_X(gSmallTextureSize, gSmallTextureSize),
							0, D3DRENDER_SCREEN_TO_CLIP_Y(gSmallTextureSize, gSmallTextureSize)};

	pChunk->xyz[3] = {D3DRENDER_SCREEN_TO_CLIP_X(gSmallTextureSize, gSmallTextureSize),
							0, D3DRENDER_SCREEN_TO_CLIP_Y(0, gSmallTextureSize)};

	const auto texSize = static_cast<float>(gFullTextureSize);
	pChunk->st0[0] = {0.0f, 0.0f};
	pChunk->st0[1] = {0.0f, (gScreenHeight / texSize)};
	pChunk->st0[2] = {(gScreenWidth / texSize), (gScreenHeight / texSize)};
	pChunk->st0[3] = {(gScreenWidth / texSize), 0.0f};

	for (auto& color : pChunk->bgra)
	{
		color = {COLOR_MAX, COLOR_MAX, COLOR_MAX, COLOR_MAX};
	}

	for (int i = 0; i < TRI_STRIP_INDICES; i++)
	{
		pChunk->indices[i] = TRI_STRIP_INDICES_PATTERN[i];
	}

	D3DCacheFill(&gEffectCacheSystem, &gEffectPool, 1);
	D3DCacheFlush(&gEffectCacheSystem, &gEffectPool, 1, D3DPT_TRIANGLESTRIP);

	// restore render target to backbuffer
	gpD3DDevice->SetRenderTarget(0, pSrc);
	gpD3DDevice->SetDepthStencilSurface(pZBuf);
	gpD3DDevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);

	pSrc->Release();
	pZBuf->Release();
	pDest[0]->Release();
	pDest[1]->Release();

	return pTex1;
}

// Controls alpha testing, which is a 'pass/fail' check for pixels based on their transparency.
void D3DRender_SetAlphaTestState(BOOL enable, DWORD alphaRef, D3DCMPFUNC comparisonFunc)
{
	if (!gpD3DDevice) return;
	gpD3DDevice->SetRenderState(D3DRS_ALPHATESTENABLE, enable);
	gpD3DDevice->SetRenderState(D3DRS_ALPHAREF, alphaRef);
	gpD3DDevice->SetRenderState(D3DRS_ALPHAFUNC, comparisonFunc);
}

// Controls alpha blending, which mixes source color with destination color.
void D3DRender_SetAlphaBlendState(BOOL enable, D3DBLEND srcBlend, D3DBLEND dstBlend)
{
	if (!gpD3DDevice) return;
	gpD3DDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, enable);
	gpD3DDevice->SetRenderState(D3DRS_SRCBLEND, srcBlend);
	gpD3DDevice->SetRenderState(D3DRS_DESTBLEND, dstBlend);
}

// Enables stencil writing, and marks surfaces with provided reference.
void D3DRender_SetStencilMark(DWORD refValue)
{
	if (!gpD3DDevice) return;
	gpD3DDevice->SetRenderState(D3DRS_STENCILENABLE, TRUE);
	gpD3DDevice->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
	gpD3DDevice->SetRenderState(D3DRS_STENCILREF, refValue);
	// Only mark pixels that pass the depth test. And don't mark areas that are occluded.
	gpD3DDevice->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
	gpD3DDevice->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
	gpD3DDevice->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
}

// Filters drawing based on stencil buffer comparison.  Doesn't modify the buffer.
void D3DRender_SetStencilTest(D3DCMPFUNC comparisonFunc, DWORD refValue)
{
	if (!gpD3DDevice) return;
	gpD3DDevice->SetRenderState(D3DRS_STENCILENABLE, TRUE);
	gpD3DDevice->SetRenderState(D3DRS_STENCILFUNC, comparisonFunc);
	gpD3DDevice->SetRenderState(D3DRS_STENCILREF, refValue);
	// Don't change the stencil buffer during the test.
	gpD3DDevice->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
	gpD3DDevice->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
	gpD3DDevice->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
}

// Disable stencil testing for subsequent rendering.
void D3DRender_DisableStencil()
{
	if (!gpD3DDevice) return;
	gpD3DDevice->SetRenderState(D3DRS_STENCILENABLE, FALSE);
}

// Controls how textures and colors are mathematically combined, whether it's 2D sprites or 3D surfaces.
void D3DRender_SetColorStage(DWORD stage, D3DTEXTUREOP colorOp, DWORD arg1, DWORD arg2)
{
	if (!gpD3DDevice) return;
	gpD3DDevice->SetTextureStageState(stage, D3DTSS_COLOROP, colorOp);
	gpD3DDevice->SetTextureStageState(stage, D3DTSS_COLORARG1, arg1);
	gpD3DDevice->SetTextureStageState(stage, D3DTSS_COLORARG2, arg2);
}

// Controls how alpha transparency is mathematically combined for any rendered surface.
void D3DRender_SetAlphaStage(DWORD stage, D3DTEXTUREOP alphaOp, DWORD arg1, DWORD arg2)
{
	if (!gpD3DDevice) return;
	gpD3DDevice->SetTextureStageState(stage, D3DTSS_ALPHAOP, alphaOp);
	gpD3DDevice->SetTextureStageState(stage, D3DTSS_ALPHAARG1, arg1);
	gpD3DDevice->SetTextureStageState(stage, D3DTSS_ALPHAARG2, arg2);
}

// Binds vertex buffers (positions, colors, and texture coordinates) to GPU input streams.
void D3DRender_SetStreams(d3d_render_cache* pCache, int numStages)
{
	if (!gpD3DDevice || !pCache) return;

	// Tracks current stream index to ensure buffers are bound in order.
	int i = 0;

	gpD3DDevice->SetStreamSource(i++, pCache->xyzBuffer.pVBuffer, 0, sizeof(custom_xyz));
	gpD3DDevice->SetStreamSource(i++, pCache->bgraBuffer.pVBuffer, 0, sizeof(custom_bgra));

	for (int j = 0; j < numStages; j++)
	{
		gpD3DDevice->SetStreamSource(i++, pCache->stBuffer[j].pVBuffer, 0, sizeof(custom_st));
	}

	gpD3DDevice->SetIndices(pCache->indexBuffer.pIBuffer);
}

// Disconnects vertex buffers from the GPU input streams.
void D3DRender_ClearStreams(int numStages)
{
	if (!gpD3DDevice) return;

	// Tracks current stream index to ensure buffers are cleared in order.
	int i = 0;

	gpD3DDevice->SetStreamSource(i++, nullptr, 0, 0);
	gpD3DDevice->SetStreamSource(i++, nullptr, 0, 0);

	for (int j = 0; j < numStages; j++)
	{
		gpD3DDevice->SetStreamSource(i++, nullptr, 0, 0);
	}

	gpD3DDevice->SetIndices(nullptr);
}
