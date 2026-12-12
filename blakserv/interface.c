// Meridian 59, Copyright 1994-2012 Andrew Kirmse and Chris Kirmse.
// All rights reserved.
//
// This software is distributed under a license that is described in
// the LICENSE file that accompanies it.
//
// Meridian is a registered trademark.
/*
* interface.c
*

  This module maintains the dialog box interface to the server.  The
  initialization starts a new thread with the window procedure, waits
  for it to initialize some stuff (so StartupPrintf() will work), and
  returns.  The interface is a modeless dialog box, with our own window
  procedure.  See Petzold for how this works.
  
	The main thread can signal the interface thread to do things in a few
	ways, which all post messages on the interface's message queue.
	Accessing game data is done by having a lock for everything, which
	the main thread releases when it sleeps in the timer loop.
	
*/

#include "blakserv.h"
#include <mmsystem.h>
#include <windowsx.h>
#include <commctrl.h>
#include <richedit.h>
#include <uxtheme.h>
#include <span>
#include <format>

/* event sent to our interface when it should update numbers */
#define WM_BLAK_NEW_INFO       (WM_APP + 0)
/* events for logons/offs/session state change, lParam have the session id */
#define WM_BLAK_LOGON          (WM_APP + 1)
#define WM_BLAK_LOGOFF         (WM_APP + 2)
/* events for updating the channels */
#define WM_BLAK_UPDATE_SESSION (WM_APP + 3)
#define WM_BLAK_UPDATE_CHANNEL (WM_APP + 4)
#define WM_BLAK_UPDATE_ADMIN   (WM_APP + 5)
/* event to signal the console */
#define WM_BLAK_SIGNAL_CONSOLE (WM_APP + 6)
/* events for asynchronous socket I/O */
#define WM_BLAK_SOCKET_ACCEPT  (WM_APP + 7)
#define WM_BLAK_SOCKET_MAINTENANCE_ACCEPT (WM_APP + 8)
#define WM_BLAK_SOCKET_NAME_LOOKUP (WM_APP + 10)
#define WM_BLAK_SOCKET_SELECT  (WM_APP + 11)
#define WM_BLAK_SHOW_WINDOW    (WM_APP + 12)

#define CHANNEL_INTERFACE_LINES 5000 /* number of lines we'll keep in a list box */

HINSTANCE hInst;
int window_display;

HANDLE hEvent;

HWND hwndMain;

HWND hwndTab;
HWND hwndLV;

HWND hwndTab_page;

#define NUM_TAB_PAGES 3
HWND tab_pages[NUM_TAB_PAGES];

#define HWND_STATUS tab_pages[0]
#define HWND_CHANNEL tab_pages[1]
#define HWND_ADMIN tab_pages[2]

/* Each tab lists the controls that adapt to window resizing. A control's x and
   y modes say how it follows the tab's right and bottom edges:
   - FIXED leaves it in place,
   - MOVE shifts it to keep its distance from that edge
   - STRETCH widens or lengthens it */
enum { LAYOUT_FIXED, LAYOUT_MOVE, LAYOUT_STRETCH };

struct layout_item
{
	int id;
	int x_mode;
	int y_mode;
	RECT orig; /* in the parent's client coordinates */
};

static layout_item status_layout[] =
{
	{ IDC_STARTUP_BORDER,     LAYOUT_STRETCH, LAYOUT_FIXED },
	{ IDC_STARTUP_TEXT,       LAYOUT_STRETCH, LAYOUT_FIXED },
	{ IDC_LOGO_BITMAP,        LAYOUT_MOVE,    LAYOUT_FIXED },
	{ IDC_CONNECTIONS_BORDER, LAYOUT_STRETCH, LAYOUT_STRETCH },
	{ IDC_CONNECTION_LIST,    LAYOUT_STRETCH, LAYOUT_STRETCH },
};

static layout_item channel_layout[] =
{
	{ IDC_LOG_LIST,           LAYOUT_STRETCH, LAYOUT_FIXED },
	{ IDC_ERROR_LIST,         LAYOUT_STRETCH, LAYOUT_FIXED },
	{ IDC_DEBUG_LIST,         LAYOUT_STRETCH, LAYOUT_STRETCH },
};

static layout_item admin_layout[] =
{
	{ IDC_ADMIN_RESPONSE,     LAYOUT_STRETCH, LAYOUT_STRETCH },
	{ IDC_ADMIN_COMMAND,      LAYOUT_STRETCH, LAYOUT_MOVE },
	{ IDC_CONNECTIONS_BORDER, LAYOUT_STRETCH, LAYOUT_MOVE }, /* the box around the command line */
};

struct page_layout
{
	std::span<layout_item> items;
	SIZE orig;
};

static page_layout page_layouts[NUM_TAB_PAGES] =
{
	{ status_layout }, { channel_layout }, { admin_layout },
};

static RECT tab_margins; /* no bottom: the tab control ends at the status bar */
static POINT min_window_size;
static bool layout_ready = false;

static HICON icon_large, icon_small, icon_locked_large, icon_locked_small;

/* subclass admin edit window to get enter and tab keys */
static WNDPROC lpfnDefAdminInputProc;
static WNDPROC lpfnDefAdminResponseProc;

/* status window stuff--make a timer to clear it every once in a while */
#define STATUS_CONNECTION_WIDTH 20 /* dialog units */
#define STATUS_CLEAR_TIME 20000
#define WIN_TIMER_ID 1
bool is_timer_pending;

#define ADMIN_RESPONSE_SIZE (256 * 1024)

char admin_response_buf[ADMIN_RESPONSE_SIZE+1];
int len_admin_response_buf;

int console_session_id;

int sessions_logged_on;

/* local function prototypes */
void __cdecl InterfaceThread(void *unused);
LRESULT CALLBACK InterfaceKeyHook(int code,WPARAM wParam,LPARAM lParam);
LRESULT WINAPI InterfaceWindowProc(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam);
void InterfaceSetTab(int sel);
void InterfaceTabChange(void);
void InterfaceSetup(void);
void InterfaceCreateListControl(void);
void InterfaceCreate(HWND hwnd,WPARAM wParam,LPARAM lParam);
void InterfaceCreateTabControl(HWND hwnd);
void InterfaceCommand(HWND hwnd,int id, HWND hwndCtl, UINT codeNotify);
void InterfaceCountSessions(session_node *s);
void InterfaceDrawText(HWND hwnd);
void InterfaceCheckChannels(void);
void InterfaceSave(void);
void InterfaceReloadSystem(void);
void CenterWindow(HWND hwnd, HWND hwndParent);
static void InterfaceSetStatusParts(void);
static void InterfaceUpdateTitle(void);
static HICON InterfaceLoadIcon(int id, int cx_metric, int cy_metric);
static void InterfaceInitLayout(void);
static void InterfaceLayout(void);
static void InterfaceSavePlacement(void);
static int InterfaceRestorePlacement(int show);

