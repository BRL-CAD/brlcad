/*                   T C L C A D / S E T U P . H
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @addtogroup libtclcad */
/** @{ */
/** @file tclcad/setup.h
 *
 * @brief
 *  Setup header file for the BRL-CAD TclCAD Library, LIBTCLCAD.
 *
 */

#ifndef TCLCAD_SETUP_H
#define TCLCAD_SETUP_H

#include "common.h"
#include "bu/cmd.h"
#include "bu/process.h"
#include "tcl.h"
#include "dm.h"
#include "tclcad/defines.h"

__BEGIN_DECLS

/**
 * Description of a subcommand and its optional legacy command name.
 * Arrays passed to tclcad_register_cmd_namespace() end with an entry
 * whose tcc_name is NULL.
 */
struct tclcad_cmdtab {
    const char *tcc_name;
    const char *tcc_legacy_name;
    Tcl_CmdProc *tcc_func;
    ClientData tcc_client_data;
};

/**
 * Object-command counterpart to tclcad_cmdtab.  Arrays passed to
 * tclcad_register_objcmd_namespace() use the same NULL terminator.
 */
struct tclcad_objcmdtab {
    const char *tcc_name;
    const char *tcc_legacy_name;
    Tcl_ObjCmdProc *tcc_func;
    ClientData tcc_client_data;
};

/**
 * Ensure that an absolute namespace and all of its parents exist.
 */
TCLCAD_EXPORT extern int tclcad_create_namespace(Tcl_Interp *interp, const char *namespace_name);

/**
 * Register an absolute namespace name as a table-backed command.  A call of
 * the form "namespace_name subcommand arguments" invokes the matching
 * tcc_func with its legacy command name, or its subcommand name when there is
 * no legacy spelling, in argv[0].  When tcc_legacy_name is non-NULL, that
 * spelling is also registered as a compatibility command.
 */
TCLCAD_EXPORT extern int tclcad_register_cmd_namespace(Tcl_Interp *interp,
	const char *namespace_name, const struct tclcad_cmdtab *cmds);

/**
 * Register Tcl object commands using the same component-command and
 * legacy compatibility behavior as tclcad_register_cmd_namespace().
 */
TCLCAD_EXPORT extern int tclcad_register_objcmd_namespace(Tcl_Interp *interp,
	const char *namespace_name, const struct tclcad_objcmdtab *cmds);

TCLCAD_EXPORT extern int tclcad_tk_setup(Tcl_Interp *interp);
TCLCAD_EXPORT extern void tclcad_auto_path(Tcl_Interp *interp);
TCLCAD_EXPORT extern void tclcad_tcl_library(Tcl_Interp *interp);
TCLCAD_EXPORT extern void tclcad_bn_setup(Tcl_Interp *interp);

struct fbserv_obj;

/** Configure all Tcl event-loop callbacks for a framebuffer server. */
TCLCAD_EXPORT extern void tclcad_configure_fbserv_handlers(struct fbserv_obj *fbsp);

/** Configure event-loop callbacks for local framebuffer IPC clients. */
TCLCAD_EXPORT extern void tclcad_configure_ipc_handlers(struct fbserv_obj *fbsp);

/**
 * Allows LIBRT to be dynamically loaded to a vanilla tclsh/wish with
 * "load /usr/brlcad/lib/libbu.so"
 * "load /usr/brlcad/lib/libbn.so"
 * "load /usr/brlcad/lib/librt.so"
 */
TCLCAD_EXPORT extern int Rt_Init(Tcl_Interp *interp);
TCLCAD_EXPORT extern int Bu_Init(Tcl_Interp *interp);
TCLCAD_EXPORT extern int Bn_Init(Tcl_Interp *interp);
TCLCAD_EXPORT extern int Dm_Init(Tcl_Interp *interp);
TCLCAD_EXPORT extern int Dmo_Init(Tcl_Interp *interp);
TCLCAD_EXPORT extern int Fbo_Init(Tcl_Interp *interp);
TCLCAD_EXPORT extern int Ged_Init(Tcl_Interp *interp);


/* defined in cmdhist_obj.c */
TCLCAD_EXPORT extern int Cho_Init(Tcl_Interp *interp);

/**
 * Open a command history object.
 *
 * USAGE:
 * ch_open name
 */
TCLCAD_EXPORT extern int cho_open_tcl(ClientData clientData, Tcl_Interp *interp, int argc, const char **argv);


/**
 * This is a convenience routine for registering an array of commands
 * with a Tcl interpreter. Note - this is not intended for use by
 * commands with associated state (i.e. ClientData).  The interp is
 * passed to the bu_cmdtab function as clientdata instead of the
 * bu_cmdtab entry.
 *
 * @param interp - Tcl interpreter wherein to register the commands
 * @param cmds	 - commands and related function pointers
 */
TCLCAD_EXPORT extern void tclcad_register_cmds(Tcl_Interp *interp, struct bu_cmdtab *cmds);


/**
 * Set the variables "argc" and "argv" in interp.
 */
TCLCAD_EXPORT extern void tclcad_set_argv(Tcl_Interp *interp, int argc, const char **argv);

/**
 * This is the "all-in-one" initialization intended for use by
 * applications that are providing a Tcl_Interp and want to initialize
 * all of the BRL-CAD Tcl/Tk interfaces.
 *
 * libbu, libbn, librt, libged, and Itcl are always initialized.
 *
 * To initialize graphical elements (Tk, Itk, Iwidgets, and the built-in
 * tklitehtml widget and browser package), set init_gui to 1.
 */
TCLCAD_EXPORT extern int tclcad_init(Tcl_Interp *interp, int init_gui, struct bu_vls *tlog);

__END_DECLS

#endif /* TCLCAD_SETUP_H */

/** @} */
/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
