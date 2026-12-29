// Meridian 59, Copyright 1994-2012 Andrew Kirmse and Chris Kirmse.
// All rights reserved.
//
// This software is distributed under a license that is described in
// the LICENSE file that accompanies it.
//
// Meridian is a registered trademark.
/*
 * statmain.c:  Deal with drawing permanently displayed stats on the main window.
 *
 * All stats in group 1 are assumed to be for permanent display; others are displayed in
 * the normal way in stats.c.
 *
 * For these stats, the "name resource" sent from the server is actually an icon resource id;
 * we display these stats with icons next to the graph bars.
 */

#include "client.h"
#include "merintr.h"

// Position of each stat within the main stat group
enum {
   STAT_HEALTH = 1,
   STAT_MANA   = 2,
   STAT_VIGOR  = 3,
};

#define STAT_EMERGENCY_COLOR   RGB(255, 0, 0)   // Draw critical stats in this color when low

// Modern stat bar colors.  BAR is the full part.  LIMIT is the part that can refill.
static const COLORREF MODERN_HEALTH_BAR   = RGB(220, 53, 69);
static const COLORREF MODERN_HEALTH_LIMIT = RGB(132, 32, 41);
static const COLORREF MODERN_MANA_BAR     = RGB(13, 110, 253);
static const COLORREF MODERN_MANA_LIMIT   = RGB(8, 66, 152);
static const COLORREF MODERN_VIGOR_BAR    = RGB(255, 193, 7);
static const COLORREF MODERN_VIGOR_LIMIT  = RGB(102, 77, 3);

#define STAT_TOOLTIP_BASE 100  // Base for tooltip IDs

static list_type main_stats; // List of main stats (also kept in stat cache)

int stat_x;           // x position of left of main stats
int stat_bar_x;       // x position of left stats bars
int stat_width;       // Width of graph bars 

static void StatsMainMove(void);
static void StatsMainSetColor(Statistic *s);
/************************************************************************/
/*
 * StatsMainReceive:  We received main group of stats from server.
 *   stats is a list of pointers to Statistic structures.
 */
void StatsMainReceive(list_type stats)
{
   int height, y, count;
   list_type l;
   TOOLINFO ti;

   StatsMainDestroy();        // Destroy existent controls

   main_stats = stats;

   pinfo.vigor = MIN_VIGOR;   // Initialize for changing color of bar graph
   ti.cbSize = sizeof(TOOLINFO);
   ti.uFlags = 0;
   ti.hwnd   = cinfo->hMain;
   ti.hinst  = hInst;
   ti.lpszText = 0;
   count = 0;

   // Create graph controls for integer stats
   height = STAT_ICON_SIZE + STATS_MAIN_SPACING;	 
   //y = ENCHANT_SIZE + 2 * ENCHANT_BORDER - 1 + EDGETREAT_HEIGHT;
   y = ENCHANT_BORDER + EDGETREAT_HEIGHT + ((USERAREA_HEIGHT - (STAT_ICON_SIZE * 3)) / 2);
   for (l = stats; l != NULL; l = l->next)
   {
      Statistic *s = (Statistic *) (l->data);
      
      s->y = y;
      s->cy = height;
      y += height;
      
      if (s->numeric.tag != STAT_INT)
	 continue;
      
      s->hControl = CreateWindow(GraphCtlGetClassName(), NULL,
				 WS_CHILD | WS_VISIBLE | GCS_LIMITBAR | GCS_NUMBER | GCS_MODERN,
				 0, 0, 0, 0, cinfo->hMain,
				 NULL, hInst, NULL);

      StatsMainSetColor(s);
      StatsMainChange(s);

      // Add tooltip for icon
      ti.uId = STAT_TOOLTIP_BASE + count;

      SendMessage(cinfo->hToolTips, TTM_ADDTOOL, 0, (LPARAM) &ti);
      count++;
   }

   StatsMainMove();
   StatsMainRedraw();
}
/************************************************************************/
/*
 * StatsMainDestroy:  Destroy controls for main stats group.
 */
void StatsMainDestroy(void)
{
   list_type l;
   TOOLINFO ti;
   int count = 0;
   
   ti.cbSize = sizeof(TOOLINFO);
   ti.hwnd   = cinfo->hMain;

   for (l = main_stats; l != NULL; l = l->next)
   {
      Statistic *s = (Statistic *) (l->data);
      
      if (s->numeric.tag != STAT_INT)
	 continue;
      
      DestroyWindow(s->hControl);

      // Destroy tooltip
      ti.uId    = STAT_TOOLTIP_BASE + count;
      SendMessage(cinfo->hToolTips, TTM_DELTOOL, 0, (LPARAM) &ti);
      count++;
   }
   main_stats = NULL;
}
/************************************************************************/
/*
 * StatsMainChange:  Given stat in main group changed to given value.
 */
void StatsMainChange(Statistic *s)
{
   SendMessage(s->hControl, GRPH_RANGESET, s->numeric.min, s->numeric.max);
   SendMessage(s->hControl, GRPH_POSSET, 0, s->numeric.value);
   SendMessage(s->hControl, GRPH_LIMITSET, 0, s->numeric.current_max);

   if (s->num == STAT_VIGOR)
   {
      bool was_low = (pinfo.vigor < MIN_VIGOR);
      pinfo.vigor = s->numeric.value;
      bool is_low = (pinfo.vigor < MIN_VIGOR);

      // The bar changes color when vigor becomes low, and again when it recovers
      if (is_low != was_low)
         StatsMainSetColor(s);
   }
}