INT_PTR CALLBACK InterfaceDialogMotd(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam);
INT_PTR CALLBACK InterfaceDialogAbout(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam);
INT_PTR CALLBACK InterfaceDialogTabPage(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam);
void InterfaceTabPageCommand(HWND hwnd,int id, HWND hwndCtl, UINT codeNotify);
LRESULT CALLBACK InterfaceAdminInputProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
LRESULT CALLBACK InterfaceAdminResponseProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
void InterfaceAddAdminBuffer(char *buf,int len_buf);
void InterfaceAddList(int session_id);
void InterfaceRemoveList(int session_id);
void InterfaceUpdateList(int session_id);
void InterfaceUpdateAdmin(void);

static void ShowCopyableMessageDialog(HWND hwndParent, const char *message);

void InitInterface(void)
{
	HANDLE hThread;
	
	sessions_logged_on = 0;
	is_timer_pending = false;

	hEvent = CreateEvent(NULL,TRUE,FALSE,NULL);
	
	hThread = (HANDLE) _beginthread(InterfaceThread,0,0);
	
	/* important not to reduce priority because otherwise it holds open
    * critical sections too long */
	
	/* we need to wait until the window is created */
	WaitForSingleObject(hEvent,INFINITE);
	CloseHandle(hEvent);
	
}

void StoreInstanceData(HINSTANCE hInstance,int how_show)
{
	hInst = hInstance;
	window_display = how_show;
}

int GetUsedSessions(void)
{
	return sessions_logged_on;
}

void __cdecl InterfaceThread(void *unused)
{
	WNDCLASSEX main_class;
	MSG msg;
	HACCEL hAccel;

	main_class.cbSize = sizeof(main_class);
	main_class.style = CS_HREDRAW | CS_VREDRAW;
	main_class.lpfnWndProc = InterfaceWindowProc;
	main_class.cbClsExtra = 0;
	main_class.cbWndExtra = DLGWINDOWEXTRA;
	main_class.hInstance = hInst;
	/* load large and small icons separately so each uses its native size from the .ico */
	icon_large = InterfaceLoadIcon(IDI_MAIN, SM_CXICON, SM_CYICON);
	icon_small = InterfaceLoadIcon(IDI_MAIN, SM_CXSMICON, SM_CYSMICON);
	icon_locked_large = InterfaceLoadIcon(IDI_MAIN_LOCKED, SM_CXICON, SM_CYICON);
	icon_locked_small = InterfaceLoadIcon(IDI_MAIN_LOCKED, SM_CXSMICON, SM_CYSMICON);
	main_class.hIcon = icon_large;
	main_class.hIconSm = icon_small;
	main_class.hCursor = NULL;
	main_class.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
	main_class.lpszMenuName = NULL;
	main_class.lpszClassName = "blakserv";

	RegisterClassEx(&main_class);
	
	INITCOMMONCONTROLSEX icc;
	icc.dwSize = sizeof(icc);
	icc.dwICC = ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES;
	InitCommonControlsEx(&icc);

   LoadLibrary("riched20.dll");

	hwndMain = CreateDialog(hInst,MAKEINTRESOURCE(IDD_MAIN_DLG),0,NULL);
	
	InterfaceSetup();
	InterfaceCreateTabControl(hwndMain);
	InterfaceCreateListControl();

	InterfaceInitLayout();
	
	/* the main thread is waiting for our window to be created--tell it we're ready */
	SetEvent(hEvent);
	
	hAccel = LoadAccelerators(hInst,MAKEINTRESOURCE(IDR_ACCELERATOR));
	
	
	while (GetMessage(&msg,NULL,0,0))
	{
		if (!TranslateAccelerator(hwndMain,hAccel,&msg))
		{
			TranslateMessage(&msg);
			DispatchMessage(&msg);
		}
	}
	
	DestroyAcceleratorTable(hAccel);
	
	_endthread();
}

