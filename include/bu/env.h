/*                          E N V . H
 * BRL-CAD
 *
 * Copyright (c) 2007-2026 United States Government as represented by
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

#ifndef BU_ENV_H
#define BU_ENV_H

#include "common.h"

#include "bu/defines.h"
#include "bu/ptbl.h"

__BEGIN_DECLS

/** @addtogroup bu_env
 *
 * @brief
 * Platform-independent methods for interacting with the parent operating
 * system environment.
 *
 */
/** @{ */
/** @file bu/env.h */

/**
 * Set a name/value pair in the current process environment.
 *
 * Both inputs must be non-NULL.  The name must be nonempty and must not
 * contain an equals sign.  If \p overwrite is zero and the variable already
 * exists, its value is retained.  A nonzero \p overwrite replaces it.
 *
 * The process environment is global mutable state.  Callers must externally
 * synchronize this function with concurrent environment readers or writers.
 *
 * @return Zero on success, including an existing value retained because
 * \p overwrite is zero.  Returns a nonzero error indicator on failure.
 */
BU_EXPORT extern int bu_setenv(const char *name, const char *value, int overwrite);


/* Specific types of machine memory information that may be requested */
#define BU_MEM_ALL 0
#define BU_MEM_AVAIL 1
#define BU_MEM_PAGE_SIZE 2
#define BU_MEM_PROCESS_AVAIL 3
#define BU_MEM_PROCESS_RESIDENT 4
#define BU_MEM_PROCESS_PEAK_RESIDENT 5

/**
 * Report memory sizes in bytes.  BU_MEM_ALL and BU_MEM_AVAIL report physical
 * system memory; the available value is a platform-specific estimate that may
 * change immediately after it is sampled.  BU_MEM_PROCESS_AVAIL reports the
 * remaining virtual address space under a finite process limit.  It returns
 * -1 when the platform does not expose that information or the process is
 * unlimited.  BU_MEM_PROCESS_RESIDENT reports the calling process's current
 * resident physical memory and returns -1 when that information is not
 * available.  BU_MEM_PROCESS_PEAK_RESIDENT reports the calling process's
 * peak resident physical memory over its lifetime, returning -1 when that
 * information is unavailable.  Accounting of pages shared with other
 * processes is platform specific.
 *
 * The \p type argument must be one of the BU_MEM_* constants above.  If the
 * BU_MEM_NOCHECK environment variable is set, non-process-limit queries
 * return zero without querying the operating system.
 *
 * @return The requested size on success, or -1 for an invalid query, an
 * unavailable result, or a result that cannot fit in ssize_t.  When \p sz is
 * non-NULL, it receives the successful result.
 */
BU_EXPORT extern ssize_t bu_mem(int type, size_t *sz);


/**
 * Select an editor.
 *
 * Returns a string naming an editor to be used.  Any options needed to invoke
 * the editor are supplied through the \p editor_opts table.
 *
 * Set \p etype to 0 to consider all editors in libbu's internal list, 1 to
 * restrict the search to console editors, or 2 to restrict it to GUI editors.
 *
 * The general pattern for trying to locate an editor using inputs (either
 * internal or user supplied) is:
 *
 * 1.  If the input is a full, valid path it will be used as-is.
 * 2.  Otherwise, the BRL-CAD's binaries will be checked for a bundled copy.
 * 3.  Otherwise, bu_which will attempt to find the full path.
 *
 * The highest priority source for editors to try are the BRLCAD_EDITOR_GUI
 * (for graphical editors) and BRLCAD_EDITOR_CONSOLE for console editors.  If
 * those are unset or don't satisfy the criteria, the VISUAL (2nd priority) or
 * EDITOR (3rd priority) environment variables are checked next.  If any of
 * those variables are set and identify a valid editor per current criteria
 * they take priority over both libbu's internal list and a user supplied list.
 *
 * If the environment variables don't pan out, the next priority is any user
 * supplied options via the check_for_editors array.  As with the env
 * variables, an attempt will be made to respect the etype setting.
 *
 * After the environment variables, libbu attempts to use an optional
 * check_for_editors array to find an editor.  The main
 * purpose of check_for_editors is to allow applications to define their own
 * preferred precedence order in case there are specific advantages to using
 * some editors over others.  It is also useful if an app wishes to list some
 * specialized editor not part of the normal listings, although users should
 * note that the etype mode checks will not be useful when such editors are
 * supplied.  If an application wishes to use ONLY a check_for_editors list and
 * not fall back on libbu's internal list if it fails, they should assign the
 * last entry of check_for_editors to be NULL to signal libbu to stop looking
 * for an editor there:
 *
 *  int check_for_cnt = 3; const char *check_for_editors[3] = {"editor1", "editor2", NULL};
 *
 * To allow libbu to continue on if all check_for_editors entries fail,
 * don't terminate with a NULL:
 *
 *  int check_for_cnt = 2; const char *check_for_editors[3] = {"editor1", "editor2"};
 *
 * In the latter case, if none of those inputs result in an editor being
 * returned, libbu will attempt to use its own internal lists to search.  We
 * are deliberately NOT documenting the libbu's internal editor list as public
 * API, nor do we make any guarantees about what precedence any editor that IS
 * on the list will take relative to other editors.  What editors are popular
 * in various environments can change over time, and the purpose of this
 * function is to provide *some* editor, rather than locking in any particular
 * precedence.  check_for_editors should be used if an app needs more
 * guaranteed stability in lookup behaviors.
 *
 * If etype != 0, bu_editor will attempt to validate any candidate returns
 * against its own internal list of GUI and console editors to avoid returning
 * an editor that is incompatible with the specified environment.  There are no
 * strong guarantees offered for this checking - libbu's knowledge of editors
 * is not comprehensive and specification strings for editors may break the
 * matching being used internally. In a case where libbu CAN'T make a definite
 * categorization (a user supplied custom editor, for example) the default
 * behavior will be to pass through the result as successful.  This is
 * obviously not foolproof, but in various common cases libbu will avoid
 * returning (for example) nano from an EDITOR setting when a GUI editor type
 * was requested.
 *
 * If \p editor_opts is non-NULL, it must be initialized and is reset before
 * the lookup.  The caller owns and must free the bu_ptbl container, but must
 * not free its entries.  The returned path and any option entries are internal
 * storage and may be overwritten by a later bu_editor call.  This function
 * accesses the process environment and shared return storage, so callers must
 * externally serialize concurrent calls.
 */
BU_EXPORT const char *bu_editor(struct bu_ptbl *editor_opts, int etype, int check_for_cnt, const char **check_for_editors);

/** @} */

__END_DECLS

#endif /* BU_ENV_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