/************************************************************************/
/*
 * StatsMainRedraw:  Called when the main window needs to be redrawn.
 */
void StatsMainRedraw(void)
{
   list_type l;
   HDC hdc;
   AREA a, b;
   object_node *obj;   // Fake object node for DrawObject

   hdc = GetDC(cinfo->hMain);

   obj = ObjectGetBlank();

   a.x    = stat_x;

   for (l = main_stats; l != NULL; l = l->next)
   {
      Statistic *s = (Statistic *) (l->data);

      a.y    = s->y;
      a.cx   = s->cy;   // The icon is drawn in a square
      a.cy   = s->cy;

      obj->icon_res = s->name_res;

      RawBitmap *bg = OffscreenSidebarBackground(a.x, a.y, a.cx, a.cy);
      DrawStretchedObjectDefault(hdc, obj, &a, NULL);
      GdiFlush();

      b.x  = stat_bar_x;
      b.cx = stat_width;
      b.y  = a.y + STATS_MAIN_SPACING;
      b.cy = s->cy - 4 * STATS_MAIN_SPACING;
      InterfaceDrawBarBorder(bg, hdc, &b);
   }

   ObjectDestroyAndFree(obj);
   ReleaseDC(cinfo->hMain, hdc);
}
/************************************************************************/
/*
 * StatsMainResize:  Called when the main window is resized.
 */
void StatsMainResize(int xsize, int ysize, AREA *view)
{
   stat_x = view->x + view->cx + LEFT_BORDER + USERAREA_WIDTH + RIGHT_BORDER + MAPTREAT_WIDTH;
   stat_bar_x = stat_x + STAT_ICON_SIZE + RIGHT_BORDER;
   stat_width = xsize - stat_bar_x - RIGHT_BORDER - EDGETREAT_WIDTH - MAPTREAT_WIDTH - 4;
   StatsMainMove();
}
/************************************************************************/
/*
 * StatsMainMove:  Move main stat displays when created or resized.
 */
void StatsMainMove(void)
{
   list_type l;
   int count = 0;
   TOOLINFO ti;

   ti.cbSize = sizeof(TOOLINFO);
   ti.hwnd   = cinfo->hMain;
   ti.uFlags = 0;
   ti.hinst  = hInst;

   // Move graph bars
   for (l = main_stats; l != NULL; l = l->next)
   {
      Statistic *s = (Statistic *) (l->data);
      
      if (s->numeric.tag != STAT_INT)
	 continue;

      MoveWindow(s->hControl, stat_bar_x, s->y + STATS_MAIN_SPACING, 
		 stat_width, StatsBarHeight(), TRUE);

      // Move tooltip
      ti.uId    = STAT_TOOLTIP_BASE + count;

      if (cinfo->hToolTips != NULL)
      {
	 ti.rect.left   = stat_x;
	 ti.rect.right  = ti.rect.left + STAT_ICON_SIZE;
	 ti.rect.top    = s->y;
	 ti.rect.bottom = ti.rect.top + STAT_ICON_SIZE;
	 switch (count)
	 {
	 case 0: ti.lpszText = (LPSTR) IDS_HEALTH; break;
	 case 1: ti.lpszText = (LPSTR) IDS_MANA;   break;
	 case 2: ti.lpszText = (LPSTR) IDS_VIGOR;  break;
	 default:
	    debug(("StatsMainMove got unknown stat number %d\n", count));
	    ti.lpszText = 0;
	    break;
	 }
	 SendMessage(cinfo->hToolTips, TTM_SETTOOLINFO, 0, (LPARAM) &ti);
      }
      count++;
   }
}
/************************************************************************/
/*
 * StatsMainChangeColor:  Called when user changes a color.
 */
void StatsMainChangeColor(void)
{
   list_type l;

   // Change colors in bar graphs   
   for (l = main_stats; l != NULL; l = l->next)
   {
      Statistic *s = (Statistic *) (l->data);
      StatsMainSetColor(s);
   }
}
/************************************************************************/
/*
 * StatsMainSetColor:  Set colors for a single graph control in a stat.  Each modern
 *   stat bar has a different color.  The original bars share one color.  Low vigor
 *   has a warning color in both styles.
 */
void StatsMainSetColor(Statistic *s)
{
   if (s->numeric.tag != STAT_INT)
      return;
   
   COLORREF bar = GetColor(COLOR_BAR1);
   COLORREF limit = GetColor(COLOR_BAR2);
   if (cinfo->config->modern_stat_bars)
   {
      switch (s->num)
      {
      case STAT_HEALTH:
         bar = MODERN_HEALTH_BAR;
         limit = MODERN_HEALTH_LIMIT;
         break;
      case STAT_MANA:
         bar = MODERN_MANA_BAR;
         limit = MODERN_MANA_LIMIT;
         break;
      case STAT_VIGOR:
         bar = MODERN_VIGOR_BAR;
         limit = MODERN_VIGOR_LIMIT;
         break;
      }
   }
   if (s->num == STAT_VIGOR && pinfo.vigor < MIN_VIGOR)
      bar = STAT_EMERGENCY_COLOR;

   SendMessage(s->hControl, GRPH_COLORSET, GRAPHCOLOR_BAR, bar);
   SendMessage(s->hControl, GRPH_COLORSET, GRAPHCOLOR_LIMITBAR, limit);
   SendMessage(s->hControl, GRPH_COLORSET, GRAPHCOLOR_BKGND, GetColor(COLOR_BAR3));   
}
