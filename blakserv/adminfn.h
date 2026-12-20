// Meridian 59, Copyright 1994-2012 Andrew Kirmse and Chris Kirmse.
// All rights reserved.
//
// This software is distributed under a license that is described in
// the LICENSE file that accompanies it.
//
// Meridian is a registered trademark.
/*
 * adminfn.h
 *
 */

#ifndef _ADMINFN_H
#define _ADMINFN_H

void SendSessionAdminText(int session_id,const char *fmt,...);
void TryAdminCommand(int session_id,char *admin_command);

/*
* Rewrites the configuration file from the current settings.
*/
bool SaveConfiguration(void);

void AdminDeleteEachUserObject(user_node *u);
void AdminForgetCreatedObject(session_node *s);

#endif