LRESULT WINAPI InterfaceWindowProc(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam)
{
	char buf[40];
	
	switch (message)
	{
	case WM_CREATE :
		InterfaceCreate(hwnd,wParam,lParam);
		break;
		
		HANDLE_MSG(hwnd,WM_COMMAND,InterfaceCommand);
		
	case WM_DESTROY :
		InterfaceSavePlacement();
		SetQuit();
		PostQuitMessage(0);
		return 0;

	case WM_SIZE :
		if (wParam != SIZE_MINIMIZED)
			InterfaceLayout();
		return 0;

	case WM_GETMINMAXINFO :
		if (layout_ready)
			((MINMAXINFO *) lParam)->ptMinTrackSize = min_window_size;
		return 0;

	case WM_CLOSE :
		if (MessageBox(hwnd,"Are you sure you want to exit?",BlakServNameString(),
			MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES)
		{
			DestroyWindow(hwnd);
		}
		break;
		
	case WM_TIMER :
		KillTimer(hwndMain,WIN_TIMER_ID);
		SendDlgItemMessage(hwndMain,IDS_STATUS_WINDOW,SB_SETTEXT,0,(LPARAM)"");
		break;
		
	case WM_NOTIFY: 
		switch (((LPNMHDR) lParam)->code)
		{	 
		case TTN_NEEDTEXT: 
			{ 
				LPTOOLTIPTEXT lpttt; 
				
				lpttt = (LPTOOLTIPTEXT) lParam; 
				lpttt->hinst = hInst; 
				
				/* Specify the resource identifier of the descriptive 
				text for the given button. */
				switch (lpttt->hdr.idFrom)
				{ 
				case IDM_FILE_EXIT : 
					lpttt->lpszText = const_cast<char *>("Exit");
					break; 
				case IDM_FILE_SAVE :
					lpttt->lpszText = const_cast<char *>("Save Game");
					break; 
				case IDM_FILE_RELOADSYSTEM :
					lpttt->lpszText = const_cast<char *>("Reload System");
					break; 
				case IDM_MESSAGES_MESSAGEOFTHEDAY :
					lpttt->lpszText = const_cast<char *>("Message of the Day");
					break;
				case IDM_HELP_ABOUT :
					lpttt->lpszText = const_cast<char *>("About");
					break; 
				} 
				break;
			} 
			break;
			
		case TCN_SELCHANGE :
			InterfaceTabChange();
			break;
		case TCN_SELCHANGING :
			return FALSE; /* means we'll allow it to change */
			break;
			
		}
		break;
		
		case WM_BLAK_NEW_INFO :
			InterfaceDrawText(hwnd);
			break;
			
		case WM_BLAK_LOGON :
			sessions_logged_on++;
			snprintf(buf, sizeof(buf), "%3i",sessions_logged_on);
			SendDlgItemMessage(hwndMain,IDS_STATUS_WINDOW,SB_SETTEXT,1,(LPARAM)buf);
			InterfaceUpdateTitle();
			
			InterfaceAddList((int) lParam);
			break;
			
		case WM_BLAK_LOGOFF :
			sessions_logged_on--;
			if (sessions_logged_on < 0)
				eprintf("InterfaceWindowProc sessions_logged_on just went negative!\n");
			snprintf(buf, sizeof(buf), "%3i",sessions_logged_on);
			SendDlgItemMessage(hwndMain,IDS_STATUS_WINDOW,SB_SETTEXT,1,(LPARAM)buf);
			InterfaceUpdateTitle();
			
			InterfaceRemoveList((int) lParam);
			
			break;
			
		case WM_BLAK_UPDATE_SESSION :
			InterfaceUpdateList((int) lParam);
			break;
			
		case WM_BLAK_UPDATE_CHANNEL :
			InterfaceCheckChannels();
			break;
			
		case WM_BLAK_UPDATE_ADMIN :
			InterfaceUpdateAdmin();
			break;
			
		case WM_BLAK_SIGNAL_CONSOLE :
			if (PlaySound("signal",hInst,SND_RESOURCE | SND_ASYNC) == FALSE)
			{
				MessageBeep(MB_OK);
				break;
			}
			FlashWindow(hwnd,TRUE);
			Sleep(200);
			FlashWindow(hwnd,TRUE);
			break;
			
		case WM_BLAK_SOCKET_ACCEPT :
			AsyncSocketAccept(wParam,WSAGETSELECTEVENT(lParam),WSAGETSELECTERROR(lParam),
				SOCKET_PORT);
			break;
			
		case WM_BLAK_SOCKET_MAINTENANCE_ACCEPT :
			AsyncSocketAccept(wParam,WSAGETSELECTEVENT(lParam),WSAGETSELECTERROR(lParam),
				SOCKET_MAINTENANCE_PORT);
			break;
			
		case WM_BLAK_SOCKET_NAME_LOOKUP :
			AsyncNameLookup((HANDLE)wParam,WSAGETASYNCERROR(lParam));
			break;
			
		case WM_BLAK_SHOW_WINDOW :
			ShowWindow(hwndMain,InterfaceRestorePlacement(window_display));
			break;
			
		case WM_BLAK_SOCKET_SELECT :
			AsyncSocketSelect(wParam,WSAGETSELECTEVENT(lParam),WSAGETSELECTERROR(lParam));
			break;
			
		default :
			return DefWindowProc(hwnd,message,wParam,lParam);    
   }
   return TRUE;
}

void InterfaceAddList(int session_id)
{
	session_node *s;
	LV_ITEM lvi;
	int index;
	
	EnterServerLock();
	s = GetSessionByID(session_id);
	if (s == NULL)
	{
		LeaveServerLock();
		return;
	}
	
	index = ListView_GetItemCount(hwndLV);
	
	/* Initialize LV_ITEM members that are common to all items. */
	lvi.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM | LVIF_STATE; 
	lvi.state = 0; 
	lvi.stateMask = 0; 
	lvi.pszText = const_cast<char *>("  ?");  
	lvi.iImage = -1;
	
	lvi.iItem = index;
	lvi.iSubItem = 0; 
	lvi.lParam = session_id;
	
	ListView_InsertItem(hwndLV,&lvi); 
	
	if (s->account == NULL)
	{
		/* need braces around this macro to use in an if/else */
		ListView_SetItemText(hwndLV,index,1,const_cast<char *>(""));
	}
	else   
		ListView_SetItemText(hwndLV,index,1,(LPSTR) s->account->name.c_str());
	
	ListView_SetItemText(hwndLV,index,2,(char *) ShortTimeStr(s->connected_time).c_str());
	ListView_SetItemText(hwndLV,index,3,(char *) GetStateName(s));
	ListView_SetItemText(hwndLV,index,4,s->conn.name);
	
	LeaveServerLock();
}

void InterfaceRemoveList(int session_id)
{
	LV_FINDINFO lvf;
	int index;
	
	lvf.flags = LVFI_PARAM;
	lvf.lParam = session_id;
	index = ListView_FindItem(hwndLV,-1,&lvf);
	
	if (index >= 0)
	{
		ListView_DeleteItem(hwndLV,index);
	}
}

void InterfaceUpdateList(int session_id)
{
	session_node *s;
	char buf[20];
	LV_FINDINFO lvf;
	int index;
	
	EnterServerLock();
	s = GetSessionByID(session_id);
	if (s == NULL)
	{
		LeaveServerLock();
		return;
	}
	
	lvf.flags = LVFI_PARAM;
	lvf.lParam = session_id;
	index = ListView_FindItem(hwndLV,-1,&lvf);
	
	if (index >= 0)
	{
		if (s->account == NULL)
		{
			ListView_SetItemText(hwndLV,index,0,const_cast<char *>("  ?"));
			ListView_SetItemText(hwndLV,index,1,const_cast<char *>(""));
		}
		else
		{
			snprintf(buf, sizeof(buf), "%3i",s->account->account_id);
			ListView_SetItemText(hwndLV,index,0,buf);
			ListView_SetItemText(hwndLV,index,1,(LPSTR) s->account->name.c_str());
		}      
		ListView_SetItemText(hwndLV,index,2,(char *) ShortTimeStr(s->connected_time).c_str());
		ListView_SetItemText(hwndLV,index,3,(char *) GetStateName(s));
		ListView_SetItemText(hwndLV,index,4,s->conn.name);
	}
	LeaveServerLock();
	
}


/* this is executed in the main, non-interface thread */
void InterfaceShow()
{
	PostMessage(hwndMain,WM_BLAK_SHOW_WINDOW,0,0);
}

void InterfaceUpdate()
{
	if (!GetQuit())
		PostMessage(hwndMain,WM_BLAK_NEW_INFO,0,0);
}

/* this is executed in the main, non-interface thread */
void InterfaceLogon(session_node *s)
{
	if (s->conn.type != CONN_CONSOLE)
		if (!GetQuit())
			PostMessage(hwndMain,WM_BLAK_LOGON,0,(LPARAM) s->session_id);
}

/* this is executed in the main, non-interface thread */
void InterfaceLogoff(session_node *s)
{
	if (s->conn.type != CONN_CONSOLE)
		if (!GetQuit())
			PostMessage(hwndMain,WM_BLAK_LOGOFF,0,(LPARAM) s->session_id);
}

/* this is executed in the main, non-interface thread */
void InterfaceUpdateSession(session_node *s)
{
	if (s->conn.type != CONN_CONSOLE)
		if (!GetQuit())
			PostMessage(hwndMain,WM_BLAK_UPDATE_SESSION,0,(LPARAM) s->session_id);
}

/* this is executed in the main, non-interface thread */
void InterfaceUpdateChannel()
{
	if (!GetQuit())
		PostMessage(hwndMain,WM_BLAK_UPDATE_CHANNEL,0,0);
}

/* this is executed in the main, non-interface thread */
void InterfaceSignalConsole()
{
	if (!GetQuit())
		PostMessage(hwndMain,WM_BLAK_SIGNAL_CONSOLE,0,0);
}

/* this is executed in the main, non-interface thread */
void StartAsyncSocketAccept(SOCKET sock,int connection_type)
{
	int window_event,val;

	window_event = WM_BLAK_SOCKET_ACCEPT;
	if (connection_type == SOCKET_MAINTENANCE_PORT)
		window_event = WM_BLAK_SOCKET_MAINTENANCE_ACCEPT;
	
	val = WSAAsyncSelect(sock,hwndMain,window_event,FD_ACCEPT);
	if (val != 0)
		eprintf("StartAsyncSocketAccept got error %i\n",val);
}

/* this is executed in our thread, actually */
HANDLE StartAsyncNameLookup(char *peer_addr,char *buf)
{
	HANDLE ret_val;
	
	ret_val = WSAAsyncGetHostByAddr(hwndMain,WM_BLAK_SOCKET_NAME_LOOKUP,
		peer_addr,4,PF_INET,buf,MAXGETHOSTSTRUCT);
	if (ret_val == 0)
		eprintf("StartAsyncNameLookup got error %s\n",GetLastErrorStr());
	
	return ret_val;
}

/* this is executed in the main, non-interface thread */
void StartAsyncSession(session_node *s)
{
	int val;
	
	val = WSAAsyncSelect(s->conn.socket,hwndMain,WM_BLAK_SOCKET_SELECT,
		FD_CLOSE | FD_WRITE | FD_READ);
	if (val != 0)
		eprintf("StartAsyncSocketSelect got error %i\n",val);
}

/* this cannot be called from main thread, causes problems!!!!!! */
void StartupPrintf(const char *fmt,...)
{
	char s[200];
	va_list marker;
	
	va_start(marker,fmt);
	vsnprintf(s, sizeof(s), fmt,marker);
	
	
	if (strlen(s) > 0)
	{
		if (s[strlen(s)-1] == '\n') /* ignore \n char at the end of line */
			s[strlen(s)-1] = 0;
	}
	va_end(marker);
	
	Edit_SetText(GetDlgItem(HWND_STATUS,IDC_STARTUP_TEXT),s);
}

void StartupComplete()
{
	char str[200];
	connection_node conn;
	session_node *s;
	
	len_admin_response_buf = 0;
	
	conn.type = CONN_CONSOLE;
	s = CreateSession(conn);
	if (s == NULL)
		FatalError("Interface can't make session for console");
	s->account = GetConsoleAccount();
	InitSessionState(s,STATE_ADMIN);
	console_session_id = s->session_id;
	
	
	if (Edit_GetText(GetDlgItem(HWND_STATUS,IDC_STARTUP_TEXT),str,sizeof(str)) == 0)
		StartupPrintf("No errors on startup\n");
	
	SendDlgItemMessage(hwndMain,IDC_TOOLBAR,TB_ENABLEBUTTON,IDM_FILE_EXIT,MAKELPARAM(TRUE,0));
	SendDlgItemMessage(hwndMain,IDC_TOOLBAR,TB_ENABLEBUTTON,IDM_FILE_SAVE,MAKELPARAM(TRUE,0));
	SendDlgItemMessage(hwndMain,IDC_TOOLBAR,TB_ENABLEBUTTON,IDM_FILE_RELOADSYSTEM,
		      MAKELPARAM(TRUE,0));
	SendDlgItemMessage(hwndMain,IDC_TOOLBAR,TB_ENABLEBUTTON,IDM_MESSAGES_MESSAGEOFTHEDAY,
		      MAKELPARAM(TRUE,0));
	
}

void InterfaceCreate(HWND hwnd,WPARAM wParam,LPARAM lParam)
{
	SetWindowText(hwnd,BlakServNameString());
}

void InterfaceCreateTabControl(HWND hwnd) 
{ 
    TC_ITEM tie;
    char s[100];
    HWND hwndCtl;
    LOGFONT lf;
    HFONT font;
    
    hwndTab = GetDlgItem(hwndMain,IDC_TAB_MAIN);
	
    tie.mask = TCIF_TEXT | TCIF_IMAGE; 
    tie.iImage = -1; 
    tie.pszText = s;
	
    tie.pszText = const_cast<char *>("Status");
    TabCtrl_InsertItem(hwndTab,0, &tie);
    tie.pszText = const_cast<char *>("Channels");
    TabCtrl_InsertItem(hwndTab,1, &tie);
    tie.pszText = const_cast<char *>("Administration");
    TabCtrl_InsertItem(hwndTab,2, &tie);

    TabCtrl_SetMinTabWidth(hwndTab, 0);
	
    tab_pages[0] = CreateDialog(hInst,MAKEINTRESOURCE(IDD_TAB_PAGE_STATUS),hwndTab,
		InterfaceDialogTabPage);
    tab_pages[1] = CreateDialog(hInst,MAKEINTRESOURCE(IDD_TAB_PAGE_CHANNELS),hwndTab,
		InterfaceDialogTabPage);
    tab_pages[2] = CreateDialog(hInst,MAKEINTRESOURCE(IDD_TAB_PAGE_ADMINISTRATION),hwndTab,
		InterfaceDialogTabPage);

    /* set admin page font */
    hwndCtl = GetDlgItem(HWND_ADMIN,IDC_ADMIN_RESPONSE);
    GetObject((HFONT) SendMessage(HWND_ADMIN,WM_GETFONT,0,0),sizeof(lf),&lf);
    lf.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
    strncpy(lf.lfFaceName,"Consolas", sizeof(lf.lfFaceName));
    
    font = CreateFontIndirect(&lf);
    if (font != NULL)
    {
		SendMessage(hwndCtl,WM_SETFONT,(WPARAM)font,MAKELPARAM(TRUE,0));
    }

    /* Set text buffer to be large */
    SendMessage(hwndCtl, EM_EXLIMITTEXT, ADMIN_RESPONSE_SIZE, 0);
    
    lpfnDefAdminResponseProc = SubclassWindow(hwndCtl,InterfaceAdminResponseProc);
	
    hwndCtl = GetDlgItem(HWND_ADMIN,IDC_ADMIN_COMMAND);
    lpfnDefAdminInputProc = SubclassWindow(hwndCtl,InterfaceAdminInputProc);
	
    hwndTab_page = NULL;
	
    InterfaceTabChange();
}

void InterfaceSetTab(int sel)
{
	if (sel == TabCtrl_GetCurSel(hwndTab))
		return;
	TabCtrl_SetCurSel(hwndTab,sel);
	InterfaceTabChange();
	if (hwndTab_page == HWND_ADMIN)
		SetFocus(GetDlgItem(HWND_ADMIN,IDC_ADMIN_COMMAND));
}

void InterfaceTabChange() 
{ 
	int sel;

	sel = TabCtrl_GetCurSel(hwndTab); 
	
	/* Hide the current child dialog box, if any. */
	if (hwndTab_page != NULL)
	{
		ShowWindow(hwndTab_page,FALSE);
	}
	
	/* Show the new child dialog box. */
	hwndTab_page = tab_pages[sel];
	ShowWindow(hwndTab_page,TRUE);
} 


void InterfaceSetup()
{
	HWND hwndTB; 
	TBADDBITMAP tbab; 
	TBBUTTON tbb[8];
	
	hwndTB = CreateWindowEx(0,TOOLBARCLASSNAME,NULL,WS_CHILD | TBSTYLE_TOOLTIPS,
		0,0,0,0,hwndMain,(HMENU) IDC_TOOLBAR,hInst, NULL); 
	
	
	
	SendMessage(hwndTB,TB_BUTTONSTRUCTSIZE,sizeof(TBBUTTON),0); 
	/*
	tbab.hInst = hInst;
	tbab.nID   = IDB_TOOLBAR;
	*/
	tbab.hInst = HINST_COMMCTRL;
	tbab.nID   = IDB_STD_LARGE_COLOR;
	SendMessage(hwndTB,TB_SETBITMAPSIZE,0,MAKELPARAM(24,24));
	
	SendMessage(hwndTB, TB_ADDBITMAP,15,(LPARAM)&tbab); 
	
	/* buttons to the toolbar */
	tbb[0].iBitmap = STD_DELETE; 
	tbb[0].idCommand = IDM_FILE_EXIT; 
	tbb[0].fsState = 0; 
	tbb[0].fsStyle = TBSTYLE_BUTTON; 
	tbb[0].dwData = 0; 
	tbb[0].iString = 0;
	
	tbb[1].iBitmap = STD_FILESAVE; 
	tbb[1].idCommand = IDM_FILE_SAVE; 
	tbb[1].fsState = 0; 
	tbb[1].fsStyle = TBSTYLE_BUTTON; 
	tbb[1].dwData = 0; 
	tbb[1].iString = 0;
	
	tbb[2].iBitmap = STD_UNDO; 
	tbb[2].idCommand = IDM_FILE_RELOADSYSTEM; 
	tbb[2].fsState = 0; 
	tbb[2].fsStyle = TBSTYLE_BUTTON; 
	tbb[2].dwData = 0; 
	tbb[2].iString = 0;
	
	tbb[3].iBitmap = 0;
	tbb[3].idCommand = 0;
	tbb[3].fsState = 0; 
	tbb[3].fsStyle = TBSTYLE_SEP; 
	tbb[3].dwData = 0; 
	tbb[3].iString = 0;
	
	tbb[4].iBitmap = STD_PROPERTIES; 
	tbb[4].idCommand = IDM_MESSAGES_MESSAGEOFTHEDAY;
	tbb[4].fsState = 0; 
	tbb[4].fsStyle = TBSTYLE_BUTTON; 
	tbb[4].dwData = 0; 
	tbb[4].iString = 0;
	
	tbb[5].iBitmap = 0;
	tbb[5].idCommand = 0;
	tbb[5].fsState = 0; 
	tbb[5].fsStyle = TBSTYLE_SEP; 
	tbb[5].dwData = 0; 
	tbb[5].iString = 0;
	
	tbb[6].iBitmap = STD_FIND;
	tbb[6].idCommand = IDM_HELP_ABOUT;
	tbb[6].fsState = TBSTATE_ENABLED; 
	tbb[6].fsStyle = TBSTYLE_BUTTON; 
	tbb[6].dwData = 0; 
	tbb[6].iString = 0;
	
	SendMessage(hwndTB,TB_ADDBUTTONS,7,(LPARAM)&tbb); 
	
	ShowWindow(hwndTB,SW_SHOW);
	
	CreateStatusWindow(WS_CHILD | WS_VISIBLE,"",hwndMain,IDS_STATUS_WINDOW);
	InterfaceSetStatusParts();
	SendDlgItemMessage(hwndMain,IDS_STATUS_WINDOW,SB_SETTEXT,1,(LPARAM)"  0");
	InterfaceUpdateTitle();
}

/*
* InterfaceSetStatusParts: Splits the status bar into parts sized to the window
*/
static void InterfaceSetStatusParts(void)
{
	RECT rcClient, rcPart;
	int status_widths[2];

	GetClientRect(hwndMain,&rcClient);
	/* room for the connection count, in dialog units so it grows with the font */
	SetRect(&rcPart,0,0,STATUS_CONNECTION_WIDTH,0);
	MapDialogRect(hwndMain,&rcPart);
	status_widths[0] = rcClient.right - rcPart.right;
	/* and for the sizing grip */
	status_widths[0] -= GetSystemMetrics(SM_CXVSCROLL);
	status_widths[1] = -1; /* to the right edge */

	SendDlgItemMessage(hwndMain,IDS_STATUS_WINDOW,SB_SETPARTS,2,(LPARAM)status_widths);
}

/*
* InterfaceUpdateTitle: Shows the number of connected sessions and whether the game is
* locked in the window title and icon, so they're also visible on the taskbar.
*/
static void InterfaceUpdateTitle(void)
{
	bool locked = IsGameLocked();
	std::string title = std::format("{} ({} connected{})", BlakServNameString(), sessions_logged_on,
		locked ? ", locked" : "");

	SetWindowText(hwndMain, title.c_str());

	SendMessage(hwndMain, WM_SETICON, ICON_BIG, (LPARAM) (locked ? icon_locked_large : icon_large));
	SendMessage(hwndMain, WM_SETICON, ICON_SMALL, (LPARAM) (locked ? icon_locked_small : icon_small));
}

/*
* InterfaceLoadIcon: Loads an icon resource at the size given by a pair of system metrics.
*/
static HICON InterfaceLoadIcon(int id, int cx_metric, int cy_metric)
{
	return (HICON) LoadImage(hInst, MAKEINTRESOURCE(id), IMAGE_ICON,
		GetSystemMetrics(cx_metric), GetSystemMetrics(cy_metric), LR_DEFAULTCOLOR);
}

/*
* InterfaceInitLayout: Records the window's starting size as its minimum, and the
* starting positions of the tabs and their listed controls.
*/
static void InterfaceInitLayout(void)
{
	RECT rc, rc_tab;

	GetWindowRect(hwndMain, &rc);
	min_window_size.x = rc.right - rc.left;
	min_window_size.y = rc.bottom - rc.top;

	GetClientRect(hwndMain, &rc);
	GetWindowRect(hwndTab, &rc_tab);
	MapWindowPoints(NULL, hwndMain, (POINT *) &rc_tab, 2);
	SetRect(&tab_margins, rc_tab.left, rc_tab.top, rc.right - rc_tab.right, 0);

	for (int i = 0; i < NUM_TAB_PAGES; i++)
	{
		GetClientRect(tab_pages[i], &rc);
		page_layouts[i].orig = { rc.right, rc.bottom };
		for (layout_item &item : page_layouts[i].items)
		{
			GetWindowRect(GetDlgItem(tab_pages[i], item.id), &item.orig);
			MapWindowPoints(NULL, tab_pages[i], (POINT *) &item.orig, 2);
		}
	}

	layout_ready = true;
	InterfaceLayout();
}

/*
* InterfaceLayout: Fits the layout components to the window's current size.
*/
static void InterfaceLayout(void)
{
	RECT rc, rc_status;
	int width, height;

	if (!layout_ready)
		return;

	SendDlgItemMessage(hwndMain, IDC_TOOLBAR, TB_AUTOSIZE, 0, 0);
	SendDlgItemMessage(hwndMain, IDS_STATUS_WINDOW, WM_SIZE, 0, 0);
	InterfaceSetStatusParts();

	GetClientRect(hwndMain, &rc);
	GetWindowRect(GetDlgItem(hwndMain, IDS_STATUS_WINDOW), &rc_status);
	SetWindowPos(hwndTab, NULL, tab_margins.left, tab_margins.top,
		rc.right - tab_margins.right - tab_margins.left,
		rc.bottom - (rc_status.bottom - rc_status.top) - tab_margins.top,
		SWP_NOZORDER | SWP_NOACTIVATE);

	GetClientRect(hwndTab, &rc);
	TabCtrl_AdjustRect(hwndTab, FALSE, &rc);
	width = rc.right - rc.left;
	height = rc.bottom - rc.top;
	for (int i = 0; i < NUM_TAB_PAGES; i++)
	{
		const page_layout &page = page_layouts[i];
		int dx = width - page.orig.cx;
		int dy = height - page.orig.cy;
		HDWP defer;

		SetWindowPos(tab_pages[i], NULL, rc.left, rc.top, width, height,
			SWP_NOZORDER | SWP_NOACTIVATE);

		/* moved together, so the page repaints once */
		defer = BeginDeferWindowPos((int) page.items.size());
		for (const layout_item &item : page.items)
		{
			RECT ctl = item.orig;

			if (item.x_mode == LAYOUT_MOVE)
				OffsetRect(&ctl, dx, 0);
			else if (item.x_mode == LAYOUT_STRETCH)
				ctl.right += dx;

			if (item.y_mode == LAYOUT_MOVE)
				OffsetRect(&ctl, 0, dy);
			else if (item.y_mode == LAYOUT_STRETCH)
				ctl.bottom += dy;

			defer = DeferWindowPos(defer, GetDlgItem(tab_pages[i], item.id), NULL, ctl.left, ctl.top,
				ctl.right - ctl.left, ctl.bottom - ctl.top, SWP_NOZORDER | SWP_NOACTIVATE);
		}
		EndDeferWindowPos(defer);
	}

	/* sizing the last column to its header fills the remaining width */
	ListView_SetColumnWidth(hwndLV, 4, LVSCW_AUTOSIZE_USEHEADER);

	/* group boxes don't repaint their insides when stretched */
	RedrawWindow(hwndMain, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

/*
* InterfaceSavePlacement: Saves the window's position, size and maximized state
* to the configuration file.
*/
static void InterfaceSavePlacement(void)
{
	WINDOWPLACEMENT wp;
	const RECT *rc = &wp.rcNormalPosition;
	const char *value;
	char buf[64];
	bool unchanged;

	wp.length = sizeof(wp);
	if (!GetWindowPlacement(hwndMain, &wp))
		return;

	snprintf(buf, sizeof(buf), "%ld,%ld,%ld,%ld,%d", rc->left, rc->top, rc->right, rc->bottom,
		wp.showCmd == SW_SHOWMAXIMIZED || (wp.flags & WPF_RESTORETOMAXIMIZED));

	/* leave the file alone when the window hasn't moved */
	value = LockConfigStr(CONSOLE_WINDOW_PLACEMENT);
	if (value == NULL)
		return;
	unchanged = strcmp(value, buf) == 0;
	UnlockConfigStr();
	if (unchanged)
		return;

	SetConfigStr(CONSOLE_WINDOW_PLACEMENT, buf);

	EnterServerLock();
	SaveConfiguration();
	LeaveServerLock();
}

/*
* InterfaceRestorePlacement: Moves the window to the placement saved in
* the configuration file, if any.
*/
static int InterfaceRestorePlacement(int show)
{
	WINDOWPLACEMENT wp;
	RECT *rc = &wp.rcNormalPosition;
	const char *value;
	int fields, maximized;

	wp.length = sizeof(wp);
	if (!GetWindowPlacement(hwndMain, &wp))
		return show;

	value = LockConfigStr(CONSOLE_WINDOW_PLACEMENT);
	if (value == NULL)
		return show;
	fields = sscanf(value, "%ld,%ld,%ld,%ld,%d", &rc->left, &rc->top, &rc->right, &rc->bottom,
		&maximized);
	UnlockConfigStr();
	if (fields != 5)
		return show;

	/* SetWindowPlacement moves a window that would be off screen back onto one */
	wp.flags = 0;
	wp.showCmd = SW_HIDE;
	SetWindowPlacement(hwndMain, &wp);

	/* starting minimized or hidden takes precedence */
	if (maximized && (show == SW_SHOWNORMAL || show == SW_SHOW || show == SW_SHOWDEFAULT))
		return SW_SHOWMAXIMIZED;
	return show;
}

void InterfaceCreateListControl()
{
	LV_COLUMN lvc; 
	
	hwndLV = GetDlgItem(HWND_STATUS,IDC_CONNECTION_LIST);
	
	/* each column fits text like its sample, in the list's font and with the list's own
	   padding: the column briefly takes the sample as its heading and is sized to that.
	   From, the last, takes the remaining width */
	static const struct { const char *heading, *sample; } columns[] =
	{
		{ "#",     "999999" },                    /* account number */
		{ "Name",  "Typical account name" },      /* names can be longer; this fits most */
		{ "Since", "Nov 30 23:59" },              /* ShortTimeStr */
		{ "State", "Synchronized - validating" }, /* longest GetStateName */
		{ "From",  "255.255.255.255" },           /* IP address */
	};
	int i;

	lvc.mask = LVCF_FMT | LVCF_TEXT | LVCF_SUBITEM;
	lvc.fmt = LVCFMT_LEFT;
	for (i = 0; i < (int) (sizeof(columns) / sizeof(columns[0])); i++)
	{
		lvc.pszText = const_cast<char *>(columns[i].sample);
		lvc.iSubItem = i;
		ListView_InsertColumn(hwndLV,i,&lvc);
	}

	/* sizing waits until every column exists, since sizing the last one fills the list */
	lvc.mask = LVCF_TEXT;
	for (i = 0; i < (int) (sizeof(columns) / sizeof(columns[0])); i++)
	{
		ListView_SetColumnWidth(hwndLV,i,LVSCW_AUTOSIZE_USEHEADER);
		lvc.pszText = const_cast<char *>(columns[i].heading);
		ListView_SetColumn(hwndLV,i,&lvc);
	}
}



void InterfaceCommand(HWND hwnd,int id, HWND hwndCtl, UINT codeNotify)
{
	switch (id)
	{
	case IDC_SET_PAGE_STATUS :
		InterfaceSetTab(0);
		return;
	case IDC_SET_PAGE_CHANNELS :
		InterfaceSetTab(1);
		return;
	case IDC_SET_PAGE_ADMINISTRATION :
		InterfaceSetTab(2);
		return;
	case IDC_SET_PAGE_NEXT :
		InterfaceSetTab((TabCtrl_GetCurSel(hwndTab)+1) % NUM_TAB_PAGES);
		return;
	case IDC_SET_PAGE_PREV :
		InterfaceSetTab((TabCtrl_GetCurSel(hwndTab)+NUM_TAB_PAGES-1) % NUM_TAB_PAGES);
		return;
		
	}
	
	switch (id)
	{
		/* toolbars send many of these now */
		/* buttons */
	case IDB_EXIT :
		PostMessage(hwndMain,WM_CLOSE,0,0);
		return;
		
		/* menu selections */
	case IDM_FILE_EXIT :
		PostMessage(hwndMain,WM_CLOSE,0,0);
		return;
	case IDM_FILE_SAVE :
		InterfaceSave();
		return;
	case IDM_FILE_RELOADSYSTEM :
		InterfaceReloadSystem();
		return;
	case IDM_MESSAGES_MESSAGEOFTHEDAY :
		DialogBox(hInst,MAKEINTRESOURCE(IDD_MOTD),hwnd,InterfaceDialogMotd);    
		return;
	case IDM_HELP_ABOUT :
		DialogBox(hInst,MAKEINTRESOURCE(IDD_ABOUT),hwnd,InterfaceDialogAbout);
		return;
	}
	
}

void InterfaceDrawText(HWND hwnd)
{
	char s[500];
	kod_statistics *kstat;
	
	InterfaceUpdateTitle();
	
	if (TryEnterServerLock())
	{
		snprintf(s, sizeof(s),"%zu bytes",GetMemoryTotal());
		SetDlgItemText(HWND_STATUS,IDC_MEMORY_VALUE,s);
		
		kstat = GetKodStats();
		snprintf(s, sizeof(s),"%s",TimeStr(kstat->system_start_time).c_str());
		SetDlgItemText(HWND_STATUS,IDC_STARTED_VALUE,s);
		
		snprintf(s, sizeof(s),"%-200s",RelativeTimeStr(GetTime()-kstat->system_start_time).c_str());
		SetDlgItemText(HWND_STATUS,IDC_UP_FOR_VALUE,s);
		
		if (kstat->interpreting_time/1000.0 < 0.01) 
			snprintf(s, sizeof(s),"0/second");
		else
			snprintf(s, sizeof(s),"%i/second",(int)(kstat->num_interpreted/(kstat->interpreting_time/1000.0)));
		SetDlgItemText(HWND_STATUS,IDC_SPEED_VALUE,s);
		
		SetDlgItemInt(HWND_STATUS,IDC_OBJECTS_VALUE,GetObjectsUsed(),FALSE);
		SetDlgItemInt(HWND_STATUS,IDC_LISTNODES_VALUE,GetListNodesUsed(),FALSE);
		SetDlgItemInt(HWND_STATUS,IDC_STRINGS_VALUE,GetStringsUsed(),FALSE);
		SetDlgItemInt(HWND_STATUS,IDC_TIMERS_VALUE,GetNumActiveTimers(),FALSE);
		
		LeaveServerLock();
	}
}

void InterfaceCheckChannels()
{
	int num_items;
	channel_buffer_node *cb;
	HWND hwndList;
	
	while (IsNewChannelText())
	{
		cb = GetChannelBuffer();
		switch (cb->channel_id)
		{
		case CHANNEL_L :
			/* show channel text in status window */
			SendDlgItemMessage(hwndMain,IDS_STATUS_WINDOW,SB_SETTEXT,0,(LPARAM)cb->buf);
			if (is_timer_pending)
				KillTimer(hwndMain,WIN_TIMER_ID);
			SetTimer(hwndMain,WIN_TIMER_ID,STATUS_CLEAR_TIME,NULL);
			
			hwndList = GetDlgItem(HWND_CHANNEL,IDC_LOG_LIST);
			break;
		case CHANNEL_E :
			hwndList = GetDlgItem(HWND_CHANNEL,IDC_ERROR_LIST);
			break;
		default:
			hwndList = GetDlgItem(HWND_CHANNEL,IDC_DEBUG_LIST);
			break;
			hwndList = NULL; 
			break;
		}

		SendMessage(hwndList,WM_SETREDRAW,FALSE,0);
		num_items = ListBox_GetCount(hwndList);
		if (num_items >= CHANNEL_INTERFACE_LINES)
			ListBox_DeleteString(hwndList,0);
		ListBox_AddString(hwndList,cb->buf);
		ListBox_SetTopIndex(hwndList,std::max(0,num_items-1));
		SendMessage(hwndList,WM_SETREDRAW,TRUE,0);
		
		DoneChannelBuffer();
	}
	
	UpdateWindow(GetDlgItem(HWND_CHANNEL,IDC_LOG_LIST));
	UpdateWindow(GetDlgItem(HWND_CHANNEL,IDC_ERROR_LIST));
	UpdateWindow(GetDlgItem(HWND_CHANNEL,IDC_DEBUG_LIST));
}

void InterfaceSave()
{
	EnterServerLock();
	
	lprintf("InterfaceSave saving\n");
	
	PauseTimers();
	SendBlakodBeginSystemEvent(SYSEVENT_SAVE);
	/* ResetRoomData(); */
	GarbageCollect();
	SaveAll();
	AllocateParseClientListNodes(); /* it needs a list to send to users */
	SendBlakodEndSystemEvent(SYSEVENT_SAVE);
	UnpauseTimers();
	
	LeaveServerLock();
}

void InterfaceReloadSystem()
{
	EnterServerLock();
	
	lprintf("InterfaceReloadSystem reloading system\n");
	
	PauseTimers();
	
	SendBlakodBeginSystemEvent(SYSEVENT_RELOAD_SYSTEM);
	
	GarbageCollect();
	SaveAll();
	
	ResetAdminConstants();
	ResetUser();
	ResetString();
	ResetRoomData();
	ResetLoadMotd();
	ResetLoadBof();
	ResetDLlist();
	ResetNameID();
	ResetResource();
	ResetTimer();
	ResetList();
	ResetObject();
	ResetMessage();
	ResetClass();
	
	LoadMotd();
	LoadBof();
	LoadRsc();
	
	LoadKodbase();
	
	UpdateSecurityRedbook();
	
	LoadAdminConstants();
	/* can't reload accounts because sessions have pointers to accounts */
	if (!LoadAllButAccount()) 
		eprintf("InterfaceReloadSystem couldn't load game.  You are dead.\n");
	
	AllocateParseClientListNodes(); /* it needs a list to send to users */
	AddBuiltInDLlist();
	
	SendBlakodEndSystemEvent(SYSEVENT_RELOAD_SYSTEM);
	
	UnpauseTimers();
	
	LeaveServerLock();
}

/*
* CenterWindow: Centers the child window (hwnd) over the parent window 
*   (hwndParent) while ensuring it's fully visible on the screen, even 
*   across multiple monitors. The window is positioned within the 
*   working area of the monitor, excluding taskbars. If hwndParent is NULL, 
*   the desktop window is used as the parent.
*   
* Parameters:
*   hwnd        - Handle to the child window.
*   hwndParent  - Handle to the parent window. NULL uses the desktop.
*   
* Call this function during WM_INITDIALOG or WM_CREATE to center dialog 
* boxes or other child windows.
*/
void CenterWindow(HWND hwnd, HWND hwndParent)
{
    RECT rcDlg, rcParent, rcScreen;
    int x, y;

    if (hwndParent == NULL)
        hwndParent = GetDesktopWindow();

    GetWindowRect(hwndParent, &rcParent);
    GetWindowRect(hwnd, &rcDlg);

    // Move dialog rectangle to upper left (0, 0) for ease of calculation
    OffsetRect(&rcDlg, -rcDlg.left, -rcDlg.top);

    // Default position: center over parent window
    x = rcParent.left + (rcParent.right - rcParent.left) / 2 - rcDlg.right / 2;
    y = rcParent.top + (rcParent.bottom - rcParent.top) / 2 - rcDlg.bottom / 2;

    // Get the monitor information for the parent window
    MONITORINFO mi;
    mi.cbSize = sizeof(MONITORINFO);
    HMONITOR hMonitor = MonitorFromWindow(hwndParent, MONITOR_DEFAULTTONEAREST);
    if (GetMonitorInfo(hMonitor, &mi))
    {
        rcScreen = mi.rcWork;  // Use working area excluding taskbar

        // Adjust position to ensure the child window is fully visible
        x = std::max<LONG>(rcScreen.left, std::min<LONG>(x, rcScreen.right - rcDlg.right));
		y = std::max<LONG>(rcScreen.top, std::min<LONG>(y, rcScreen.bottom - rcDlg.bottom));
    }
    else
    {
        // Fallback to center the window on the primary monitor if monitor info fails
        int screen_width = GetSystemMetrics(SM_CXSCREEN);
        int screen_height = GetSystemMetrics(SM_CYSCREEN);

        x = (screen_width - rcDlg.right) / 2;
        y = (screen_height - rcDlg.bottom) / 2;
    }

    SetWindowPos(hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
}

INT_PTR CALLBACK InterfaceDialogMotd(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam)
{
	char s[2000];
	
	switch (message)
	{
	case WM_INITDIALOG :
        CenterWindow(hwnd, GetParent(hwnd));
		
		Edit_LimitText(GetDlgItem(hwnd,IDC_MOTD),sizeof(s)-1);
		
		EnterServerLock();
		Edit_SetText(GetDlgItem(hwnd,IDC_MOTD),GetMotd());
		LeaveServerLock();
		
		return TRUE;
		
	case WM_COMMAND :
		switch (wParam)
		{
		case IDOK :
			Edit_GetText(GetDlgItem(hwnd,IDC_MOTD),s,sizeof(s)-1);
			
			EnterServerLock();
			SetMotd(s);
			LeaveServerLock();
			
			EndDialog(hwnd,0);
			return TRUE;
			
		case IDCANCEL :
			EndDialog(hwnd,0);
			return TRUE;
		}
	}
	return FALSE;
}

INT_PTR CALLBACK InterfaceDialogAbout(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam)
{
	
	switch (message)
	{
	case WM_INITDIALOG :
		CenterWindow(hwnd, GetParent(hwnd));
		SetWindowText(GetDlgItem(hwnd,IDC_ABOUT_TITLE),BlakServLongVersionString());
		return TRUE;

	case WM_COMMAND :
		switch (wParam)
		{
		case IDOK :
		case IDCANCEL :
			EndDialog(hwnd,0);
			return TRUE;
		}
	}
	return FALSE;
}

INT_PTR CALLBACK InterfaceDialogTabPage(HWND hwnd,UINT message,WPARAM wParam,LPARAM lParam)
{
	switch (message)
	{
	case WM_INITDIALOG:
		EnableThemeDialogTexture(hwnd,ETDT_ENABLETAB);
		return TRUE;
		
		HANDLE_MSG(hwnd,WM_COMMAND,InterfaceTabPageCommand);
		
	}
	return FALSE;
	
}

void InterfaceTabPageCommand(HWND hwnd,int id, HWND hwndCtl, UINT codeNotify)
{
	char s[CHANBUF_SIZE];
	
	switch (codeNotify)
	{
	case LBN_DBLCLK :
		if (id == IDC_LOG_LIST || id == IDC_ERROR_LIST || id == IDC_DEBUG_LIST)
		{
			int sel = ListBox_GetCurSel(hwndCtl);
			if (sel == LB_ERR)  // nothing selected
				return;

			int len = ListBox_GetTextLen(hwndCtl, sel);
			if (len == LB_ERR)
				return;
			
			if (len < (int)sizeof(s))
			{
				ListBox_GetText(hwndCtl, sel, s);
				ShowCopyableMessageDialog(hwndMain, s);
			}
			else
			{
				char warning[200];
				snprintf(warning, sizeof(warning), 
					"Debug message too long to display (%d characters).\n"
					"Maximum supported: %zu characters.", len, sizeof(s)-1);
				ShowCopyableMessageDialog(hwndMain, warning);
			}
		}
		break;
	}
}


INT_PTR CALLBACK CopyableMessageDlgProc(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_INITDIALOG:
        SetDlgItemText(hDlg, IDC_MESSAGE_EDIT, (LPCTSTR)lParam);
		CenterWindow(hDlg, GetParent(hDlg));
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL)
        {
            EndDialog(hDlg, LOWORD(wParam));
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void ShowCopyableMessageDialog(HWND hwndParent, const char *message)
{
	DialogBoxParam(hInst, MAKEINTRESOURCE(IDD_COPYABLE_MESSAGE), hwndParent, CopyableMessageDlgProc, (LPARAM)message);
}

LRESULT CALLBACK InterfaceAdminInputProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	char buf[200];
	
	switch (message)
	{
	case WM_CHAR :
		if (wParam == '\r')
		{
			if (InMainLoop() && !GetQuit())
			{
				/* make sure we've started already, so that session id is valid */
				Edit_SetSel(hwnd,0,-1);
				Edit_GetText(hwnd,buf,sizeof buf);
				cprintf(console_session_id,"%s\n",buf);
				
				EnterServerLock();
				TryAdminCommand(console_session_id,buf);
				LeaveServerLock();
			}
			return 0;
		}
		if (wParam == '\t')
		{
			SetFocus(GetDlgItem(HWND_ADMIN,IDC_ADMIN_RESPONSE));
			return 0;      
		}
		
		
	}
	return CallWindowProc(lpfnDefAdminInputProc,hwnd,message,wParam,lParam);
}

LRESULT CALLBACK InterfaceAdminResponseProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	switch (message)
	{
	case WM_CHAR :
		if (wParam == '\t')
		{
			SetFocus(GetDlgItem(HWND_ADMIN,IDC_ADMIN_COMMAND));
			return 0;      
		}
		
	}
	return CallWindowProc(lpfnDefAdminResponseProc,hwnd,message,wParam,lParam);
}

/* called in main server thread */
void InterfaceSendBufferList(buffer_node *blist)
{
	buffer_node *bn;
	
	bn = blist;
	while (bn != NULL)
	{
		InterfaceAddAdminBuffer(bn->buf,bn->len_buf);
		bn = bn->next;
	}
	
	DeleteBufferList(blist);
}

/* called in main server thread */
void InterfaceSendBytes(char *buf,int len_buf)
{
	InterfaceAddAdminBuffer(buf,len_buf);
	
	/* remember, main server thread can't do windows functions (deadlock potential) */
	PostMessage(hwndMain,WM_BLAK_UPDATE_ADMIN,0,0);
}

void InterfaceAddAdminBuffer(char *buf,int len_buf)
{
	if (len_buf > ADMIN_RESPONSE_SIZE)
		len_buf = ADMIN_RESPONSE_SIZE;
	
	if (len_admin_response_buf + len_buf > ADMIN_RESPONSE_SIZE)
	{
		len_admin_response_buf = 0;
	}
	memcpy(admin_response_buf+len_admin_response_buf,buf,len_buf);
	len_admin_response_buf += len_buf;
	admin_response_buf[len_admin_response_buf] = 0;
}

void InterfaceUpdateAdmin()
{
	HWND hwnd;
	hwnd = GetDlgItem(HWND_ADMIN,IDC_ADMIN_RESPONSE);
	
	SetWindowRedraw(hwnd,FALSE);
	
	Edit_SetText(hwnd,admin_response_buf);
   SendMessage(hwnd, WM_VSCROLL, SB_BOTTOM, 0);
	
	SetWindowRedraw(hwnd,TRUE);
	InvalidateRect(hwnd,NULL,TRUE);
}

void FatalErrorShow(const char *filename,int line,const char *str)
{
	char s[5000];
	
	snprintf(s, sizeof(s),"File %s line %i\r\n\r\n%s",filename,line,str);
	MessageBox(hwndMain,s,"Fatal Error",MB_ICONSTOP);
	
	exit(1);
}
